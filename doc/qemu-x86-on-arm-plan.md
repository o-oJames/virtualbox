<!-- $Id$ -->
<!--
## @file
# Implementation plan for running x86 VMs on Apple-silicon hosts using QEMU.
#
# This is a proposal/planning document, not an implemented feature description.
-->

# QEMU x86-on-ARM implementation plan for VirtualBox

Status: proposal / planning document  
Date: 2026-12-25  
Scope: allow VirtualBox on Apple-silicon macOS hosts to run full x86/x86_64 guest VMs using QEMU system emulation.

This plan is for **full x86 OS virtualization**, not Rosetta-style user-space translation. It assumes a new QEMU execution backend, separate from the existing VirtualBox IEM x86-on-ARM path and separate from the existing ARM `GraphicsControllerType_QemuRamFB` option.

---

## 1. Feature definition

### 1.1 Goal

Allow VirtualBox on `darwin.arm64` hosts to create and run x86/x86_64 guest VMs by launching and controlling QEMU system emulation.

Primary target:

```text
Host: Apple Silicon Mac, macOS arm64
Guest: x86 or x86_64 OS
CPU execution: QEMU TCG
Acceleration: none for x86 guests on Apple Silicon
Control: QMP
Display: VNC/SPICE embedded into VirtualBox VM window
```

### 1.2 Non-goals for initial release

Explicitly unsupported at first:

- Rosetta-based x86 virtualization.
- HVF acceleration for x86 guests on Apple Silicon.
- Multi-threaded TCG scaling for x86-on-ARM.
- VirtualBox Guest Additions compatibility.
- Seamless windows.
- VirtualBox shared folders.
- VirtualBox drag-and-drop.
- VirtualBox USB passthrough.
- VirtualBox VRDP compatibility.
- Teleportation.
- Cross-backend saved-state compatibility.
- Windows 11 Secure Boot + TPM out of the box.
- Full OVF appliance import/export parity.

### 1.3 Product positioning

Label the feature as:

```text
x86 VM via QEMU emulation — experimental
```

Do not label it as:

```text
Rosetta-accelerated x86 VM
Hardware-accelerated x86 VM
Native VirtualBox x86 VM on Apple Silicon
```

The biggest product risk is performance. Current QEMU does not safely enable multi-threaded TCG for x86 guests on ARM hosts because ARM has a weaker memory model than x86. Expect single-threaded TCG fallback and limited vCPU scaling.

---

## 2. Hard technical constraints

### 2.1 QEMU accelerator reality

On Apple Silicon:

```text
ARM guest + HVF       → supported, fast
x86 guest + HVF       → not supported
x86 guest + TCG       → supported, slow
x86 guest + Rosetta   → not a full-system VM solution
```

The QEMU backend must use:

```text
-machine ...,accel=tcg
```

and must not assume:

```text
-accel hvf
-accel tcg,thread=multi
```

will work for x86 guests on ARM.

### 2.2 Existing VirtualBox x86-on-ARM is not QEMU

The current tree has:

```text
VBOX_WITH_X86_ON_ARM_ENABLED
VBoxInternal2/EnableX86OnArm
VBOX_WITH_IEM_RECOMPILER
VBOX_WITH_IEM_NATIVE_RECOMPILER
```

That path uses VirtualBox’s own IEM interpreter/recompiler. The QEMU feature should be separate:

```text
VBOX_WITH_QEMU_X86_ON_ARM
VBoxInternal2/QEMU/Enabled
```

Do not silently change the meaning of `EnableX86OnArm`.

### 2.3 License constraint

QEMU is GPLv2-family. VirtualBox OSE is GPLv3. Do not plan to link QEMU code directly into VirtualBox without legal review.

Recommended model:

```text
VirtualBox process
  └── separate QEMU process
        ├── QMP control socket
        ├── VNC/SPICE display socket
        └── optional QGA socket
```

This keeps QEMU at arm’s length and simplifies license compliance.

### 2.4 macOS networking constraint

QEMU `vmnet` networking on macOS may require the restricted `com.apple.vm.networking` entitlement. Do not make vmnet a baseline requirement.

Initial networking should use:

```text
QEMU user-mode networking / slirp
```

which does not require root or vmnet entitlements.

---

## 3. Recommended architecture

### 3.1 High-level design

Introduce a new execution backend abstraction inside Main/client-side VM control.

```text
VBoxSVC
  ├── Machine settings
  ├── Medium registry
  ├── Snapshot metadata
  └── Session control

VirtualBoxVM / VBoxHeadless
  ├── IConsole implementation
  ├── Execution backend selector
  │     ├── VBoxVMM backend       existing
  │     ├── VBoxVMMArm backend    existing
  │     └── QEMU backend          new
  └── QEMU backend
        ├── QEMU process launcher
        ├── QMP client
        ├── QEMU settings translator
        ├── QEMU state machine
        ├── QEMU display bridge
        ├── QEMU input bridge
        └── QEMU guest-agent bridge
```

The QEMU backend should be a child of the per-VM process, not VBoxSVC.

### 3.2 Why not embed QEMU as a library?

Reject for initial implementation:

- GPLv2/GPLv3 integration risk.
- QEMU has its own main loop, threading, signal handling, and device model.
- A QEMU crash could take down VirtualBoxVM.
- Harder sandboxing.
- Harder upstream QEMU updates.
- Harder security review.

