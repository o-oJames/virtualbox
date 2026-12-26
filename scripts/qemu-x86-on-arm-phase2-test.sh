#!/bin/bash
# $Id$
# Phase 2 acceptance test for the QEMU x86-on-ARM backend (settings/API/CLI +
# OVMF EFI, audio, storage and NAT mapping).  Run from the repo root after
# building (see doc/qemu-x86-on-arm-phase2-design.md).  Requires the Phase 0
# Alpine ISO and a clang-20-built VBoxManage/VBoxSVC/VBoxC/VBoxHeadless.
# Uses an isolated VBOX_USER_HOME; no root required.
set -u
BIN="$PWD/out/darwin.arm64/release/dist/VirtualBox.app/Contents/MacOS"
VM=p2qemu
ISO="${QEMU_SPIKE_ISO:-/tmp/vbox-qemu-x86-spike/alpine-virt-3.25.1-x86_64.iso}"
[ -f "$ISO" ] || { echo "ISO missing: $ISO (run scripts/qemu-x86-on-arm-spike.sh first)"; exit 1; }
LOG=/tmp/vbox-phase2-test.log
exec > >(tee "$LOG") 2>&1
export PATH="$BIN:$PATH"
export VBOX_USER_HOME=/tmp/vbox-p2-test-home
mkdir -p "$VBOX_USER_HOME"

fail() { echo "FAIL: $*"; exit 1; }
step() { echo; echo "=== $* ==="; }
vminfo() { VBoxManage showvminfo "$1" --machinereadable; }
state() { vminfo "$1" | grep '^VMState=' | cut -d'"' -f2; }
wait_state() { # vm want timeout
    local i
    for i in $(seq 1 "$3"); do
        [ "$(state "$1")" = "$2" ] && return 0
        sleep 1
    done
    return 1
}
cleanup_vm() {
    VBoxManage controlvm "$1" poweroff >/dev/null 2>&1
    sleep 2
    VBoxManage unregistervm "$1" --delete >/dev/null 2>&1
    rm -rf "$HOME/VirtualBox VMs/$1"
}
qpid() { pgrep -f "qemu-system-x86_64.*$1" | head -1; }

step "create x86 VM via formal --execution-backend (no ExtraData)"
cleanup_vm "$VM"
VBoxManage createvm --name "$VM" --ostype Linux_64 --platform-architecture x86 \
    --execution-backend qemu --register || fail createvm
vminfo "$VM" | grep -q '^executionBackend="qemu"' || fail "executionBackend not qemu"
VBoxManage modifyvm "$VM" --memory 1024 --cpus 2 --nic1 nat --nictype1 82540EM \
    --uart1 0x3F8 4 --uartmode1 file /tmp/p2-serial-dummy --boot1 dvd --boot2 disk --audio none || fail modifyvm
VBoxManage createmedium disk --filename /tmp/p2-disk.vdi --size 64 --format VDI >/dev/null 2>&1
VBoxManage storagectl "$VM" --name SATA --add sata --controller IntelAhci || fail storagectl
VBoxManage storageattach "$VM" --storagectl SATA --port 0 --device 0 --type hdd --medium /tmp/p2-disk.vdi || fail attach-hdd
VBoxManage storageattach "$VM" --storagectl SATA --port 1 --device 0 --type dvddrive --medium "$ISO" || fail attach-dvd
echo "CREATE + BACKEND SELECTION OK"

step "BIOS boot to guest login over the QEMU serial socket"
VBoxManage startvm "$VM" --type headless || fail startvm
RTDIR="$(dirname "$(vminfo "$VM" | grep '^CfgFile=' | cut -d'"' -f2)")/qemu-runtime"
python3 - "$RTDIR" <<'PY'
import socket, sys, time, os
rt = sys.argv[1]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
deadline = time.time() + 120
while time.time() < deadline:
    try: s.connect(os.path.join(rt, "serial.sock")); break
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
PY
[ $? -eq 0 ] || fail "guest boot/login"
wait_state "$VM" running 10 || fail "state not running"
echo "BIOS BOOT-TO-LOGIN OK (formal backend)"
VBoxManage controlvm "$VM" poweroff || fail poweroff
wait_state "$VM" poweroff 30 || fail "poweroff state"

