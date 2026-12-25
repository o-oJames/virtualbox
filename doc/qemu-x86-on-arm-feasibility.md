<!-- $Id$ -->
<!--
## @file
# Phase 0 feasibility report: x86/x86_64 VMs via QEMU TCG on Apple-silicon hosts.
#
# Records the measured results of the Phase 0 spike defined in
# doc/qemu-x86-on-arm-plan.md, produced by scripts/qemu-x86-on-arm-spike.sh.
-->

# QEMU x86-on-ARM feasibility report (Phase 0)

Status: **spike complete — GO for Phase 1 (experimental feature)**  
Date: 2026-12-25  
Plan: [doc/qemu-x86-on-arm-plan.md](qemu-x86-on-arm-plan.md) (Phase 0)  
Spike script: `scripts/qemu-x86-on-arm-spike.sh`

---

## 1. Verdict

**GO.** All five Phase 0 go/no-go criteria pass on an Apple M4 host, on both the
`q35` and `pc` machine types, entirely unprivileged:

| Criterion | Result |
|---|---|
| x86_64 Linux boots to login | PASS — Alpine virt 3.25.1, ~10 s to login prompt |
| QMP control works | PASS — Unix socket; status/pause/resume/ACPI shutdown/screendump |
| Display/input usable | PASS — VNC over Unix socket; framebuffer + key-event input verified |
| Performance acceptable for experimental legacy/light server use | PASS — see baseline in §5 |
| No root required for baseline NAT | PASS — slirp user-mode NAT + hostfwd as uid 501 |

The feature is viable as an **experimental, single-threaded, light/legacy x86
VM option**. It is not viable as a performance-competitive mainstream x86
virtualization path on Apple Silicon (see §5, §6). Proceed to Phase 1 with the
conditions in §11.

## 2. Test environment

