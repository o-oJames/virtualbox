<!-- $Id$ -->
<!--
## @file
# Phase 2 design document: QEMU x86-on-ARM settings, API and GUI selector.
#
# Companion to doc/qemu-x86-on-arm-plan.md (Phase 2), the Phase 1 design
# (doc/qemu-x86-on-arm-phase1-design.md) and the Phase 0 feasibility report.
-->

# QEMU x86-on-ARM backend — Phase 2 design (settings, API, GUI selector)

Status: implemented
Date: 2026-12-27
Plan: [doc/qemu-x86-on-arm-plan.md](qemu-x86-on-arm-plan.md) (Phase 2)
Phase 1 design: [doc/qemu-x86-on-arm-phase1-design.md](qemu-x86-on-arm-phase1-design.md)

---

## 1. Scope

Phase 2 formalizes the Phase 1 ExtraData prototype into a real API / settings /
CLI / GUI feature and extends the settings translation:

- Formal `VMExecutionBackend` enum and backend selection attribute.
- XML settings persistence (backward compatible) + XSD.
- `SystemProperties`, `Machine`, `VirtualBox`/`Platform` creation-path updates.
- VBoxManage `createvm` / `modifyvm` / `showvminfo` support.
- GUI new-VM wizard backend selector + experimental warning.
- Settings validation and clear unsupported-feature errors.
- OVMF (EDK2) EFI firmware handling.
- Audio mapping (CoreAudio + HDA / AC97 / SB16).
- Storage controller mapping extended to virtio-scsi and NVMe.
- NAT port-forwarding (slirp `hostfwd`) mapping.

Still out of scope (later phases): embedded display/input (Phase 3), snapshots /
saved state / medium translation (Phase 4), packaging/signing (Phase 5),
USB passthrough, Guest Additions, VRDP, teleportation.

## 2. API additions (`.xidl`)

All additions use **reserved attribute slots**, so **no interface UUIDs change**
and existing clients are unaffected (plan §8.2 compatibility rules).

| Item | Kind | Notes |
|---|---|---|
| `VMExecutionBackend` enum | new | `VirtualBox=0` (default), `QEMU=1`. New UUID `57357412-4ca2-4fed-88f1-730199295972`. Distinct from `VMExecutionEngine` (which selects *how* guest code runs inside the VMM). |
| `IPlatform::executionBackend` | rw attribute | Backend selection. Reserved slot. |
| `IPlatform::qemuMachineType` | rw attribute (wstring) | QEMU machine override; empty = derive from chipset. Reserved slot. |
| `IPlatform::qemuCpuModel` | rw attribute (wstring) | QEMU CPU model override; empty = `max`. Reserved slot. |
| `IPlatform::qemuDisplay` | rw attribute (wstring) | `VNC` (default) / `None`; empty = default. Reserved slot. |
| `ISystemProperties::supportedExecutionBackends` | ro safearray | Always `VirtualBox`; adds `QEMU` when available on the host. Reserved slot. |
| `IConsole::executionBackend` | ro attribute | Backend actually in use for the session. Reserved slot. |

`IPlatform` already hosts `chipsetType` / `iommuType` / `RTCUseUTC`, so backend
selection belongs there rather than bloating `IMachine`.

### 2.1 Availability and selection

- `Global::i_isQemuBackendAvailable()` — true for `darwin.arm64` builds with
  `VBOX_WITH_QEMU_X86_ON_ARM` (the flag is only defined for that host).
- `Global::i_isQemuBackendSelected(vbox, machine)` — prefers the formal
  `IPlatform::executionBackend` attribute; falls back to the legacy Phase-1
  ExtraData switch (`VBoxInternal2/QEMU/Enabled`) for old machines.
- `ISystemProperties::supportedPlatformArchitectures` now exposes x86 on ARM
  whenever the backend is **available** (compiled in), not only when the global
  ExtraData switch is set.
- `Platform::i_applyDefaults()` selects `QEMU` by default for newly created /
  defaulted **x86** VMs on Apple-silicon hosts (the only way to run them). This
  is the `VirtualBoxImpl::createMachine` / `Machine::init` creation-path update:
  a GUI- or CLI-created x86 VM on Apple silicon is immediately runnable.
- `Platform::setExecutionBackend(QEMU)` validates availability + x86 platform
  architecture and rejects otherwise with `VBOX_E_PLATFORM_ARCH_NOT_SUPPORTED`.
  Switching back to `VirtualBox` clears the legacy ExtraData switch so the
  formal attribute is the single source of truth.

## 3. XML settings

New elements under `<Platform>` (machine settings only):

