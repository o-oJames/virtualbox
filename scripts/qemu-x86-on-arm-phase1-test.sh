#!/bin/bash
# $Id$
# Phase 1 acceptance test for the QEMU x86-on-ARM backend.
# Run from the repo root after building (see doc/qemu-x86-on-arm-phase1-design.md
# section 7).  Requires the Phase 0 Alpine ISO (scripts/qemu-x86-on-arm-spike.sh
# downloads it) and a clang-20-built VBoxManage/VBoxSVC/VBoxC/VBoxHeadless.
# Uses an isolated VBOX_USER_HOME; no root required.
set -u
BIN="$PWD/out/darwin.arm64/release/dist/VirtualBox.app/Contents/MacOS"
VM=p1qemu
ISO="${QEMU_SPIKE_ISO:-/tmp/vbox-qemu-x86-spike/alpine-virt-3.25.1-x86_64.iso}"
[ -f "$ISO" ] || { echo "ISO missing: $ISO (run scripts/qemu-x86-on-arm-spike.sh first)"; exit 1; }
LOG=/tmp/vbox-phase1-test.log
exec > >(tee "$LOG") 2>&1
export PATH="$BIN:$PATH"
# Isolate from any installed VirtualBox (stale compreg.dat / shared IPC).
export VBOX_USER_HOME=/tmp/vbox-p1-home
mkdir -p "$VBOX_USER_HOME"

fail() { echo "FAIL: $*"; exit 1; }
step() { echo; echo "=== $* ==="; }

step "enable QEMU backend (global ExtraData)"
VBoxManage setextradata global VBoxInternal2/QEMU/Enabled 1 || fail setextradata

step "create x86 VM on ARM host"
VBoxManage controlvm "$VM" poweroff >/dev/null 2>&1
sleep 2
VBoxManage unregistervm "$VM" --delete >/dev/null 2>&1
rm -rf "$HOME/VirtualBox VMs/$VM"
VBoxManage createvm --name "$VM" --ostype Linux_64 --platform-architecture x86 --register || fail createvm
VBoxManage modifyvm "$VM" --memory 1024 --cpus 2 --nic1 nat --nictype1 82540EM \
    --uart1 0x3F8 4 --uartmode1 file /tmp/p1-serial-dummy --boot1 dvd --boot2 disk --audio none || fail modifyvm
VBoxManage createmedium disk --filename /tmp/p1-disk.vdi --size 64 --format VDI || fail createmedium
VBoxManage storagectl "$VM" --name SATA --add sata --controller IntelAhci || fail storagectl
VBoxManage storageattach "$VM" --storagectl SATA --port 0 --device 0 --type hdd --medium /tmp/p1-disk.vdi || fail attach-hdd
VBoxManage storageattach "$VM" --storagectl SATA --port 1 --device 0 --type dvddrive --medium "$ISO" || fail attach-dvd

step "startvm --type headless (QEMU backend)"
VBoxManage startvm "$VM" --type headless || fail startvm
sleep 3
pgrep -fl qemu-system-x86_64 | grep -v grep || fail "no QEMU process"

step "wait for guest login over the QEMU serial socket"
RTDIR="$(dirname "$(VBoxManage showvminfo "$VM" --machinereadable | grep '^CfgFile=' | cut -d'"' -f2)")/qemu-runtime"
echo "runtime dir: $RTDIR"
python3 - "$RTDIR" <<'PY'
import socket, sys, time, os
rt = sys.argv[1]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
deadline = time.time() + 120
while time.time() < deadline:
    try:
        s.connect(os.path.join(rt, "serial.sock")); break
    except OSError: time.sleep(1)
else: sys.exit("serial socket never appeared")
s.settimeout(120)
buf = b""
deadline = time.time() + 120
while time.time() < deadline:
    try: data = s.recv(65536)
    except socket.timeout: break
    if not data: break
    buf += data
    if b"login:" in buf: break