| Item | Value |
|---|---|
| Host | Mac16,12, Apple M4 (`machdep.cpu.brand_string`), 10 cores (4P + 6E), 24 GiB RAM |
| Host OS | macOS 27.2.1 (26B131), Darwin 27.2.0 `RELEASE_ARM64_T8132`, arm64 |
| QEMU | 11.2.0 (Homebrew `arm64` bottle), `qemu-system-x86_64` + `qemu-img` |
| Orchestrator | Python 3.15.3 (Homebrew), bash; spike runs as uid 501 (non-root) |
| Guest ISO | `alpine-virt-3.25.1-x86_64.iso`, 71,303,168 bytes, sha256 `898a1dbca84095f8d154feb34c190d2e7d0c158057bf4013b41b666212d57352` (checksum verified against Alpine's published `.sha256`) |
| Guest kernel | Linux 7.3.9-0-virt #1-Alpine SMP PREEMPT_DYNAMIC 2026-12-15 x86_64 |
| Guest CPU model | `-cpu max` → "QEMU TCG CPU version 2.5+", 2 vCPUs, 1024 MB RAM (969 MB usable) |
| VM config | `-machine q35` (also `pc`), `-accel tcg`, SeaBIOS, `-vga std`, `e1000` + slirp, explicit `-device ahci` with ISO + 3 scratch disks |

## 3. Method

Reproduce with:

```sh
brew install qemu                      # task 1: QEMU with x86_64-softmmu
scripts/qemu-x86-on-arm-spike.sh       # q35, default TCG
scripts/qemu-x86-on-arm-spike.sh --machine pc    # PIIX3 mapping check
scripts/qemu-x86-on-arm-spike.sh --mttcg         # thread=multi probe run
```

The script (single file, bash + embedded Python) downloads and checksum-verifies
the Alpine virt ISO on first use, creates 64 MiB raw/VDI/qcow2 scratch disks with
`qemu-img`, launches QEMU with an argv array (no shell strings), and automates:

- QMP over `unix:<run>/qmp.sock`: greeting, `qmp_capabilities`, `query-status`,
  `query-cpus-fast`, `query-block`, `query-blockstats`, `stop`/`cont`,
  `screendump`, `system_powerdown`, `quit`; collects async events.
- Guest serial console over `unix:<run>/serial.sock`: waits for the login
  prompt (the virt ISO enables `console=ttyS0` by default), logs in as root,
  runs marker-delimited commands for benchmarks and I/O tests.
- VNC over `unix:<run>/vnc.sock`: RFB 003.008 handshake, 32-bpp truecolor raw
  framebuffer capture to PPM, and guest input via RFB key events (typed a root
  login plus `touch /tmp/vnc-input-ok` on the VGA console, verified from serial).
- slirp NAT: guest `udhcpc`, outbound DNS+HTTP (`wget`), and host→guest port
  forwarding (`127.0.0.1:18080` → guest `:8080`, one-shot `nc` HTTP listener).
- Single-threaded TCG evidence: `query-cpus-fast` thread IDs plus per-thread
  CPU sampling (`ps -M`) under a guest CPU load, and a `-accel tcg,thread=multi`
  startup probe and full comparison run.
- Lifecycle: ACPI shutdown via `system_powerdown` (guest `acpid`), process
  reaping, orphan check; socket permission verification (0600, dir 0700).

Each run writes `results.json`, `summary.md`, `serial-console.log`,
`qemu-stderr.log`, `host-info.txt`, `socket-perms.txt`, VNC/screendump PPMs and
the disk images to `/tmp/vbox-qemu-x86-spike/run-<machine>[-mttcg]-<timestamp>/`.
The script exits non-zero unless every go/no-go criterion passes.

Final evidence runs (2026-12-25, all unprivileged):

| Run | Machine | Accel | Result |
|---|---|---|---|
| `run-q35-20261225-143217` | q35 | `tcg` (default) | **GO** — all checks pass |
| `run-q35-mttcg-20261225-143338` | q35 | `tcg,thread=multi` | **GO**; `mttcg_active` FAIL → single-threaded fallback (§6) |
| `run-pc-20261225-143516` | pc (PIIX3) | `tcg` (default) | **GO** — all checks pass |

Earlier runs the same day were script-development iterations (VDI create-option
fix, QEMU 11.2 `-uuid` fix, serial-output parsing fixes, guest DHCP setup,
`nc` instead of the missing busybox `httpd` applet); they are superseded by the
three runs above.

## 4. Phase 0 task results

1. **Install/build QEMU with `x86_64-softmmu`** — done via Homebrew `qemu`
   11.2.0; `qemu-system-x86_64` present and functional. A product build should
   pin and minimize this (plan §9.1).
2. **Boot x86_64 Linux on Apple Silicon using TCG** — Alpine virt 3.25.1 boots
   to the serial login prompt in **~10 s** and logs in (root, no password, live
   ISO). Works on both `q35` and `pc`; SeaBIOS boots the ISO from the explicit
   AHCI CD-ROM (`bootindex=0`).
3. **Control QEMU using QMP over Unix socket** — full handshake and command
   set above worked; observed events: `STOP`, `RESUME`, `VNC_CONNECTED`,
   `VNC_INITIALIZED`, `VNC_DISCONNECTED`, `POWERDOWN`, `RTC_CHANGE`, `SHUTDOWN`.
   `query-block` correctly reported inserted formats `raw`, `vdi`, `qcow2`.
4. **Display using VNC** — RFB over a private Unix socket; 1280×800
   framebuffer captured (2.84% non-black pixels: VGA text console), input via
   VNC key events verified end-to-end; QMP `screendump` cross-check saved.
   Cocoa display was not needed.
5. **Measure boot time and CPU performance** — see §5.
6. **Confirm single-threaded TCG behavior** — confirmed, including the silent
   `thread=multi` fallback nuance (§6).
7. **Test raw/VDI/qcow2 disk attach** — all three attached via AHCI; guest saw
   `sda`/`sdb`/`sdc`; 8 MiB random-pattern write+read-back **sha256 matched on
   every format**; 64 MiB sequential I/O measured (§5). VDI created dynamic
   (`qemu-img create -f vdi -o static=off`). Disk→format attribution used AHCI
   port order (the live ISO's busybox lacks `hdparm`), cross-checked against
   QMP `query-block`.
8. **Test slirp NAT and port forwarding** — guest DHCP lease 10.0.2.15 from
   10.0.2.2, DNS 10.0.2.3; outbound DNS+HTTP OK; host→guest forwarded port
   verified with a real HTTP request/response. **No root, no vmnet
   entitlement, no TAP/tun device.**

## 5. Performance baseline

Primary run: `run-q35-20261225-143217` (q35, default TCG, 2 vCPUs, 1024 MB).
Ranges across the three final runs in parentheses. Guest timings are host-side
wall time around marker-delimited serial commands (include console overhead,
which is small relative to the measured intervals).

| Metric | Value | Notes |
|---|---|---|
| Boot to login prompt | **10.4 s** (10.1–10.7 s) | QEMU launch → serial `login:` |
| CPU: busybox `sha256sum` | **64.8 MB/s** (62.5–65.2) | 128 MiB of zeros, software SHA-256 |
| CPU: awk integer loop | **0.17 Mops/s** (0.16–0.17) | 2M iterations `s+=i%7` (~11.5–12.4 s) |
| CPU: awk FP loop | **0.17 Mops/s** | 1M iterations `s+=i*0.5` (~5.9–6.0 s) |
| Memory copy | **792 MB/s** (790–792) | `dd /dev/zero → /dev/null`, 2 GiB |
| Disk raw write / read | **190.6 / 286.1 MB/s** (187.1–191.7 / 285.5–291.1) | 64 MiB sequential, `conv=fsync` |
| Disk VDI write / read | **187.9 / 298.9 MB/s** (139.1–191.7 / 294.5–298.9) | dynamic VDI |
| Disk qcow2 write / read | **189.4 / 299.6 MB/s** (187.7–192.8 / 298.7–299.6) | |
| Disk integrity | sha256 match | 8 MiB urandom pattern, all 3 formats |
| NAT outbound (small) | 0.70 s (0.69–0.77 s) | DNS + HTTP GET of Alpine `MIRRORS.txt` |
| NAT throughput | **0.31 MB/s** (0.30–0.33) | 0.5 MiB `APKINDEX.tar.gz` over slirp |
| Host port forward | verified | host `127.0.0.1:18080` → guest `:8080` |
| VNC framebuffer | 1280×800 | raw encoding, local Unix socket |

Native host reference (rough context only): the same awk loops under the host's
BSD awk (version 20200816, native arm64) run at 24.35 Mops/s integer and
25.76 Mops/s FP — i.e. the guest is ~140× slower on these loops. **Caveat:** the
guest uses busybox awk, a much slower implementation than BSD awk even without
emulation, so this ratio is an upper bound on TCG overhead, not a pure
emulation-cost measurement. The absolute guest numbers above are the baseline
of record. No VirtualBox IEM or HVF-ARM comparison was possible in this spike
(§9).

Interpretation:

- Boot and interactive console use are comfortably fast; light Linux server /
  legacy / compatibility-testing workloads are realistic.
- CPU-bound guest work runs roughly an order of magnitude (or more) slower than
  native; heavy desktop/production workloads are out of scope, as the plan
  anticipates.
- Disk I/O through QEMU's block layer is good (≈190 MB/s write, ≈300 MB/s read
  on this host); slirp throughput is modest (~0.3 MB/s for the small test
  transfer — slirp is CPU-bound under TCG and was measured with a single small
  file; treat as indicative, not a ceiling).
- **There is no vCPU scaling:** all vCPUs share one TCG thread (§6). Adding
  vCPUs does not add CPU throughput.

## 6. Single-threaded TCG / MTTCG finding

Confirmed on QEMU 11.2.0, x86_64 guest on Apple M4:

- With default `-accel tcg` and `-smp 2`, `query-cpus-fast` reports **the same
  `thread-id` for both vCPUs** (e.g. `[35871, 35871]`), and under a guest CPU
  load one host thread holds **98–99%** of QEMU's CPU (`ps -M` samples in
  `results.json`).