```xml
<Platform architecture="x86">
  <ExecutionBackend type="QEMU"/>
  <QEMU machine="q35" cpuModel="max" display="VNC"/>
  ...
</Platform>
```

- `settings::Platform` gains `enmExecutionBackend` (default `VirtualBox`) and
  `strQemuMachineType` / `strQemuCpuModel` / `strQemuDisplay` (empty = default).
- **Backward compatible reading**: missing elements keep the defaults.
- **Non-default-only writing**: ordinary VirtualBox-VMM machines keep their old
  layout; the elements appear only when a non-default value is set.
- **Settings version**: gated on `SettingsVersion_v1_22` (VirtualBox 7.3, the
  current in-development version). No new version constant is needed because
  1.22 is not yet released; `bumpSettingsVersionIfNeeded()` bumps to 1.22 when
  the backend or any QEMU knob is non-default. This follows the same pattern as
  the clipboard-mode change already in 1.22.
- `VirtualBox-settings.xsd` extended with `TExecutionBackend` / `TQemu` and the
  two optional children in `TPlatform` (`xsd:all`, order-independent).

## 4. Settings translation additions (`QemuSettings`)

Knob precedence: machine/global ExtraData override → formal platform attribute →
default. The Phase-1 ExtraData keys still work as overrides.

### 4.1 OVMF EFI firmware

- `FirmwareType` BIOS → SeaBIOS (QEMU default). EFI / EFI64 / EFIDUAL → OVMF
  x86_64; EFI32 rejected with a clear error.
- OVMF code image located via: `VBoxInternal2/QEMU/OvmfCode` ExtraData →
  `VBOX_PATH_QEMU_OVMF_CODE` build knob → auto-discovery next to the QEMU binary
  (`<bindir>/../share/qemu/edk2-x86_64-code.fd`) → Homebrew default.
- Two pflash drives: read-only code image + a **per-VM variable store**
  (`qemu-runtime/ovmf-vars.fd`). A fresh store is zero-filled and sized to the
  EDK2 4MB split remainder (4MB − code size; 540672 bytes for the standard
  build); an existing store is reused so EFI variables / boot entries persist.

### 4.2 Audio

Enabled audio maps to `-audiodev coreaudio,id=audio0` plus a device by
controller: HDA → `intel-hda` (pc) / `ich9-intel-hda` (q35) + `hda-duplex`;
AC97 → `AC97`; SB16 → `sb16`. Other controllers are logged and ignored.

### 4.3 Storage

IDE / SATA (Phase 1) plus:
- `StorageBus_VirtioSCSI` → `virtio-scsi-pci` + `scsi-hd`/`scsi-cd`
  (`bus=scsiN.0,target=port,lun=device`).
- `StorageBus_PCIe` + `StorageControllerType_NVMe` → `nvme` + `nvme-ns`
  (`bus=nvmeN,nsid=port+1`, device must be 0; DVD on NVMe rejected).
- SCSI / SAS / other buses still rejected with a clear error.

### 4.4 Network

NAT/slirp only (Phase 1). Added: `INATEngine` redirect rules
(`name,proto,hostip,hostport,guestip,guestport`) → `-netdev user,...,hostfwd=...`.
Non-NAT attachments (except NotAttached) are rejected clearly.

### 4.5 Unsupported-feature errors

- `IConsole::attachUSBDevice` / `detachUSBDevice` return `E_NOTIMPL` for the
  QEMU backend (plan §5.6).
- Snapshots, differencing media, unsupported formats/controllers/network modes,
  EFI32, invalid machine/CPU values: rejected at launch with clear messages.

## 5. VBoxManage

- `createvm --execution-backend qemu|virtualbox` (sets the backend after
  creation; on Apple silicon x86 VMs default to QEMU anyway).
- `modifyvm --execution-backend qemu|virtualbox`,
  `--qemu-machine`, `--qemu-cpu-model`, `--qemu-display`.
- `showvminfo` prints `Execution backend:` and, for QEMU, `QEMU machine:`,
  `QEMU CPU model:`, `QEMU display:`, `QEMU accelerator: tcg`
  (machine-readable keys `executionBackend`, `qemuMachine`, `qemuCpuModel`,
  `qemuDisplay`, `qemuAccelerator`).

## 6. GUI

- New-VM wizard name/OS page gains an **Execution backend** selector
  (VirtualBox / "QEMU x86 emulation (experimental)"), shown only when
  `ISystemProperties::supportedExecutionBackends` includes QEMU (i.e. Apple
  silicon experimental builds). It defaults to QEMU there.
