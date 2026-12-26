<!-- $Id$ -->
<!--
## @file
# Phase 1 internal design document: QEMU x86-on-ARM execution backend prototype.
#
# Companion to doc/qemu-x86-on-arm-plan.md (Phase 1) and
# doc/qemu-x86-on-arm-feasibility.md (Phase 0 results).
-->

# QEMU x86-on-ARM backend — Phase 1 internal design

Status: prototype implemented  
Date: 2026-12-25  
Plan: [doc/qemu-x86-on-arm-plan.md](qemu-x86-on-arm-plan.md) (Phase 1)  
Phase 0 report: [doc/qemu-x86-on-arm-feasibility.md](qemu-x86-on-arm-feasibility.md)

---

## 1. Scope

Phase 1 delivers an internal, ExtraData-gated QEMU execution backend for
`darwin.arm64` hosts, separate from the IEM x86-on-ARM path:

- powerUp / powerUpPaused / powerDown / pause / resume / reset / ACPI power button
- QEMU crash detection → `MachineState_Aborted`
- RAM / CPU count, q35 / pc machine, BIOS boot, IDE / AHCI disks, ISO attach,
  NAT (slirp), VGA (`-vga std`), serial Unix socket
- QEMU log capture (`-D` file plus stderr folded into the VM release log)
- VBoxManage ExtraData workflow (no new API yet; that is Phase 2)

Not in scope (later phases): formal API/XML, GUI, embedded display, EFI/OVMF,
audio, snapshots / saved state, medium translation beyond direct attach, USB,
Guest Additions, VRDP, teleportation.

## 2. Architecture

```text
VBoxHeadless / VirtualBoxVM (per-VM process)
  └── Console (Main client)
        ├── m_fQemuBackend selection (ExtraData, at Console::init)
        ├── VMM path (unchanged)  ── VBoxVMM / VBoxVMMArm
        └── QemuBackend           ── new, src/VBox/Main/src-client/qemu/
              ├── QemuSettings     settings → argv translation + validation
              ├── QemuProcess      RTProcCreateEx launch, stderr pipe, wait/kill
              ├── QemuQmp          QMP client (IPRT localipc + RTJson)
              ├── QemuStateMachine QEMU status/event mapping helpers
              └── monitor thread   QMP events + process liveness + stderr pump
                    └── Console::i_onQemuTerminated(expected)
```