- With explicit `-accel tcg,thread=multi`, QEMU 11.2 **accepts the option
  without error or warning** (startup probe stayed alive; `qemu-stderr.log`
  empty) but **still runs single-threaded**: identical thread IDs
  (`[36815, 36815]`) and 99% single-thread dominance under load. The spike's
  `mttcg_active` check fails, i.e. MTTCG does not engage.

This matches upstream: MTTCG requires the host memory model to be at least as
strong as the guest's; ARM is weaker than x86, so x86-on-ARM is unsupported
(QEMU `devel/multi-thread-tcg` documentation; qemu-project issue #1684).

**Integration consequence:** the backend must not pass `thread=multi`, must not
expect QEMU to reject it, and must not promise multi-core performance. The
plan's constraint (§2.1) holds; the silent-fallback behavior is a new nuance
the plan's illustrative argv did not capture.

## 7. QEMU 11.2 integration notes (deltas vs. the plan's examples)

- `-name <name>,uuid=<uuid>` is **rejected** by QEMU 11.2 (`Invalid parameter
  'uuid'`); use `-name <name>` plus the standalone `-uuid <uuid>` option. The
  plan §4.6 example must be adjusted when implementing Phase 1.
- VDI creation uses `-o static=off` for dynamic images; `subformat=dynamic`
  (VMDK/VHD syntax) is rejected by the VDI driver.
- `-vnc unix:<path>`, `-qmp unix:<path>,server=on,wait=off`,
  `-serial unix:<path>,server=on,wait=off` all work as the plan expects.
- An explicit `-device ahci,id=...` with `ide-hd`/`ide-cd` children works on
  both `q35` and `pc`; SeaBIOS boots the AHCI CD-ROM with `bootindex=0`.
- VNC on a Unix socket offers security type `None` (no password); acceptable
  only because the socket is private (0600 inside a 0700 dir). Product code
  must keep that invariant (plan §10.2).
- Guest-side (Alpine virt live ISO): serial console is enabled by default;
  networking is **not** auto-configured (`udhcpc` needed); busybox lacks the
  `httpd` and `hdparm` applets (the spike uses `nc` for the listener and AHCI
  port order for disk mapping). These are guest-image properties, not QEMU
  limits, but Phase 1 test automation must account for them.

## 8. Security observations from the spike

- Runtime directory 0700; QMP/VNC/serial sockets verified **0600**; all run
  files 0600 (`umask 077`). No TCP QMP/VNC; no world-accessible sockets.
- Entire spike ran **unprivileged** (uid 501); slirp needs no root/vmnet.
- QEMU launched via an **argv array**, no shell command strings; guest strings
  never became QEMU options.
- QMP responses/events and VNC/serial input were parsed as untrusted data
  (bounded reads, marker/shape-based parsing). The spike's JSON parsing is a
  prototype: product code must add the size/schema limits of plan §4.5/§10.6.
- Same-user peer verification was not implemented in the spike (macOS
  `LOCAL_PEERCRED` is the mechanism); the 0700 directory provides the
  protection here. Product should verify peers explicitly.
- Orphan prevention verified: QEMU reaped after ACPI shutdown (exit code 0),
  `kill -0` confirms no leftover process; the script kills QEMU before waiting
  on it if the orchestrator dies, and an EXIT trap covers abnormal exits.
- QEMU crash isolation was not exercised (no crash injected); that belongs to
  Phase 1 acceptance ("QEMU crash marks VM Aborted").
- TCG JIT worked unprivileged with the Homebrew (ad-hoc signed, non-hardened)
  binary. Bundling under hardened runtime will need the JIT entitlements the
  plan lists (§9.4); not tested here.

## 9. Limitations / not covered by Phase 0

- **No VirtualBox IEM x86-on-ARM comparison** — this checkout is not
  build-ready (see the macOS build-readiness notes in `README.md`); the IEM
  path needs a full VirtualBox build with `VBOX_WITH_X86_ON_ARM_ENABLED`.
- **No HVF ARM-guest comparison** (plan §13.1 lists it as a comparison target;
  optional for the spike, not run).
- **VDI provenance:** disks were created by `qemu-img` (dynamic VDI), not by
  VirtualBox `VBoxManage createmedium`. Same format, but VirtualBox-produced
  media (and differencing chains) remain to be validated in Phase 4.
- Not tested: Windows guests, EFI/OVMF, audio, SPICE, USB, QGA, snapshots /
  saved state, >2 vCPUs, long-run stability, hostile disk-image fuzzing,
  macOS sandbox profiles, signing/notarization, GUI embedding.
- Benchmarks are microbenchmarks on a live ISO (tmpfs root), not installed-OS
  application workloads; slirp throughput used one small transfer.
- Performance numbers are single-host (M4); other Apple Silicon generations
  will differ.

## 10. Go/no-go criteria (plan Phase 0)

| Criterion | Evidence | Verdict |
|---|---|---|
| x86_64 Linux boots to login | `boot_to_login`, `guest_login` checks; serial log | PASS |
| QMP control works | `qmp_*`, `acpi_shutdown` checks; event list | PASS |
| Display/input usable | `vnc_display`, `guest_input` (RFB key events), `qmp_screendump` | PASS |
| Performance acceptable (experimental legacy/light server) | §5 baseline; spike floor: boot ≤ 300 s and SHA-256 ≥ 5 MB/s | PASS |
| No root for baseline NAT | `nat_outbound_dns_http`, `hostfwd_inbound`, `no_root_required` (uid 501) | PASS |

## 11. Recommendation

**Proceed to Phase 1 (internal prototype backend)** with these conditions:

1. Pin **QEMU 11.2.0** as the tested version (`VBOX_QEMU_MIN_VERSION` /
   `VBOX_QEMU_MAX_TESTED_VERSION`); re-validate argv/QMP on every bump — the
   `-name uuid=` removal shows flags drift between releases.
2. Default `-machine q35,accel=tcg` (use `-machine q35 -accel tcg` form),
   `-cpu max`; `pc` also works. **Never** `-accel hvf` or `thread=multi` for
   x86 guests; do not rely on QEMU rejecting `thread=multi` (§6).
3. Baseline devices as validated here: AHCI + `ide-hd`/`ide-cd`, `e1000` +
   slirp with `hostfwd`, `-vga std`, VNC/QMP/serial on private Unix sockets
   (0600 in a 0700 per-VM runtime dir), `-pidfile`, `-D` log capture.
4. Use standalone `-uuid`; build argv arrays; treat all QMP/VNC/serial data as
   untrusted; implement the size limits, peer verification, watchdog and
   orphan cleanup the spike only approximates.
5. Position and document the feature as *experimental, single-threaded,
   light/legacy x86 emulation* — boot ~10 s, SHA-256 ~65 MB/s, no vCPU scaling.
6. Keep the IEM `EnableX86OnArm` path untouched; the QEMU backend stays a
   separate process and a separate flag (`VBOX_WITH_QEMU_X86_ON_ARM`), per plan.
7. Defer snapshot/saved-state parity, Windows 11, USB, Additions, and embedded
   display to their planned phases; the spike validates the plan's phasing.

## 12. Artifacts and reproduction

Raw artifacts (logs, `results.json`, `summary.md`, PPM screenshots, scratch
disks, host info) live under `/tmp/vbox-qemu-x86-spike/`:

```text
run-q35-20261225-143217/        # primary baseline (GO)
run-q35-mttcg-20261225-143338/  # thread=multi comparison (GO; MTTCG inactive)
run-pc-20261225-143516/         # PIIX3 machine check (GO)
alpine-virt-3.25.1-x86_64.iso   # + .sha256
```

`/tmp` is ephemeral; all decision-relevant data is embedded in this report.
Re-run anytime with the commands in §3 (the script re-downloads and
checksum-verifies the ISO if missing).

## 13. References

- Implementation plan: `doc/qemu-x86-on-arm-plan.md`
- QEMU MTTCG design doc: <https://www.qemu.org/docs/master/devel/multi-thread-tcg.html>
- QEMU issue "QEMU doesn't use multi-threaded TCG on aarch64 host with x86-64
  guest": <https://gitlab.com/qemu-project/qemu/-/issues/1684>
- Alpine Linux releases: <https://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64/>