Use an external QEMU process controlled over QMP.

### 3.3 Backend selection

Add a backend concept, initially internal:

```text
ExecutionBackend:
  VirtualBox
  QEMU
```

Prototype using ExtraData:

```text
VBoxInternal2/QEMU/Enabled = 1
VBoxInternal2/QEMU/Path = /path/to/qemu-system-x86_64
```

Later formalize through API/XML.

Selection rule:

```text
if host == darwin.arm64
   and guest platform == x86
   and QEMU backend enabled
   and QEMU binary available:
       use QEMU backend
else:
       use existing VirtualBox VMM path or reject
```

---

## 4. Main code areas to change

### 4.1 Build configuration

File:

```text
Config.kmk
```

Add:

```text
VBOX_WITH_QEMU_X86_ON_ARM
VBOX_PATH_QEMU_SYSTEM_X86_64
VBOX_QEMU_MIN_VERSION
VBOX_QEMU_MAX_TESTED_VERSION
```

Suggested defaults:

```text
VBOX_WITH_QEMU_X86_ON_ARM := 0
```

Enable only for:

```text
KBUILD_TARGET = darwin
KBUILD_TARGET_ARCH = arm64
```

Local development override:

```text
VBOX_WITH_QEMU_X86_ON_ARM := 1
VBOX_PATH_QEMU_SYSTEM_X86_64 := /opt/homebrew/bin/qemu-system-x86_64
```

### 4.2 Platform gating

Files:

```text
src/VBox/Main/src-server/SystemPropertiesImpl.cpp
src/VBox/Main/src-server/MachineImpl.cpp
src/VBox/Main/src-server/VirtualBoxImpl.cpp
src/VBox/Main/src-client/ConsoleImpl.cpp
```

Current x86-on-ARM gating uses:

```text
VBoxInternal2/EnableX86OnArm
```

Add separate QEMU gating.

Required behavior:

- `ISystemProperties::supportedPlatformArchitectures` should expose x86 on ARM only when the QEMU backend is available/enabled, or when the existing IEM path is intentionally enabled.
- VM creation should allow x86 guests on ARM when QEMU backend is selected.
- `ConsoleImpl` should branch before loading `VBoxVMM`.
- Existing ARM VM behavior must remain unchanged.

### 4.3 Console/backend abstraction

Files:

```text
src/VBox/Main/include/ConsoleImpl.h
src/VBox/Main/src-client/ConsoleImpl.cpp
```

Current path:

```text
Console::i_powerUpThreadTask()
  → i_loadVMM("VBoxVMM")
  → VMR3Create()
  → VMR3PowerOn()
```

Add:

```text
Console::i_powerUpThreadTask()
  → if QEMU backend:
        QemuBackend::powerUp()
    else:
        existing VMM path
```

Prefer introducing an internal backend interface:

```cpp
class VMExecutionBackend
{
public:
    virtual int powerUp(...) = 0;
    virtual int powerDown(...) = 0;
    virtual int pause(...) = 0;
    virtual int resume(...) = 0;
    virtual int reset(...) = 0;
    virtual int saveState(...) = 0;
    virtual int discardSavedState(...) = 0;
    virtual int takeSnapshot(...) = 0;
    virtual int restoreSnapshot(...) = 0;
    virtual int deleteSnapshot(...) = 0;
    virtual int queryState(...) = 0;
};
```

Then implement:

```text
VBoxVmmExecutionBackend
QemuExecutionBackend
```

If that refactor is too large initially, implement a contained `QemuBackend` branch inside `ConsoleImpl`, but isolate it behind a clean internal interface.

### 4.4 New QEMU backend sources

Suggested new directory:

```text
src/VBox/Main/src-client/qemu/
```

Files:

```text
QemuBackend.cpp
QemuBackend.h
QemuProcess.cpp
QemuProcess.h
QemuQmp.cpp
QemuQmp.h
QemuSettings.cpp
QemuSettings.h
QemuStateMachine.cpp
QemuStateMachine.h
QemuDisplay.cpp
QemuDisplay.h
QemuInput.cpp
QemuInput.h
QemuGuestAgent.cpp
QemuGuestAgent.h
QemuMedium.cpp
QemuMedium.h
QemuNetwork.cpp
QemuNetwork.h
```

Use VBox coding style:

- RT/VBOX types.
- `DECL*` macros for public symbols.
- `static` for internal symbols.
- VBox status codes.
- Doxygen comments.
- No `else` after return/break/continue.
- 4-space indentation.

### 4.5 QMP transport

Use Unix domain sockets.

Reuse IPRT facilities where practical:

```text
src/VBox/Runtime/r3/posix/localipc-posix.cpp
include/iprt/localipc.h
```

Requirements:

- QMP socket in private VM runtime directory.
- Mode `0600`.
- Same-user verification.
- No TCP QMP.
- JSON parsing with size limits.
- Timeout and cancellation support.
- Treat all QMP responses/events as untrusted input.

QMP commands needed initially:

```text
qmp_capabilities
query-status
cont
stop
quit
system_powerdown
system_reset
query-block
query-blockstats
query-cpus-fast
blockdev-add
device_add
device_del
set_password
change-vnc-password
input-send-event
migrate
query-migrate
```

QMP events needed initially:

```text
SHUTDOWN
POWERDOWN
RESET
STOP
RESUME
BLOCK_JOB_ERROR
BLOCK_JOB_COMPLETED
DEVICE_DELETED
RTC_CHANGE
```

### 4.6 Process launch

Use:

```text
RTProcCreateEx()
```

Do not build shell command strings. Build an argv array.

Illustrative QEMU invocation:

```text
qemu-system-x86_64
  -name <vm-name> -uuid <vm-uuid>
  -machine q35,accel=tcg
  -cpu max
  -smp <cpus>
  -m <ram-mb>
  -rtc base=utc
  -drive if=none,id=hd0,file=<disk>,format=<format>
  -device ahci,id=ahci
  -device ide-hd,drive=hd0,bus=ahci.0
  -netdev user,id=net0,hostfwd=...
  -device e1000,netdev=net0,mac=<mac>
  -vga std
  -display none
  -vnc unix:<runtime>/vnc.sock
  -qmp unix:<runtime>/qmp.sock,server=on,wait=off
  -pidfile <runtime>/qemu.pid
  -D <runtime>/qemu.log
```

This is illustrative; exact flags must be validated against the pinned QEMU version.
(QEMU 11.2 rejects the old `-name ...,uuid=` form; use standalone `-uuid`. See the
Phase 0 feasibility report for the validated invocation and other deltas.)

Important:

```text
Do not use -accel hvf for x86 guests on Apple Silicon.
Do not assume MTTCG thread=multi is safe for x86-on-ARM.
```

---

## 5. Settings mapping plan

### 5.1 Machine basics

| VirtualBox setting | QEMU mapping |
|---|---|
| VM name | `-name` |
| VM UUID | `-uuid` or `-name uuid=` |
| RAM | `-m` |
| CPU count | `-smp` |
| x86 vs AMD64 guest | `-cpu` / machine constraints |
| Boot order | `-boot order=` |
| ACPI | machine default / explicit flags |
| IOAPIC | machine default / explicit flags |
| RTC UTC | `-rtc base=utc` |
| Chipset PIIX3 | `-machine pc` |
| Chipset ICH9 | `-machine q35` |
| Firmware BIOS | SeaBIOS |
| Firmware EFI | OVMF |

Initial recommendation:

```text
Default machine: q35
Default CPU: max or a pinned safe TCG CPU model
Default firmware: SeaBIOS for legacy BIOS, OVMF for EFI
```

Bundle or locate OVMF firmware explicitly. Do not assume VirtualBox EFI ROMs are QEMU-compatible.

### 5.2 Graphics

Existing enum:

```text
GraphicsControllerType_QemuRamFB
```

is not a QEMU execution backend. Do not confuse them.

Initial QEMU graphics mapping:

| VirtualBox graphics | QEMU device |
|---|---|
| VBoxVGA | `-vga std` or `-device VGA` |
| VBoxSVGA | initially unsupported or map to vmware-svga with warnings |
| VMSVGA | initially unsupported or map to virtio-vga later |
| QemuRamFB | optional later, not baseline |

Initial baseline:

```text
VGA/stdvga
```

Later:

```text
virtio-vga
bochs-display
ramfb
```

VRAM settings must be validated against the selected QEMU device.

### 5.3 Storage

VirtualBox storage controllers:

```text
IDE
AHCI/SATA
SCSI
SAS
NVMe
virtio-scsi
```

QEMU mapping:

| VirtualBox controller | QEMU device |
|---|---|
| IDE | `ide-hd`, `ide-cd` |
| AHCI | `ahci`, `ide-hd` on AHCI bus |
| NVMe | `nvme` |
| virtio-scsi | `virtio-scsi-pci`, `scsi-hd` |
| SCSI/SAS | limited initial support or reject |

Medium formats:

| VirtualBox format | Initial QEMU strategy |
|---|---|
| RAW | direct |
| VDI | direct if QEMU driver validated |
| VMDK | direct if QEMU driver validated |
| VHD/VHDX | map to vpc/vhdx if validated |
| Differencing VDI | convert/export to qcow2 overlay |
| Encrypted medium | unsupported initially |
| Immutable/undoable | unsupported initially |

Important: VirtualBox medium UUIDs, differencing chains, encryption, and snapshot metadata are not automatically QEMU-compatible.

Initial storage rule:

```text
Support base disks and ISOs.
Use qcow2 for QEMU-side snapshots/overlays.
Reject unsupported medium configurations with clear errors.
```

Later:

```text
Medium conversion layer
VirtualBox snapshot tree → QEMU external snapshot chain
Block throttling / bandwidth control
```

### 5.4 Network

Initial supported mode:

```text
NAT → QEMU user/slirp
```

Mapping:

| VirtualBox network mode | Initial QEMU support |
|---|---|
| NAT | yes, slirp |
| NAT Network | limited/custom slirp later |
| Bridged | no, requires vmnet/root/entitlement |
| Host-only | no, requires vmnet/host interface |
| Internal network | later via socket/hub |
| Not attached | yes |

Adapter mapping:

| VirtualBox adapter | QEMU device |
|---|---|
| PCnet | `pcnet` or `rtl8139` depending on exact type |
| E1000 | `e1000` |
| E1000E | `e1000e` |
| virtio-net | `virtio-net-pci` |

Port forwarding:

```text
INATEngine rules → -netdev user,hostfwd=...
```

MAC address:

```text
INetworkAdapter MAC → -device ...,mac=...
```

Do not require root for baseline NAT.

### 5.5 Audio

Initial:

```text
CoreAudio backend
Intel HDA device
```

Illustrative:

```text
-audiodev coreaudio,id=audio0
-device intel-hda
-device hda-duplex,audiodev=audio0
```

Map:

```text
IAudioAdapter enabled/controller → QEMU audiodev/device
```

### 5.6 USB

Initial:

```text
Unsupported
```

Return:

```text
E_NOTIMPL
```

for:

```text
IConsole::attachUSBDevice
IConsole::detachUSBDevice
```

Later options:

- QEMU `usb-host` passthrough, subject to macOS limitations.
- VirtualBox USB proxy integration.
- SPICE USB redirection.

This is high-risk and should not block the initial feature.

### 5.7 Serial/parallel

Map to QEMU chardevs:

```text
serial → -serial unix:/path or pipe
parallel → optional later
```

Useful for headless debugging and ValidationKit.

### 5.8 Guest Additions and guest integration

Initial:

```text
VirtualBox Guest Additions: unsupported
```

Instead support:

```text
QEMU Guest Agent
SPICE vdagent
virtio drivers
```

QEMU guest agent channel:

```text
-chardev socket,path=<qga.sock>,server=on,wait=off,id=qga0
-device virtio-serial
-device virtserialport,chardev=qga0,name=org.qemu.guest_agent.0
```

SPICE clipboard/resolution agent:

```text
-device virtio-serial
-chardev spicevmc,id=vdagent,name=vdagent
-device virtserialport,chardev=vdagent,name=com.redhat.spice.0
```

Guest requirements:

- Linux: `qemu-guest-agent`, `spice-vdagent`.
- Windows: virtio-win drivers, QEMU GA, SPICE guest tools.

Unsupported initially:

```text
IGuest sessions/processes/files
VirtualBox shared folders
VirtualBox seamless mode
VirtualBox drag-and-drop
VirtualBox Guest Additions update
```

---

## 6. Display and input integration

### 6.1 Phase 1 display

Simplest:

```text
Launch QEMU with its own Cocoa window.
```

Pros:

- Fastest prototype.
- No embedded viewer work.

Cons:

- Poor VirtualBox UX.
- Separate window.
- Harder input capture integration.

### 6.2 Phase 2 display

Recommended product approach:

```text
QEMU VNC or SPICE server on private Unix socket
VirtualBox VM window embeds a VNC/SPICE client widget
```

Options:

- VNC client widget inside Qt GUI.
- SPICE client widget using spice-gtk if licensing/dependencies acceptable.
- Custom framebuffer bridge later.

Initial recommendation:

```text
VNC over Unix socket
```

Requirements:

- Local-only socket.
- Password/ticket if needed.
- No external TCP exposure by default.
- Resize support.
- Keyboard/mouse forwarding.
- Clipboard later via SPICE or VNC extensions.

### 6.3 Input

Two possible paths:

1. VNC/SPICE protocol input.
2. QMP `input-send-event`.

Initial:

```text
Use VNC/SPICE input path.
```

Later:

```text
QMP input for special keys, paste, headless control.
```

Map:

```text
IKeyboard
IMouse
IConsole keyboard/mouse APIs
```

Unsupported initially:

```text
Absolute mouse integration via VirtualBox Additions
Seamless mouse capture
Host key combinations requiring Additions
```

---

## 7. State machine and lifecycle

### 7.1 QEMU status mapping

QEMU `query-status` states:

```text
running
paused
shutdown
crashed
io-error
```

Map to VirtualBox `VMState`:

| QEMU condition | VirtualBox state |
|---|---|
| running | Running |
| paused | Paused |
| shutdown after powerdown | PoweredOff |
| crashed | Aborted |
| io-error | Stuck / Paused with error |
| QMP disconnected unexpectedly | Aborted |
| migrate saving | Saving |
| migrate restoring | Restoring |
| snapshot operation | OnlineSnapshotting / DeletingSnapshot / RestoringSnapshot |

### 7.2 Power operations

| VirtualBox operation | QEMU action |
|---|---|
| powerUp | launch QEMU, connect QMP, cont |
| powerUpPaused | launch QEMU paused, do not cont |
| powerDown | QMP `system_powerdown`, fallback `quit` |
| pause | QMP `stop` |
| resume | QMP `cont` |
| reset | QMP `system_reset` |
| saveState | QEMU migration to file |
| discardSavedState | delete QEMU state file |
| takeSnapshot | QEMU external snapshot / blockdev-snapshot |
| restoreSnapshot | QEMU snapshot load / migration restore |
| deleteSnapshot | QEMU block job / overlay cleanup |

### 7.3 Saved state

Do not attempt to make QEMU saved state compatible with VirtualBox saved state.

Use separate state metadata:

```text
<vm>.qemu-state
<vm>.qemu-state.json
```

Store:

```text
QEMU version
machine type
CPU model
device config hash
disk chain
state file path
creation timestamp
```

Reject restore if configuration changed incompatibly.

### 7.4 Snapshots

Initial:

```text
Offline snapshots only
```

Later:

```text
Live snapshots using QEMU block jobs
```

VirtualBox snapshot tree must be mapped to QEMU overlay chains. This is nontrivial. Do not promise full snapshot parity in phase 1.

---

## 8. API and XML plan