- An **experimental warning** label explains the performance / feature limits
  (no Guest Additions, USB, snapshots, saved state).
- `UIWizardNewVM::createVM()` sets `IPlatform::executionBackend` from the
  wizard selection.

## 7. Build notes

Same toolchain as Phase 1 (LLVM 20.1.8 shim; clang 21 miscompiles XPCOM). The
`.xidl` additions regenerate the XPCOM/COM wrappers during the normal
`kmk VBoxSVC VBoxC VBoxManage ...` build. `Config.kmk` adds
`VBOX_PATH_QEMU_OVMF_CODE` (empty = auto-discover).

## 8. Acceptance

See `scripts/qemu-x86-on-arm-phase2-test.sh` (headless, isolated
`VBOX_USER_HOME`, no root). Results recorded in §10.

## 9. Known limitations

In addition to the Phase 1 list:
- EFI boot uses the host QEMU's EDK2 image; Secure Boot / TPM are not configured.
- Audio is output-only in practice (no guest recording validation yet).
- virtio-scsi / NVMe guests need the corresponding drivers; no Guest Additions.
- GUI changes are implemented and their API usage was verified against the
  generated Qt COM wrappers (`KVMExecutionBackend_*`, `CPlatform::SetExecutionBackend`,
  `CSystemProperties::GetSupportedExecutionBackends`, `CConsole::GetExecutionBackend`).
  The full Qt GUI binary build was attempted but is blocked by pre-existing
  Qt 6.12 incompatibilities in the trunk GUI code (the development host's
  Homebrew Qt 6.12 is newer than the trunk targets; e.g. `QFileInfo`/`QFile` are
  no longer transitively included in `UIDetailsElement.cpp` / `VBoxAboutDlg.cpp`).
  Fixing those unrelated GUI sources is out of scope for this feature. The
  headless Main/VBoxManage path — which is exactly the code path the GUI uses
  (`CreateMachine(x86)` → `ApplyDefaults` auto-selects QEMU → `launchVMProcess`
  → Console QEMU boot) — is fully verified.
- QEMU knobs are formal settings but also overridable via ExtraData; the
  ExtraData override wins (documented debug escape hatch).

## 10. Acceptance results

`scripts/qemu-x86-on-arm-phase2-test.sh` — **ALL PHASE 2 ACCEPTANCE CHECKS
PASSED** (2026-12-27, Apple M4, macOS 27.2.1, QEMU 11.2.0, LLVM 20.1.8 build,
isolated `VBOX_USER_HOME`, no root):

- `createvm --execution-backend qemu` (no ExtraData) selects the backend;
  `showvminfo` reports `executionBackend="qemu"`.
- **BIOS boot to guest login** over the QEMU serial socket (Alpine x86_64) via
  the formal backend — Phase 1 acceptance re-proven through the new API.
- **OVMF EFI boot**: `modifyvm --firmware efi` boots; QEMU accepts the pflash
  pair and the per-VM `ovmf-vars.fd` store is created.
- **Audio mapping**: CoreAudio + Intel HDA present in the QEMU argv; VM runs.
- **virtio-scsi mapping**: `virtio-scsi-pci` + `scsi-hd`/`scsi-cd`
  (`channel=0,scsi-id,lun`); VM runs. (QEMU 11.2 uses `scsi-id`, not `target`.)
- **NAT hostfwd**: `--natpf1 ssh,tcp,,2222,,22` produces
  `hostfwd=tcp::2222-:22` in the QEMU argv.
- **Unsupported rejection**: bridged NIC rejected with
  "only NAT (slirp) attachment is supported".

Manual API/settings checks (same build):
- XML persists `<ExecutionBackend type="QEMU"/>` and
  `<QEMU machine="q35" cpuModel="max" display="VNC"/>`; settings version bumps
  to `1.22-macosx`; switching back to VirtualBox removes the non-default tags.
- `modifyvm --execution-backend virtualbox|qemu` round-trips; ARM guest
  selecting QEMU is rejected (`VBOX_E_PLATFORM_ARCH_NOT_SUPPORTED`).
- Legacy Phase-1 `VBoxInternal2/QEMU/Enabled=1` machines still select QEMU.

GUI: wizard selector + experimental warning + details-pane backend badge are
implemented and their API usage verified against the generated Qt COM wrappers.
The full Qt GUI binary build is blocked by pre-existing Qt 6.12 incompatibilities
in unrelated trunk GUI sources (see §9). The functional "create and boot an x86
VM from the GUI" path is provided by the Main-layer auto-selection
(`Platform::i_applyDefaults`) and the identical Console boot chain, verified here
headlessly (BIOS boot-to-login).