QEMU stays a separate child process (GPLv2 arm's-length, plan §2.3). No QEMU
code is linked into VirtualBox.

### 2.1 New files

| File | Purpose |
|---|---|
| `src/VBox/Main/src-client/qemu/QemuBackend.h/.cpp` | Orchestrator: power lifecycle, monitor thread, crash notification |
| `src/VBox/Main/src-client/qemu/QemuProcess.h/.cpp` | Process launch (argv array), stderr capture, wait/terminate, orphan prevention |
| `src/VBox/Main/src-client/qemu/QemuQmp.h/.cpp` | QMP over Unix socket; greeting/capabilities; command/response with ids; event queue; 1 MiB line / 2 MiB buffer caps |
| `src/VBox/Main/src-client/qemu/QemuSettings.h/.cpp` | IMachine → QEMU argv; runtime dir; binary/version validation; unsupported-config rejection |
| `src/VBox/Main/src-client/qemu/QemuStateMachine.h/.cpp` | query-status / event → action mapping |

### 2.2 Modified files

| File | Change |
|---|---|
| `Config.kmk` | `VBOX_WITH_QEMU_X86_ON_ARM` (default 0, darwin.arm64 only), `VBOX_PATH_QEMU_SYSTEM_X86_64`, `VBOX_QEMU_MIN_VERSION` (9.0.0), `VBOX_QEMU_MAX_TESTED_VERSION` (11.2.0) |
| `src/VBox/Main/Makefile.kmk` | Conditional `VBoxC_DEFS`/`VBoxSVC_DEFS` + backend sources |
| `src/VBox/Main/include/Global.h`, `src-all/Global.cpp` | `i_isQemuBackendEnabled()` / `i_getQemuExtra()` (machine ExtraData first, then global) |
| `src/VBox/Main/include/ConsoleImpl.h`, `src-client/ConsoleImpl.cpp` | Backend selection in `init` (skips `i_loadVMM`); QEMU branches in `i_powerUp`, `i_powerUpThreadTask`, `powerDown`, `i_powerDown`, `i_pause`, `i_resume`, `reset`, `powerButton`; new workers `i_powerUpThreadTaskQemu`, `i_powerDownThreadTaskQemu`, `i_powerDownQemu`, `i_onQemuTerminated`; `VMPowerDownQemuTask` (no SafeVMPtr); backend teardown in `uninit` |
| `src/VBox/Main/src-server/MachineImpl.cpp` | `launchVMProcess` platform gate accepts x86-on-ARM when the QEMU backend is enabled |
| `src/VBox/Main/src-server/SystemPropertiesImpl.cpp` | `supportedPlatformArchitectures` keeps x86 on ARM when the QEMU backend is enabled globally |

The existing `VBoxInternal2/EnableX86OnArm` (IEM) semantics are untouched;
the QEMU gates are additive `#ifdef VBOX_WITH_QEMU_X86_ON_ARM` branches.

## 3. Backend selection and ExtraData workflow

Prototype keys (plan §8.1), machine level first, then global:

```text
VBoxInternal2/QEMU/Enabled    "1" selects the QEMU backend
VBoxInternal2/QEMU/Path       QEMU binary override
VBoxInternal2/QEMU/Machine    q35 (default) or pc
VBoxInternal2/QEMU/CpuModel   default "max"
VBoxInternal2/QEMU/Display    "VNC" (default) or "None"
```

Selection happens in `Console::init`: x86 guest on ARM + `Enabled=1` →
`m_fQemuBackend`, no VBoxVMM load. `SystemProperties` exposes x86 on ARM when
the *global* key is set (so `createvm --platform-architecture x86` works);
`Machine::launchVMProcess` accepts machine-level enablement as well.

Headless workflow (the Phase 1 "VBoxManage debug workflow"):

```sh
VBoxManage setextradata global VBoxInternal2/QEMU/Enabled 1
VBoxManage createvm --name qemu-x86 --ostype Linux_64 --platform-architecture x86 --register
VBoxManage modifyvm qemu-x86 --memory 1024 --cpus 2 --nic1 nat --nictype1 82540EM \
    --uart1 0x3F8 4 --uartmode1 file /tmp/serial-dummy --boot1 dvd --boot2 disk --audio none
VBoxManage createmedium disk --filename disk.vdi --size 64 --format VDI
VBoxManage storagectl qemu-x86 --name SATA --add sata --controller IntelAhci
VBoxManage storageattach qemu-x86 --storagectl SATA --port 0 --device 0 --type hdd --medium disk.vdi
VBoxManage storageattach qemu-x86 --storagectl SATA --port 1 --device 0 --type dvddrive --medium alpine-virt-x86_64.iso
VBoxManage startvm qemu-x86 --type headless
# serial console: <VM settings dir>/qemu-runtime/serial.sock
# QMP:            <VM settings dir>/qemu-runtime/qmp.sock
# VNC:            <VM settings dir>/qemu-runtime/vnc.sock
VBoxManage controlvm qemu-x86 pause|resume|reset|poweroff|acpipowerbutton
```

`--uartmode1 file` only satisfies VirtualBox settings validation; the backend
always maps enabled serial port 0 to the private Unix socket.

## 4. Settings mapping (Phase 1)

| VirtualBox | QEMU |
|---|---|
| Name / Id | `-name` / `-uuid` (standalone; QEMU 11.2 removed `-name uuid=`) |
| MemorySize / CPUCount | `-m` / `-smp` |
| Chipset ICH9 / PIIX3 | `-machine q35` / `-machine pc` (ExtraData override) |
| Firmware BIOS | SeaBIOS default; EFI rejected |
| RTCUseUTC | `-rtc base=utc` / `base=localtime` |
| IDE controller | `-device piix3-ide,id=ideN` + `ide-hd`/`ide-cd` on `ideN.P.D` |
| SATA (IntelAhci) | `-device ahci,id=ahciN` + `ide-hd`/`ide-cd` on `ahciN.P` |
| Boot order | `bootindex=` on first matching DVD/HDD attachment |
| Medium format RAW/VDI/VMDK/VHD/VHDX | `format=raw/vdi/vmdk/vpc/vhdx` |
| DVD / readOnly medium | `readonly=on` |
| NAT adapter | `-netdev user,id=netN` + device by adapter type (pcnet/e1000/e1000e/virtio-net-pci), `mac=` |
| Graphics | `-vga std -display none` + `-vnc unix:` (unless Display=None) |
| Serial port 0 enabled | `-serial unix:...,server=on,wait=off` |
| — | `-accel tcg` (never hvf, never thread=multi), `-qmp unix:...,server=on,wait=off`, `-pidfile`, `-D` |

Rejected with clear errors: snapshots present, EFI, non-IDE/SATA controllers,
differencing media, non-absolute/missing medium paths, unsupported formats,
empty DVD attachments, non-NAT attachments (except NotAttached), unsupported
adapter types, AHCI device != 0, machine types other than q35/pc, socket paths
> 100 chars, QEMU older than `VBOX_QEMU_MIN_VERSION`. Tolerated with a release-log
warning: audio enabled, VRDE enabled (ignored; use the VNC socket).

## 5. Lifecycle and state mapping

- **powerUp**: `i_powerUpThreadTaskQemu` locks media (server-side metadata),
  translates settings, validates the binary version, launches QEMU, connects
  QMP (30 s retry), negotiates capabilities, applies `stop`/`cont` for
  powerUpPaused, starts the monitor thread, then sets Running/Paused via
  `i_setMachineState` (server sync via `mControl->UpdateState`). Progress and
  `EndPowerUp` mirror the VMM path. Failure before Running → PoweredOff.
- **pause/resume/reset/powerButton**: QMP `stop`/`cont`/`system_reset`/
  `system_powerdown`; pause/resume set Paused/Running on success.
- **powerDown**: `VMPowerDownQemuTask` → `i_powerDownQemu`: Stopping →
  ACPI powerdown (30 s grace) → `quit` → terminate; final state PoweredOff.
- **Guest-initiated shutdown**: monitor sees POWERDOWN/SHUTDOWN events
  (expected) and process exit → `i_onQemuTerminated(true)` →
  BeginPoweringDown → power-down task → PoweredOff.
- **Crash / QMP loss**: monitor detects process exit without a shutdown event,
  or a broken QMP connection (terminates QEMU if still alive) →
  `i_onQemuTerminated(false)` → **Aborted**.
- **uninit**: backend `i_uninit` stops the monitor, ensures QEMU is dead,
  closes logs, removes socket/pid files (logs are kept).

QEMU `query-status` mapping helpers live in QemuStateMachine (running, paused,
shutdown, crashed, io-error); Phase 1 drives state from commands + termination
events rather than polling query-status.

## 6. Security posture (plan §10, Phase 1 subset)

- argv array via `RTProcCreateEx`; no shell strings; guest strings never become
  QEMU options; medium paths must be absolute and exist.
- Private runtime dir `0700` next to the machine settings; sockets created by
  QEMU under `umask`-controlled process (dir restricts access); socket paths
  length-checked; no TCP QMP/VNC.
- QMP input treated as untrusted: 1 MiB per-line and 2 MiB buffer caps, JSON
  parsed with IPRT's parser, malformed/oversized messages drop the connection
  (→ crash handling). Same-user verification attempted via
  `RTLocalIpcSessionVerifySameUser` (best effort on macOS).
- Orphan prevention: monitor + powerDown + uninit all terminate/reap QEMU;
  stale socket/pid files removed before relaunch.
- QEMU stderr captured through a pipe into `qemu-stderr.log` and the VM release
  log; QEMU's own log via `-D qemu.log`.
- Not yet done (Phase 5): sandbox profile, hardened-runtime signing/JIT
  entitlements, QMP fuzzing, malicious-image tests, socket chmod hardening
  beyond directory protection.

## 7. Build notes (this checkout)

The GitHub mirror is not build-ready by default (see README notes). What was
needed locally (all machine-local, not source changes):

1. `git submodule update --init kBuild`; kStuff is an SVN external missing from
   the mirror — populated `kBuild/src/lib/kStuff` from a kBuild mirror.
2. Bootstrap kmk: `CFLAGS='-std=gnu89 ...' ./kBuild/env.sh --full make -f
   bootstrap.gmk` (kmk's K&R sources); sed stage needs `-std=gnu2x` plus
   `__attribute__` spellings in its generated config.h (clang rejects C2x
   attribute positions); texinfo for makeinfo; `KBUILD_SVN_REV := 3500` stamped
   into the generated SvnInfo.kmk (no SVN metadata; VirtualBox requires ≥ 3074).
3. `configure.py --build-target=darwin --build-arch=arm64 --build-type=release
   --disable-hardening --disable-docs --disable-sdl --disable-opengl
   --disable-additions --disable-validationkit --disable-extpack --disable-python
   --disable-dtrace --disable-pylint --with-macossdk-path=<27.3 SDK>
   --with-xcode-path=<shim with usr/bin/clang>`; `KBUILD_PATH=$PWD/kBuild/kBuild`;
   venv with `packaging` for the configure checks.
4. `LocalConfig.kmk`: `VBOX_WITH_QEMU_X86_ON_ARM := 1`,
   `VBOX_PATH_QEMU_SYSTEM_X86_64`, `VBOX_WITHOUT_HARDENING := 1`,
   `PATH_TOOL_CLANGXXMACHO` → Xcode toolchain (CLT clang is 12.0.5, too old for
   the 27.3 SDK libc++), `PATH_TOOL_VBoxXClangMacho` (dxmt makefile parses it),
   `PATH_SDK_MACOSX110` → 27.3 SDK.
5. Quote the generated `env.sh` PATH line (contains spaces); `source env.sh`;
   `kmk -j8 VBoxRT VBoxSVC VBoxC VBoxSVCM VBoxXPCOMIPCC VBoxManage VBoxHeadless
   VBoxXPCOMBase-xpt-inst`.  The XPCOM component set matters: `components/`
   must contain `VBoxC.dylib`, `VBoxSVCM.dylib`, `VBoxXPCOMIPCC.dylib`,
   `VirtualBox_XPCOM.xpt` and `VBoxXPCOMBase.xpt` (the latter is an install
   target, not a default dependency of the frontends).
6. Toolchain: the CLT clang (12.0.5) is too old for the 27.3 SDK libc++; use
   the Xcode toolchain.  Xcode 27.3 ships clang 21 while trunk's macOS tool
   files target clang 20 (`VBoxXClangMacho` v20.*); see §7.1 for the
   clang-21 XPCOM issue observed during bring-up.

### 7.1 clang-21 XPCOM miscompile (bring-up finding)

Building with Xcode 27.3's clang 21 (`-O2`) produced binaries whose XPCOM
component loading crashed with a NULL factory in
`nsGenericModule::GetClassObject` (both VBoxManage and VBoxSVC), while the
installed 7.2.6 release built with clang 20 worked.  Rebuilding with
Homebrew LLVM 20.1.8 (`PATH_TOOL_CLANGXXMACHO`, with plain `ar`/`strip`
cctools shims) fixed it.  Until trunk's tool files are validated against
clang 21, use clang 20 for this backend's build/test work.  Other bring-up
fixes: `RTFILE_O_OPEN_CREATE` (not `OPEN|CREATE`) for the stderr log; MAC
addresses need colon formatting for QEMU; the QMP greeting must be detected
via a flag because the poll loop consumes it; `i_queryVersion` must copy the
parsed digits (count-only loop left the buffer empty); PIIX3 IDE attachments
use `bus=<id>.<channel>,unit=<device>` (not a three-level bus name).

## 8. Known limitations (Phase 1)

1. darwin.arm64 only; build flag off by default.
2. Single-threaded TCG; no vCPU scaling; no HVF; experimental performance only
   (Phase 0 baseline: ~10 s boot, ~65 MB/s SHA-256 on M4).
3. BIOS only; EFI/OVMF is Phase 2.
4. No snapshots, no saved state, no differencing/encrypted media; VMs with a
   current snapshot refuse to start.
5. NAT/slirp only; no bridged/host-only/internal/NAT-network; NAT redirect
   (hostfwd) rules are not translated yet.
6. No audio, USB, Guest Additions, shared folders, clipboard, DnD, seamless,
   VRDP, teleportation; related API calls fail or are ignored with warnings.
7. Display is a private VNC Unix socket; no embedded VM window yet (Phase 3).
   VGA console input works through VNC; no Additions mouse integration.
8. Serial port 0 only; parallel ports ignored.
9. Medium formats RAW/VDI/VMDK/VHD/VHDX via QEMU block drivers; VirtualBox
   medium UUIDs/snapshot metadata are not interpreted by QEMU.
10. ExtraData prototype only; no `.xidl`/XML/VBoxManage/GUI surface yet
    (Phase 2). `showvminfo` does not display QEMU details yet.
11. QMP client is command-serialized with a polling monitor (50 ms); no
    out-of-band command cancellation yet; io-error is not surfaced as Stuck.
12. Socket permissions rely on the 0700 runtime dir; explicit 0600 chmod and
    peer-credential hardening are Phase 5.
13. QEMU version drift: validated against 11.2.0; newer versions only warn.

## 9. Verification

Acceptance (plan Phase 1):

```text
VBoxManage startvm boots x86 Linux via QEMU.   (headless, Alpine virt 3.25.1)
QEMU crash marks VM Aborted.                   (kill -9 QEMU)
Existing ARM VMs unaffected.                   (ARM createvm + non-QEMU gating)
```

Test procedure and results are recorded in §10 (filled in by the acceptance
run) and the raw logs live in `/tmp/vbox-phase1-test.log`.

## 10. Acceptance run results

Run: 2026-12-26, host Apple M4 / macOS 27.2.1, QEMU 11.2.0 (Homebrew),
VirtualBox 7.2.97 trunk build (clang 20, release, hardening off),
`VBOX_USER_HOME=/tmp/vbox-p1-home`, guest Alpine virt 3.25.1 x86_64 ISO,
64 MiB VDI disk, NAT/slirp, serial socket.  Test script:
`/tmp/vbox-phase1-test.sh` (log: `/tmp/vbox-phase1-test.log`).

| Acceptance item | Result |
|---|---|
| `VBoxManage startvm --type headless` boots x86 Linux via QEMU | PASS — login prompt + root login + `uname -a` (x86_64) over the serial socket |
| pause / resume / reset via `VBoxManage controlvm` | PASS — VMState paused → running → running |
| QEMU crash marks VM Aborted | PASS — `kill -9` QEMU → VMState aborted |
| Clean poweroff, no orphan | PASS — VMState poweroff, no QEMU process left |
| Existing ARM VMs unaffected | PASS — ARM `createvm` works; x86 VM rejected with the original platform-architecture error when the QEMU flag is off |
| Flag-off build | PASS — VBoxSVC/VBoxC/VBoxManage compile and link with `VBOX_WITH_QEMU_X86_ON_ARM=0` |
| q35 / ICH9 machine path | PASS — separate VM with `--chipset ich9` boots to login via `-machine q35`, clean poweroff |
| IDE (PIIX4) storage path | PASS — separate VM with an IDE controller boots to login (`piix3-ide`, `bus=ideN.P,unit=D`), clean poweroff |

Notes / rough edges observed:

- Immediately after a crash, `showvminfo` can briefly report "object is not
  ready" while the session tears down; the state settles to aborted.
- The QMP socket is single-client: external tools cannot attach while the
  backend monitor owns it (by design for Phase 1).
- `VBoxManage modifyvm --audio` is deprecated upstream; use `--audio-driver`.
- Boot to login was ~10–15 s (consistent with the Phase 0 baseline).