### 8.1 Prototype phase

Use ExtraData:

```text
VBoxInternal2/QEMU/Enabled
VBoxInternal2/QEMU/Path
VBoxInternal2/QEMU/Machine
VBoxInternal2/QEMU/CpuModel
VBoxInternal2/QEMU/Display
```

Avoid `VBoxInternal2/QEMU/ExtraArgs` in product builds. If present at all, restrict to debug builds and document as unsafe.

### 8.2 Formal API phase

Add a backend enum, for example:

```text
VMExecutionBackend
  VirtualBox
  QEMU
```

Possible API additions:

```text
IPlatform::executionBackend
IPlatformProperties::supportedExecutionBackends
ISystemProperties::supportedExecutionBackends
IConsole::executionBackend
```

Or place backend selection under machine/platform settings.

API rules:

- Follow `.xidl` reserved-field and UUID rules.
- Document compatibility impact.
- Do not break existing clients.
- Add new enum values carefully.
- Update generated API wrappers.
- Update webservice mappings if applicable.

File:

```text
src/VBox/Main/idl/VirtualBox.xidl
```

### 8.3 Settings XML

Add backend metadata to machine settings:

```xml
<ExecutionBackend type="QEMU"/>
<QEMU>
  <Machine type="q35"/>
  <CpuModel type="max"/>
  <Display type="VNC"/>
</QEMU>
```

Requirements:

- Backward-compatible reading.
- Defaults for old settings.
- Settings version bump if needed.
- Reject QEMU backend on unsupported hosts.
- Preserve existing VirtualBox VMM settings.

### 8.4 VBoxManage

Files:

```text
src/VBox/Frontends/VBoxManage/VBoxManageMisc.cpp
src/VBox/Frontends/VBoxManage/VBoxManageModifyVM.cpp
src/VBox/Frontends/VBoxManage/VBoxManageInfo.cpp
src/VBox/Frontends/VBoxManage/VBoxManageList.cpp
```

Add:

```text
VBoxManage createvm --platform-architecture x86 --execution-backend qemu
VBoxManage modifyvm <vm> --execution-backend qemu|virtualbox
VBoxManage showvminfo <vm>
VBoxManage list ostypes --platform-architecture x86
VBoxManage startvm <vm>
```

`showvminfo` should display:

```text
Execution backend: QEMU
QEMU path: ...
QEMU machine: q35
QEMU accelerator: tcg
```

### 8.5 GUI

Files under:

```text
src/VBox/Frontends/VirtualBox/src/
```

Add:

- New VM wizard backend selector on Apple Silicon.
- Warning dialog: experimental, slow, limited features.
- Settings pages disable unsupported options.
- Runtime badge: “QEMU x86 emulation”.
- Embedded VNC/SPICE view.
- Clear error messages when QEMU missing/crashes.
- Separate documentation link.

---

## 9. Build, packaging, and signing

### 9.1 QEMU dependency

Development:

```text
Use system/Homebrew QEMU.
```

Product:

```text
Bundle a pinned, tested QEMU binary.
```

Suggested location:

```text
tools/darwin.arm64/qemu/v<pinned-version>/
```

or fetched external package.

Build QEMU with only needed targets:

```text
x86_64-softmmu
```

Enable:

```text
TCG
QMP
VNC
SPICE optional
slirp
CoreAudio
qcow2
vdi
vmdk
vpc/vhdx if validated
```

Disable unused targets/tools to reduce size and attack surface.

### 9.2 Makefile integration

Files:

```text
Config.kmk
src/VBox/Main/Makefile.kmk
src/VBox/Installer/darwin/Makefile.kmk
```

Add conditional sources:

```text
ifdef VBOX_WITH_QEMU_X86_ON_ARM
 VBoxC_SOURCES += ...qemu backend...
endif
```

Follow VBox makefile rules:

- `VBOX`/`VB` prefixes.
- Templates.
- DEFS in `DEFS`, not FLAGS.
- No unrelated refactors.

### 9.3 macOS bundle

Bundle QEMU under:

```text
VirtualBox.app/Contents/MacOS/qemu-system-x86_64
```

or:

```text
VirtualBox.app/Contents/Resources/QEMU/qemu-system-x86_64
```

Also bundle if needed:

```text
OVMF_CODE.fd
OVMF_VARS.fd
SeaBIOS
QEMU licenses
QEMU source offer/notice
```

### 9.4 Signing and entitlements

QEMU TCG needs JIT-related entitlements.

Likely required:

```text
com.apple.security.cs.allow-jit
com.apple.security.cs.allow-unsigned-executable-memory
com.apple.security.cs.disable-executable-page-protection
```

Do not require:

```text
com.apple.security.hypervisor
```

for pure x86 TCG.

Do not baseline-require:

```text
com.apple.vm.networking
```

because vmnet is restricted.

Update:

```text
Config.kmk
src/VBox/Installer/darwin/Makefile.kmk
```

to sign the QEMU helper/binary with appropriate entitlements.

For distribution:

- Developer ID signing.
- Hardened runtime.
- Notarization.
- Provisioning profile if restricted entitlements are used.
- License compliance for QEMU.

---

## 10. Security plan

Follow `SECURITY.md` and treat all guest-controlled input as hostile.

### 10.1 Process isolation