else: sys.exit("no login prompt")
print("BOOT OK: login prompt reached")
s.sendall(b"root\n")
time.sleep(3)
s.sendall(b"uname -a\necho __P1_DONE__$?\n")
time.sleep(3)
try:
    while True:
        d = s.recv(65536)
        if not d: break
        buf += d
        if b"__P1_DONE__0" in buf: break
except socket.timeout: pass
print(buf.decode("utf-8", "replace")[-600:])
if b"__P1_DONE__0" not in buf: sys.exit("guest command did not complete")
print("GUEST LOGIN + COMMAND OK")
PY
[ $? -eq 0 ] || fail "guest boot/login"

step "machine state running (QMP is owned by the backend monitor)"
VBoxManage showvminfo "$VM" --machinereadable | grep '^VMState=' | grep -q '"running"' || fail "state not running"
echo "VMSTATE RUNNING OK (QMP negotiation/query-status/cont succeeded inside the backend)"

step "pause / resume / reset via VBoxManage"
VBoxManage controlvm "$VM" pause || fail pause
sleep 1
VBoxManage showvminfo "$VM" --machinereadable | grep '^VMState=' | grep -q '"paused"' || fail "state not paused"
VBoxManage controlvm "$VM" resume || fail resume
sleep 1
VBoxManage showvminfo "$VM" --machinereadable | grep '^VMState=' | grep -q '"running"' || fail "state not running"
VBoxManage controlvm "$VM" reset || fail reset
sleep 2
VBoxManage showvminfo "$VM" --machinereadable | grep '^VMState=' | grep -q '"running"' || fail "state not running after reset"
echo "PAUSE/RESUME/RESET OK"

step "crash detection: kill -9 QEMU -> VM must become Aborted"
QPID=$(pgrep -f "qemu-system-x86_64.*$VM" | head -1)
[ -n "$QPID" ] || fail "qemu pid not found"
kill -9 "$QPID"
for i in $(seq 1 30); do
    ST=$(VBoxManage showvminfo "$VM" --machinereadable | grep '^VMState=' | cut -d'"' -f2)
    [ "$ST" = "aborted" ] && break
    sleep 1
done
[ "$ST" = "aborted" ] || fail "VM state after crash: $ST (expected aborted)"
echo "CRASH -> ABORTED OK"

step "restart and clean poweroff"
VBoxManage startvm "$VM" --type headless || fail restart
sleep 5
VBoxManage controlvm "$VM" poweroff || fail poweroff
for i in $(seq 1 30); do
    ST=$(VBoxManage showvminfo "$VM" --machinereadable | grep '^VMState=' | cut -d'"' -f2)
    [ "$ST" = "poweroff" ] && break
    sleep 1
done
[ "$ST" = "poweroff" ] || fail "state after poweroff: $ST"
pgrep -f "qemu-system-x86_64.*$VM" && fail "orphaned QEMU process"
echo "POWEROFF OK, no orphan"

step "regression: ARM VM creation unaffected"
VBoxManage unregistervm p1arm --delete >/dev/null 2>&1
VBoxManage createvm --name p1arm --ostype Linux_arm64 --platform-architecture arm --register || fail "ARM createvm"
VBoxManage unregistervm p1arm --delete || fail arm-cleanup
echo "ARM CREATEVM OK"

step "regression: x86 VM rejected when QEMU backend disabled"
VBoxManage setextradata global VBoxInternal2/QEMU/Enabled
if VBoxManage startvm "$VM" --type headless 2>/tmp/p1-reject.err; then
    fail "startvm should have been rejected with QEMU disabled"
fi
grep -qi "platform architecture\|not supported" /tmp/p1-reject.err || { cat /tmp/p1-reject.err; fail "unexpected rejection message"; }
echo "GATING OK: $(head -2 /tmp/p1-reject.err)"
VBoxManage setextradata global VBoxInternal2/QEMU/Enabled 1

step "cleanup"
VBoxManage unregistervm "$VM" --delete || fail cleanup
echo
echo "ALL PHASE 1 ACCEPTANCE CHECKS PASSED"