step "OVMF EFI firmware boot"
VBoxManage modifyvm "$VM" --firmware efi || fail "modifyvm --firmware efi"
VBoxManage startvm "$VM" --type headless || fail "startvm EFI"
wait_state "$VM" running 30 || fail "EFI VM not running (OVMF pflash rejected?)"
[ -f "$RTDIR/ovmf-vars.fd" ] || fail "OVMF variable store not created"
echo "OVMF EFI BOOT OK (QEMU accepted pflash; vars store created)"
VBoxManage controlvm "$VM" poweroff || fail "EFI poweroff"
wait_state "$VM" poweroff 30 || fail "EFI poweroff state"
VBoxManage modifyvm "$VM" --firmware bios || fail "restore bios"

step "audio mapping (CoreAudio + Intel HDA)"
VBoxManage modifyvm "$VM" --audio coreaudio --audiocontroller hda || fail "audio modifyvm"
VBoxManage startvm "$VM" --type headless || fail "startvm audio"
wait_state "$VM" running 30 || fail "audio VM not running"
QP=$(qpid "$VM"); [ -n "$QP" ] || fail "no qemu pid (audio)"
ps -ww -p "$QP" -o command= | grep -q "intel-hda\|ich9-intel-hda" || fail "no HDA device in QEMU argv"
ps -ww -p "$QP" -o command= | grep -q "coreaudio" || fail "no coreaudio audiodev"
echo "AUDIO MAPPING OK"
VBoxManage controlvm "$VM" poweroff || fail "audio poweroff"
wait_state "$VM" poweroff 30 || fail "audio poweroff state"
VBoxManage modifyvm "$VM" --audio none || fail "restore audio none"

step "virtio-scsi storage controller mapping"
VBoxManage storagectl "$VM" --name SATA --remove || fail "remove SATA"
VBoxManage storagectl "$VM" --name VSCSI --add virtio-scsi --controller virtio-scsi || fail "add virtio-scsi"
VBoxManage storageattach "$VM" --storagectl VSCSI --port 0 --device 0 --type hdd --medium /tmp/p2-disk.vdi || fail "attach virtio-scsi hdd"
VBoxManage storageattach "$VM" --storagectl VSCSI --port 1 --device 0 --type dvddrive --medium "$ISO" || fail "attach virtio-scsi dvd"
VBoxManage startvm "$VM" --type headless || fail "startvm virtio-scsi"
wait_state "$VM" running 30 || fail "virtio-scsi VM not running"
QP=$(qpid "$VM"); ps -ww -p "$QP" -o command= | grep -q "virtio-scsi-pci" || fail "no virtio-scsi-pci device"
echo "VIRTIO-SCSI MAPPING OK"
VBoxManage controlvm "$VM" poweroff || fail "virtio-scsi poweroff"
wait_state "$VM" poweroff 30 || fail "virtio-scsi poweroff state"

step "NAT port forwarding (hostfwd) mapping"
VBoxManage modifyvm "$VM" --natpf1 "ssh,tcp,,2222,,22" || fail "natpf1"
VBoxManage startvm "$VM" --type headless || fail "startvm natpf"
wait_state "$VM" running 30 || fail "natpf VM not running"
QP=$(qpid "$VM"); ps -ww -p "$QP" -o command= | grep -q "hostfwd=tcp::2222-:22" || fail "no hostfwd rule in QEMU argv"
echo "NAT HOSTFWD MAPPING OK"
VBoxManage controlvm "$VM" poweroff || fail "natpf poweroff"
wait_state "$VM" poweroff 30 || fail "natpf poweroff state"

step "unsupported setting rejected clearly (bridged NIC)"
VBoxManage modifyvm "$VM" --nic1 bridged --bridgeadapter1 en0 || fail "set bridged"
if VBoxManage startvm "$VM" --type headless 2>/tmp/p2-reject.err; then
    fail "bridged startvm should have been rejected"
fi
grep -qi "NAT\|slirp\|not supported\|only" /tmp/p2-reject.err || { cat /tmp/p2-reject.err; fail "unexpected rejection"; }
echo "UNSUPPORTED REJECTION OK: $(head -1 /tmp/p2-reject.err)"
VBoxManage modifyvm "$VM" --nic1 nat || fail "restore nat"

step "cleanup"
cleanup_vm "$VM"
echo
echo "ALL PHASE 2 ACCEPTANCE CHECKS PASSED"