- QEMU runs as separate process.
- QEMU crash must not crash VBoxSVC or GUI.
- Per-VM runtime directory.
- No shared QMP socket between VMs.
- Watchdog for QMP disconnect.
- Kill/reap QEMU on VM stop.
- Prevent orphaned QEMU processes.

### 10.2 Socket security

- QMP: Unix socket, mode 0600.
- VNC/SPICE: Unix socket or localhost-only with authentication.
- QGA: Unix socket, mode 0600.
- Verify same-user access where possible.
- No world-accessible sockets.
- No TCP QMP.

### 10.3 Command construction

- Use argv arrays, not shell strings.
- Validate paths.
- Reject path traversal.
- Reject arbitrary user-supplied QEMU args in product mode.
- Validate disk format/backing chains.
- Do not allow guest-controlled strings to become QEMU options.

### 10.4 Disk image safety

- QEMU block drivers parse hostile images.
- Restrict backing file paths.
- Prefer read-only base images where possible.
- Validate format before launch.
- Limit image chain depth.
- Reject unsupported encrypted/differencing configurations initially.

### 10.5 macOS sandboxing

Investigate macOS sandbox profile for QEMU:

- Allow only VM disk/ISO/runtime paths.
- Allow required sockets.
- Allow network only when configured.
- Deny host filesystem browsing.
- Deny USB initially.
- Deny unnecessary device access.

### 10.6 QMP input validation

- JSON size limits.
- Schema validation.
- Timeout handling.
- Reject unexpected events.
- Fuzz QMP parser.
- Fuzz settings translator.

### 10.7 Logging

- Log QEMU argv with sensitive paths redacted if needed.
- Log QMP commands/events at debug level.
- Capture QEMU stderr to VM log.
- Avoid logging guest secrets.
- Add narrow subsystem logging, not broad noisy logs.

---

## 11. Phased implementation plan

### Phase 0: Feasibility spike

Status: **completed 2026-12-25 — GO for Phase 1 (experimental).** Measured
results, performance baseline and conditions: `doc/qemu-x86-on-arm-feasibility.md`.

Duration estimate: 1–2 weeks.

Tasks:

1. Install/build QEMU with `x86_64-softmmu`.
2. Manually boot x86_64 Linux on Apple Silicon using TCG.
3. Control QEMU using QMP over Unix socket.
4. Display using VNC or Cocoa.
5. Measure boot time and CPU performance.
6. Confirm single-threaded TCG behavior.
7. Test raw/VDI/qcow2 disk attach.
8. Test slirp NAT and port forwarding.

Deliverables:

```text
scripts/qemu-x86-on-arm-spike.sh
doc/qemu-x86-on-arm-feasibility.md   (repo uses doc/, not docs/)
performance baseline                 (embedded in the feasibility report)
go/no-go recommendation              (embedded in the feasibility report)
```

Go/no-go criteria:

- x86_64 Linux boots to login.
- QMP control works.
- Display/input usable.
- Performance acceptable for experimental legacy/light server use.
- No root required for baseline NAT.

### Phase 1: Internal prototype backend

Status: **completed 2026-12-26 — acceptance passed.** Prototype, headless
VBoxManage boot, crash→Aborted and regression checks verified; design and
known limitations: `doc/qemu-x86-on-arm-phase1-design.md`.

Duration estimate: 4–8 weeks.

Tasks:

1. Add `VBOX_WITH_QEMU_X86_ON_ARM`.
2. Add ExtraData prototype flags.
3. Add QEMU process launcher.
4. Add QMP client.
5. Add basic state machine.
6. Branch `ConsoleImpl` power-up path.
7. Support:
   - powerUp
   - powerDown
   - pause
   - resume
   - reset
   - QEMU crash detection
8. Support:
   - RAM/CPU count
   - q35/pc machine
   - BIOS boot
   - IDE/AHCI disk
   - ISO attach
   - NAT/slirp
   - VGA display
   - serial socket
9. Capture QEMU logs.
10. Add basic VBoxManage debug command or ExtraData workflow.

Deliverables:

```text
QEMU backend prototype
Headless x86 Linux boot from VBoxManage
Internal design doc
Known limitations list
```

Acceptance:

```text
VBoxManage startvm boots x86 Linux via QEMU.
QEMU crash marks VM Aborted.
Existing ARM VMs unaffected.
```

### Phase 2: Settings, API, and GUI selector

Status: **completed 2026-12-27 — acceptance passed.** Formal backend API/XML,
VBoxManage options, OVMF EFI, audio/virtio-scsi/NAT-forwarding mapping and
validation verified headlessly; GUI selector/warning implemented (Qt GUI build
not exercised in the dev environment). Design and results:
`doc/qemu-x86-on-arm-phase2-design.md`.

Duration estimate: 6–10 weeks.

Tasks:

1. Formalize backend enum/API.
2. Update `.xidl` with compatibility rules.
3. Add XML settings support.
4. Update `SystemPropertiesImpl`.
5. Update `MachineImpl`.
6. Update `VirtualBoxImpl` creation path.
7. Add VBoxManage options.
8. Add GUI wizard backend selector.
9. Add GUI warnings/badges.
10. Add settings validation.
11. Add unsupported-feature errors.
12. Add OVMF firmware handling.
13. Add audio mapping.
14. Add network adapter mapping.
15. Add storage controller mapping.

Deliverables:

```text
Create x86 QEMU VM from GUI
modifyvm/showvminfo support
Settings persistence
OVMF EFI boot
Audio/NAT/storage mapping
```

Acceptance:

```text
User can create and boot x86 VM from VirtualBox GUI.
Unsupported settings are rejected or disabled clearly.
```

### Phase 3: Embedded display and input

Duration estimate: 4–8 weeks.

Tasks:

1. Replace separate QEMU window with embedded VNC/SPICE.
2. Add Qt display widget.
3. Add keyboard/mouse forwarding.
4. Add resize handling.
5. Add clipboard via SPICE vdagent if chosen.
6. Add QEMU guest agent channel.
7. Add basic guest info via QGA.
8. Add headless display fallback.
9. Add screenshot support if feasible.

Deliverables:

```text
VirtualBox VM window shows QEMU guest display
Keyboard/mouse work
Optional clipboard
QGA guest info
```

Acceptance:

```text
No separate QEMU window required for normal use.
Guest display/input usable inside VirtualBox VM window.
```

### Phase 4: Storage, saved state, and snapshots

Duration estimate: 6–10 weeks.

Tasks:

1. Validate QEMU block format support.
2. Add medium translation layer.
3. Add qcow2 overlay management.
4. Add offline snapshots.
5. Add saved state via QEMU migration.
6. Add restore validation.
7. Add snapshot metadata.
8. Add disk chain cleanup.
9. Add block job error handling.
10. Add medium conversion/export path if needed.
11. Add live snapshot support later.

Deliverables:

```text
Saved state
Offline snapshots
qcow2 overlay chains
Clear incompatibility errors
```

Acceptance:

```text
Save/restore works for supported configurations.
Snapshot restore does not corrupt disks.
Cross-backend restore is rejected safely.
```

### Phase 5: Security, packaging, and signing

Duration estimate: 4–6 weeks.

Tasks:

1. Pin QEMU version.
2. Build minimal QEMU.
3. Bundle QEMU in macOS app.
4. Add license notices/source offer.
5. Sign QEMU with JIT entitlements.
6. Add sandbox profile.
7. Harden socket permissions.
8. Add QMP fuzzing.
9. Add malicious disk image tests.
10. Add orphan process cleanup.
11. Add crash reporting.
12. Notarize package.

Deliverables:

```text
Signed/notarized VirtualBox.app with QEMU backend
Security review report
License compliance report
```

Acceptance:

```text
No root required for baseline NAT/VGA VM.
QEMU crash isolated.
Sockets not world-accessible.
Package passes Gatekeeper/notarization.
```

### Phase 6: Beta hardening and documentation

Duration estimate: 8+ weeks.

Tasks:

1. ValidationKit integration.
2. Linux guest matrix.
3. Windows guest matrix.
4. Performance tuning.
5. QEMU version update policy.
6. Error message polish.
7. Manual/changelog/manpage updates.
8. Beta feedback loop.
9. Crash triage.
10. Final go/no-go for experimental release.

Deliverables:

```text
Experimental feature release
ValidationKit results
User documentation
Known issues list
```

---

## 12. Test plan

### 12.1 Unit tests

Add testcases under appropriate Main/Runtime testcase areas.

Cover:

- QEMU argv generation.
- Settings translation.
- Path validation.
- QMP JSON parsing.
- QMP event handling.
- State machine transitions.
- Medium format mapping.
- Network port forwarding mapping.
- Firmware selection.
- Backend selection logic.

Enable locally with:

```text
VBOX_WITH_TESTCASES=1
```

### 12.2 Mock QEMU tests

Create a mock QMP server.

Test:

- Normal boot.
- Pause/resume.
- Shutdown.
- Crash.
- QMP disconnect.
- Malformed JSON.
- Oversized JSON.
- Unexpected events.
- Block job failure.
- Migration failure.
- Timeout.
- Cancel.

### 12.3 Integration tests

Guest matrix:

```text
Alpine Linux x86_64
Debian x86_64
Ubuntu Server x86_64
FreeBSD x86_64 optional
Windows 10 x86_64 optional
Windows 11 x86_64 later, requires TPM/SecureBoot work
```

Test:

- BIOS boot.
- EFI boot.
- ISO install.
- Disk I/O.
- NAT networking.
- Port forwarding.
- Audio.
- Display resize.
- Keyboard/mouse.
- ACPI shutdown.
- Reboot.
- Pause/resume.
- Save/restore.
- Offline snapshot.
- QEMU crash.
- Disk full.
- Missing QEMU binary.
- Unsupported medium.
- Unsupported network mode.

### 12.4 ValidationKit

Add a new testdriver/testbox path:

```text
darwin.arm64 qemu-x86-on-arm
```

Use:

```text
src/VBox/ValidationKit/testdriver/
src/VBox/ValidationKit/testmanager/
```

Automate:

- VM creation.
- Boot.
- Guest login.
- Network check.
- Disk check.
- Shutdown.
- Snapshot.
- Restore.
- Crash recovery.

### 12.5 Security tests

Cover:

- QMP socket permissions.
- VNC socket permissions.
- Path traversal in disk paths.
- Command injection attempts.
- Malicious qcow2 backing chains.
- Malformed VDI/VMDK.
- Guest-to-host network isolation.
- Orphan QEMU process cleanup.
- Sandbox denial behavior.
- Fuzzed QMP responses.

### 12.6 Regression tests

Ensure:

- Native ARM VMs still work.
- Existing IEM x86-on-ARM flag behavior unchanged.
- x86 hosts unaffected.
- Windows/Linux hosts unaffected.
- Existing snapshots/settings unaffected.
- VBoxManage compatibility preserved.

---

## 13. Performance plan

### 13.1 Baseline measurements

Measure:

- Boot time to login.
- CPU integer benchmark.
- CPU floating-point benchmark.
- Disk sequential I/O.
- Disk random I/O.
- Network throughput.
- Memory usage.
- Translation cache memory.
- GUI display latency.

Compare:

```text
QEMU TCG x86-on-ARM
VirtualBox IEM x86-on-ARM
Native ARM VM via HVF
Remote x86 VM optional
```

### 13.2 Tuning knobs

Investigate:

```text
TB size
CPU model
machine type
disk cache mode
virtio vs emulated devices
slirp vs vmnet later
display protocol
```

Do not enable unsafe MTTCG for x86-on-ARM.

### 13.3 Product expectations

Document clearly:

```text
Suitable for:
  light Linux server VMs
  legacy x86 OS testing
  compatibility testing
  low-performance appliances

Not suitable for:
  heavy Windows desktop workloads
  gaming
  CPU-intensive production workloads
  workloads requiring AVX512
  workloads requiring hardware x86 virtualization
```

---

## 14. Documentation plan

Update:

```text
doc/manual/
doc/manual/user_ChangeLogImpl.xml
VBoxManage manpage sources
README or feature-specific doc
```

Document:

- How to enable QEMU backend.
- Supported macOS versions.
- Supported guest OSes.
- Performance limitations.
- No Guest Additions initially.
- No USB initially.
- NAT-only baseline.
- Snapshot/saved-state limitations.
- QEMU license notices.
- Troubleshooting QEMU missing/crashed.
- How to collect logs.

Add a dedicated page:

```text
doc/manual/user_QemuX86OnArm.xml
```

or equivalent.

---

## 15. Risks and mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| x86-on-ARM TCG is slow | Feature may be unusable for Windows desktop | Position as experimental; target Linux/legacy; benchmark early |
| MTTCG unsafe for x86-on-ARM | Poor vCPU scaling | Do not promise multi-core performance |
| GPLv2/GPLv3 integration | Legal blocker | Separate QEMU process; legal review; source offer |
| Guest Additions gap | Poor UX | Use QGA/SPICE/virtio; document limitations |
| Snapshot incompatibility | Data loss risk | Separate QEMU state; strict validation; offline snapshots first |
| macOS vmnet entitlement | Networking blocker | Baseline slirp NAT; vmnet later |
| QEMU attack surface | Security risk | Sandbox, socket permissions, fuzzing, isolation |
| QEMU version drift | QMP/behavior changes | Pin version; schema validation; upgrade tests |
| Display embedding complexity | UX delay | Phase 1 separate window; Phase 2 VNC/SPICE |
| Windows 11 requirements | Guest compatibility gap | Defer TPM/SecureBoot; start with Linux/Windows 10 |
| Medium format differences | Disk corruption risk | Validate formats; qcow2 overlays; reject unsupported chains |
| API churn | Compatibility risk | ExtraData prototype first; formal API with reserved/UUID rules |

---

## 16. Acceptance criteria for experimental release

The feature is ready for an experimental release when:

1. A user can create an x86/x86_64 VM on Apple Silicon from GUI and VBoxManage.
2. The VM boots using QEMU TCG without root for baseline NAT/VGA.
3. x86_64 Linux installs and boots to login.
4. Power off, pause, resume, reset, and ACPI shutdown work.
5. QEMU crash is isolated and reported as VM abort.
6. Display/input work inside VirtualBox VM window.
7. Saved state and offline snapshots work for supported configurations.
8. Unsupported features fail with clear errors.
9. Existing ARM VMs and non-macOS builds are unaffected.
10. QEMU binary is signed, bundled, and license-compliant.
11. ValidationKit has automated boot/lifecycle tests.
12. Manual/changelog/manpage document limitations.
13. Security review passes for sockets, process isolation, disk parsing, and command construction.

---

## 17. Recommended first concrete steps

If starting implementation now, do these first:

1. **Spike external QEMU control**
   - Boot x86_64 Alpine/Debian.
   - Use QMP Unix socket.
   - Use VNC Unix socket.
   - Measure performance.

2. **Add build flag**
   - `VBOX_WITH_QEMU_X86_ON_ARM`
   - `VBOX_PATH_QEMU_SYSTEM_X86_64`

3. **Add prototype ExtraData**
   - `VBoxInternal2/QEMU/Enabled`
   - `VBoxInternal2/QEMU/Path`

4. **Add QEMU backend branch in ConsoleImpl**
   - Launch QEMU.
   - Connect QMP.
   - Map running/paused/shutdown/crashed.

5. **Support minimal VM config**
   - q35 or pc.
   - TCG.
   - RAM/CPU.
   - IDE/AHCI disk.
   - ISO.
   - NAT/slirp.
   - VGA.
   - serial.

6. **Only then invest in GUI/API/display/snapshots.**

The critical early decision is performance. If QEMU TCG x86-on-ARM is too slow for the intended users, the feature should remain a developer/legacy experimental option rather than becoming a mainstream VirtualBox capability.
