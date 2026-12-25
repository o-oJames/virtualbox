#!/bin/bash
# $Id$
## @file
# Phase 0 feasibility spike for the QEMU x86-on-ARM plan.
#
# Boots an x86_64 Alpine Linux guest under QEMU TCG on an Apple-silicon
# (darwin.arm64) host and exercises, without root:
#   - QMP control over a private Unix socket (capabilities, status,
#     pause/resume, block queries, ACPI powerdown, quit)
#   - VNC display + input over a private Unix socket (RFB handshake,
#     framebuffer capture, key events), cross-checked with QMP screendump
#   - raw / VDI / qcow2 disk attach with guest-side I/O + integrity checks
#   - slirp user-mode NAT (guest outbound HTTP/DNS) and host port forwarding
#   - single-threaded TCG behavior (thread=multi probe + per-thread CPU sampling)
#   - a performance baseline (boot time, CPU, memory, disk, network)
#
# Results (results.json, summary.md, logs, screenshots) are written to the
# work directory. See doc/qemu-x86-on-arm-plan.md (Phase 0) and
# doc/qemu-x86-on-arm-feasibility.md for the recorded outcome.
#
# Usage:
#   scripts/qemu-x86-on-arm-spike.sh [options]
#     --qemu PATH         qemu-system-x86_64 binary (default: PATH lookup,
#                         then /opt/homebrew/bin/qemu-system-x86_64)
#     --workdir DIR       artifact directory (default /tmp/vbox-qemu-x86-spike;
#                         keep it short: Unix socket paths are limited)
#     --iso PATH          Alpine virt x86_64 ISO (default: downloaded into
#                         workdir from dl-cdn.alpinelinux.org, sha256-verified)
#     --machine TYPE      q35 (default) or pc
#     --smp N             vCPU count (default 2)
#     --memory MB         guest RAM (default 1024)
#     --boot-timeout SEC  boot-to-login timeout (default 300)
#     --hostfwd PORT      host port forwarded to guest tcp/8080 (default 18080)
#     --no-download       fail instead of downloading a missing ISO
#     --mttcg             request -accel tcg,thread=multi (probe; the plan
#                         expects single-threaded fallback for x86-on-ARM)
#

#
# Copyright (C) 2026 Oracle and/or its affiliates.
#
# This file is part of VirtualBox base platform packages, as
# available from https://www.virtualbox.org.
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation, in version 3 of the
# License.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, see <https://www.gnu.org/licenses>.
#
# SPDX-License-Identifier: GPL-3.0-only
#

set -euo pipefail

# Private files/sockets by default (plan section 10.2: no world-accessible
# sockets; the runtime directory is 0700 and sockets are chmod'ed to 0600).
umask 077

QEMU_BIN=""
WORKDIR="/tmp/vbox-qemu-x86-spike"
ISO=""
MACHINE="q35"
SMP=2
MEM_MB=1024
BOOT_TIMEOUT=300
FWD_PORT=18080
ALLOW_DOWNLOAD=1
MTTCG=0

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
die() { printf '[%s] ERROR: %s\n' "$(date +%H:%M:%S)" "$*" >&2; exit 1; }

usage() { sed -n '3,37p' "$0"; exit 0; }

while [ $# -gt 0 ]; do
    case "$1" in
        --qemu)         QEMU_BIN="$2"; shift 2 ;;
        --workdir)      WORKDIR="$2"; shift 2 ;;
        --iso)          ISO="$2"; shift 2 ;;
        --machine)      MACHINE="$2"; shift 2 ;;
        --smp)          SMP="$2"; shift 2 ;;
        --memory)       MEM_MB="$2"; shift 2 ;;
        --boot-timeout) BOOT_TIMEOUT="$2"; shift 2 ;;
        --hostfwd)      FWD_PORT="$2"; shift 2 ;;
        --no-download)  ALLOW_DOWNLOAD=0; shift ;;
        --mttcg)        MTTCG=1; shift ;;
        -h|--help)      usage ;;
        *)              die "unknown option: $1 (see --help)" ;;
    esac
done

case "$MACHINE" in
    q35|pc) ;;
    *) die "unsupported machine type: $MACHINE (use q35 or pc)" ;;
esac

#
# Preflight: this spike is specifically about x86-on-ARM TCG, unprivileged.
#
[ "$(uname -s)" = "Darwin" ] || die "this spike targets macOS (darwin) hosts"
[ "$(uname -m)" = "arm64" ]  || die "this spike targets Apple-silicon (arm64) hosts"
[ "$(id -u)" -ne 0 ]         || die "run as a regular user; the baseline must not require root"

if [ -z "$QEMU_BIN" ]; then
    if command -v qemu-system-x86_64 >/dev/null 2>&1; then
        QEMU_BIN="$(command -v qemu-system-x86_64)"
    elif [ -x /opt/homebrew/bin/qemu-system-x86_64 ]; then
        QEMU_BIN=/opt/homebrew/bin/qemu-system-x86_64
    else
        die "qemu-system-x86_64 not found; install QEMU (e.g. brew install qemu) or pass --qemu"
    fi
fi
[ -x "$QEMU_BIN" ] || die "not executable: $QEMU_BIN"
QEMU_IMG="$(dirname "$QEMU_BIN")/qemu-img"
[ -x "$QEMU_IMG" ] || QEMU_IMG="$(command -v qemu-img || true)"
[ -n "$QEMU_IMG" ] && [ -x "$QEMU_IMG" ] || die "qemu-img not found next to $QEMU_BIN"
command -v python3 >/dev/null 2>&1 || die "python3 is required"
command -v curl    >/dev/null 2>&1 || die "curl is required"

# Fail fast if the hostfwd port is already taken (e.g. by a previous run).
python3 - "$FWD_PORT" <<'PORTCHK'
import socket, sys
oSock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
try:
    oSock.bind(('127.0.0.1', int(sys.argv[1])))
except OSError as oXcpt:
    sys.exit('hostfwd port %s is not available: %s (use --hostfwd)' % (sys.argv[1], oXcpt))
finally:
    oSock.close()
PORTCHK

mkdir -p "$WORKDIR"
chmod 700 "$WORKDIR"
ACCEL="tcg"
TAG=""
if [ "$MTTCG" -eq 1 ]; then
    ACCEL="tcg,thread=multi"
    TAG="-mttcg"
fi
RUN="$WORKDIR/run-$MACHINE$TAG-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$RUN"
chmod 700 "$RUN"
log "run directory: $RUN"

{
    echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "uid: $(id -u) ($(id -un))"
    uname -a
    sw_vers
    for n in hw.model machdep.cpu.brand_string hw.ncpu hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu hw.memsize; do
        printf '%s: %s\n' "$n" "$(sysctl -n "$n" 2>/dev/null || echo n/a)"
    done
    "$QEMU_BIN" --version | head -1
    "$QEMU_IMG" --version | head -1
    python3 --version
} > "$RUN/host-info.txt" 2>&1
QEMU_VERSION="$("$QEMU_BIN" --version | head -1)"
log "$QEMU_VERSION"

#
# Guest image: Alpine virt x86_64 (small, serial console enabled by default).
#
if [ -z "$ISO" ]; then
    ISO="$WORKDIR/alpine-virt-x86_64.iso"
    if [ ! -f "$ISO" ]; then
        [ "$ALLOW_DOWNLOAD" -eq 1 ] || die "ISO missing: $ISO (download disabled)"
        log "resolving latest-stable Alpine virt ISO"
        BASE_URL="https://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64"
        curl -fsSL "$BASE_URL/" -o "$RUN/iso-listing.html"
        ISO_NAME="$(grep -oE 'alpine-virt-[0-9]+\.[0-9]+\.[0-9]+-x86_64\.iso' "$RUN/iso-listing.html" | sort -Vu | tail -1)"
        [ -n "$ISO_NAME" ] || die "could not resolve Alpine virt ISO name"
        log "downloading $ISO_NAME"
        curl -fsSL -o "$ISO" "$BASE_URL/$ISO_NAME"
        curl -fsSL -o "$ISO.sha256" "$BASE_URL/$ISO_NAME.sha256"
        (cd "$WORKDIR" && shasum -a 256 -c "$(basename "$ISO").sha256") || die "ISO checksum mismatch"
    fi
fi
[ -f "$ISO" ] || die "ISO not found: $ISO"
ISO_SHA256="$(shasum -a 256 "$ISO" | awk '{print $1}')"
log "ISO: $ISO (sha256 $ISO_SHA256)"

#
# Scratch disks in the three formats the plan wants validated (task 7).
# These are throwaway images; the guest writes to them directly.
#
"$QEMU_IMG" create -f raw  "$RUN/disk-raw.img"        64M > "$RUN/qemu-img-create.log" 2>&1
"$QEMU_IMG" create -f vdi -o static=off "$RUN/disk-vdi.vdi" 64M >> "$RUN/qemu-img-create.log" 2>&1
"$QEMU_IMG" create -f qcow2 "$RUN/disk-qcow2.qcow2"   64M >> "$RUN/qemu-img-create.log" 2>&1
{
    "$QEMU_IMG" info --output=json "$RUN/disk-raw.img"
    "$QEMU_IMG" info --output=json "$RUN/disk-vdi.vdi"
    "$QEMU_IMG" info --output=json "$RUN/disk-qcow2.qcow2"
} > "$RUN/disk-info.json" 2>&1

#
# MTTCG probe (task 6): ask for thread=multi explicitly and record what QEMU
# does for an x86 guest on an ARM host. -S keeps CPUs paused; we only care
# about accelerator setup output.
#
"$QEMU_BIN" -machine "$MACHINE" -accel tcg,thread=multi -smp "$SMP" \
    -display none -S -pidfile "$RUN/mttcg.pid" > "$RUN/mttcg-probe.log" 2>&1 &
MTTCG_PID=$!
sleep 2
if kill -0 "$MTTCG_PID" 2>/dev/null; then
    echo "alive" > "$RUN/mttcg-probe-status.txt"
    kill "$MTTCG_PID" 2>/dev/null || true
    wait "$MTTCG_PID" 2>/dev/null || true
else
    wait "$MTTCG_PID" 2>/dev/null && MTTCG_RC=0 || MTTCG_RC=$?
    echo "exited rc=$MTTCG_RC" > "$RUN/mttcg-probe-status.txt"
fi
log "MTTCG probe: $(cat "$RUN/mttcg-probe-status.txt"); $(head -2 "$RUN/mttcg-probe.log" | tr '\n' ' ')"

#
# Main QEMU launch (tasks 2-4, 7-8). argv array, no shell strings; TCG only,
# no HVF, no vmnet; all control/display sockets are private Unix sockets.
#
UUID="$(uuidgen | tr 'A-Z' 'a-z')"
LAUNCH_EPOCH="$(date +%s)"
log "launching QEMU (machine=$MACHINE accel=$ACCEL smp=$SMP mem=${MEM_MB}M uuid=$UUID)"
"$QEMU_BIN" \
    -name "vbox-qemu-x86-spike" \
    -uuid "$UUID" \
    -machine "$MACHINE" \
    -accel "$ACCEL" \
    -cpu max \
    -smp "$SMP" \
    -m "$MEM_MB" \
    -rtc base=utc \
    -drive "if=none,id=cd0,file=$ISO,format=raw,readonly=on" \
    -device ahci,id=ahci0 \
    -device ide-cd,drive=cd0,bus=ahci0.0,bootindex=0 \
    -drive "if=none,id=hd0,file=$RUN/disk-raw.img,format=raw" \
    -device ide-hd,drive=hd0,bus=ahci0.1,serial=spk-raw \
    -drive "if=none,id=hd1,file=$RUN/disk-vdi.vdi,format=vdi" \
    -device ide-hd,drive=hd1,bus=ahci0.2,serial=spk-vdi \
    -drive "if=none,id=hd2,file=$RUN/disk-qcow2.qcow2,format=qcow2" \
    -device ide-hd,drive=hd2,bus=ahci0.3,serial=spk-qcow2 \
    -netdev "user,id=net0,hostfwd=tcp:127.0.0.1:$FWD_PORT-:8080" \
    -device e1000,netdev=net0,mac=08:00:27:5a:5a:5a \
    -vga std \
    -display none \
    -vnc "unix:$RUN/vnc.sock" \
    -qmp "unix:$RUN/qmp.sock,server=on,wait=off" \
    -serial "unix:$RUN/serial.sock,server=on,wait=off" \
    -pidfile "$RUN/qemu.pid" \
    -D "$RUN/qemu.log" \
    >> "$RUN/qemu-stderr.log" 2>&1 &
QEMU_PID=$!

# Never leave an orphaned QEMU behind (plan section 10.1).
cleanup() {
    if kill -0 "$QEMU_PID" 2>/dev/null; then
        log "cleanup: terminating QEMU pid $QEMU_PID"
        kill "$QEMU_PID" 2>/dev/null || true
        sleep 2
        kill -9 "$QEMU_PID" 2>/dev/null || true
    fi
    wait "$QEMU_PID" 2>/dev/null || true
}
trap cleanup EXIT

# Wait for the control sockets, then tighten permissions to 0600.
for _ in $(seq 1 60); do
    [ -S "$RUN/qmp.sock" ] && [ -S "$RUN/serial.sock" ] && [ -S "$RUN/vnc.sock" ] && break
    kill -0 "$QEMU_PID" 2>/dev/null || { cat "$RUN/qemu-stderr.log" >&2; die "QEMU exited during startup"; }
    sleep 0.5
done
[ -S "$RUN/qmp.sock" ] || die "QMP socket did not appear"
chmod 600 "$RUN/qmp.sock" "$RUN/serial.sock" "$RUN/vnc.sock"
stat -f '%N %Lp' "$RUN/qmp.sock" "$RUN/serial.sock" "$RUN/vnc.sock" > "$RUN/socket-perms.txt"
log "sockets ready: $(tr '\n' ' ' < "$RUN/socket-perms.txt")"

#
# Protocol orchestration, benchmarks and go/no-go evaluation.
#
export SPK_RUN="$RUN" SPK_WORKDIR="$WORKDIR" SPK_QEMU_PID="$QEMU_PID" \
       SPK_LAUNCH_EPOCH="$LAUNCH_EPOCH" SPK_BOOT_TIMEOUT="$BOOT_TIMEOUT" \
       SPK_FWD="$FWD_PORT" SPK_MACHINE="$MACHINE" SPK_SMP="$SMP" SPK_MEM="$MEM_MB" \
       SPK_ISO="$ISO" SPK_ISO_SHA256="$ISO_SHA256" SPK_UUID="$UUID" \
       SPK_QEMU_VERSION="$QEMU_VERSION" SPK_MTTCG="$MTTCG" SPK_ACCEL="$ACCEL"
set +e
python3 - <<'PYEOF'
import json
import os
import re
import socket
import struct
import subprocess
import sys
import time
import urllib.request

RUN          = os.environ['SPK_RUN']
WORKDIR      = os.environ['SPK_WORKDIR']
QEMU_PID     = int(os.environ['SPK_QEMU_PID'])
LAUNCH_EPOCH = float(os.environ['SPK_LAUNCH_EPOCH'])
BOOT_TIMEOUT = float(os.environ['SPK_BOOT_TIMEOUT'])
FWD          = int(os.environ['SPK_FWD'])
MACHINE      = os.environ['SPK_MACHINE']
SMP          = int(os.environ['SPK_SMP'])
MEM          = int(os.environ['SPK_MEM'])
MTTCG        = os.environ.get('SPK_MTTCG', '0') == '1'
ACCEL        = os.environ.get('SPK_ACCEL', 'tcg')

RESULTS = {'checks': {}, 'measurements': {}, 'info': {}, 'events': []}

def record(sName, fOk, sDetail=''):
    RESULTS['checks'][sName] = {'ok': bool(fOk), 'detail': str(sDetail)}
    print('  [%s] %s: %s' % ('PASS' if fOk else 'FAIL', sName, sDetail), flush=True)

def measure(sName, value, sUnit='', sDetail=''):
    RESULTS['measurements'][sName] = {'value': value, 'unit': sUnit, 'detail': str(sDetail)}
    print('  [MEAS] %s: %s %s %s' % (sName, value, sUnit, sDetail), flush=True)

def first_int(sOut):
    for sLine in sOut.splitlines():
        sLine = sLine.strip()
        if sLine.isdigit():
            return int(sLine)
    return 0

def first_sha256(sOut):
    oMatch = re.search(r'\b([0-9a-f]{64})\b', sOut)
    return oMatch.group(1) if oMatch else ''

def recvn(s, cBytes):
    abData = b''
    while len(abData) < cBytes:
        abChunk = s.recv(cBytes - len(abData))
        if not abChunk:
            raise ConnectionError('socket closed mid-read')
        abData += abChunk
    return abData

def connect_unix(sPath, cTimeout=60):
    oSock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    oSock.settimeout(cTimeout)
    oSock.connect(sPath)
    return oSock

def qemu_exited():
    try:
        os.kill(QEMU_PID, 0)
    except ProcessLookupError:
        return True
    # The process is a child of the shell, so it may be a zombie awaiting reap.
    oProc = subprocess.run(['ps', '-o', 'state=', '-p', str(QEMU_PID)], capture_output=True, text=True)
    return oProc.stdout.strip().startswith('Z') or oProc.returncode != 0

class Qmp:
    """Minimal QMP client: one command in flight, events collected."""
    def __init__(self, sPath):
        self.oSock = connect_unix(sPath)
        self.oFile = self.oSock.makefile('rb')
        self.aoEvents = []
        self.iNextId = 0
        oGreeting = json.loads(self.oFile.readline())
        self.oVersion = oGreeting.get('QMP', {}).get('version', {})

    def _read_msg(self):
        abLine = self.oFile.readline()
        if not abLine:
            raise ConnectionError('QMP socket closed')
        return json.loads(abLine)

    def cmd(self, sExecute, cTimeout=60, **oArgs):
        self.iNextId += 1
        oReq = {'execute': sExecute, 'id': self.iNextId}
        if oArgs:
            oReq['arguments'] = oArgs
        self.oSock.sendall(json.dumps(oReq).encode('utf-8') + b'\n')
        tsDeadline = time.time() + cTimeout
        while True:
            cLeft = tsDeadline - time.time()
            if cLeft <= 0:
                raise TimeoutError(sExecute)
            self.oSock.settimeout(cLeft)
            oMsg = self._read_msg()
            if 'event' in oMsg:
                self.aoEvents.append(oMsg)
                RESULTS['events'].append(oMsg)
                continue
            if oMsg.get('id') == self.iNextId:
                if 'error' in oMsg:
                    raise RuntimeError('%s: %s' % (sExecute, oMsg['error']))
                return oMsg.get('return', {})

    def wait_event(self, sName, cTimeout):
        tsDeadline = time.time() + cTimeout
        while True:
            for i, oEvt in enumerate(self.aoEvents):
                if oEvt.get('event') == sName:
                    return self.aoEvents.pop(i)
            cLeft = tsDeadline - time.time()
            if cLeft <= 0:
                raise TimeoutError('event ' + sName)
            self.oSock.settimeout(cLeft)
            oMsg = self._read_msg()
            if 'event' in oMsg:
                self.aoEvents.append(oMsg)
                RESULTS['events'].append(oMsg)

class Serial:
    """Guest serial console automation with marker-delimited commands."""
    def __init__(self, sPath):
        self.oSock = connect_unix(sPath)
        self.abBuf = b''
        self.oLog = open(os.path.join(RUN, 'serial-console.log'), 'ab', buffering=0)
        self.iSeq = 0

    def _pump(self, cTimeout):
        self.oSock.settimeout(max(0.05, cTimeout))
        try:
            abData = self.oSock.recv(65536)
        except socket.timeout:
            return
        if not abData:
            raise ConnectionError('serial socket closed')
        self.oLog.write(abData)
        self.abBuf += abData
        if len(self.abBuf) > (1 << 20):
            self.abBuf = self.abBuf[-(1 << 20):]

    def wait(self, sPattern, cTimeout):
        oRx = re.compile(sPattern.encode() if isinstance(sPattern, str) else sPattern)
        tsDeadline = time.time() + cTimeout
        while True:
            oMatch = oRx.search(self.abBuf)
            if oMatch:
                return oMatch
            cLeft = tsDeadline - time.time()
            if cLeft <= 0:
                raise TimeoutError('serial pattern %r' % sPattern)
            self._pump(min(1.0, cLeft))

    def send(self, sText):
        self.oSock.sendall(sText.encode('utf-8'))

    def run(self, sCmd, cTimeout=180):
        self.iSeq += 1
        sMarker = '__SPK%d__' % self.iSeq
        self.abBuf = b''
        tsStart = time.time()
        self.send('%s\necho %s_$?\n' % (sCmd, sMarker))
        oMatch = self.wait(re.escape(sMarker).encode() + rb'_(\d+)', cTimeout)
        cSecs = time.time() - tsStart
        sOut = self.abBuf[:oMatch.start()].decode('utf-8', 'replace')
        sOut = re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', sOut)
        return int(oMatch.group(1)), sOut, cSecs

def main():
    RESULTS['info'] = {
        'qemu_version': os.environ['SPK_QEMU_VERSION'],
        'machine': MACHINE, 'accel': ACCEL, 'smp': SMP, 'memory_mb': MEM,
        'uuid': os.environ['SPK_UUID'],
        'iso': os.path.basename(os.environ['SPK_ISO']),
        'iso_sha256': os.environ['SPK_ISO_SHA256'],
        'uid': os.getuid(),
        'host_cpu_count': os.cpu_count(),
    }
    try:
        with open(os.path.join(RUN, 'host-info.txt')) as oFile:
            RESULTS['info']['host'] = oFile.read().strip()
    except OSError:
        pass

    # --- QMP handshake and basic control (task 3) ---
    oQmp = Qmp(os.path.join(RUN, 'qmp.sock'))
    record('qmp_connect', True, 'greeting version %s' % oQmp.oVersion.get('qemu', oQmp.oVersion))
    oQmp.cmd('qmp_capabilities')
    oStatus = oQmp.cmd('query-status')
    record('qmp_query_status', oStatus.get('running') is True, oStatus)
    oCpus = oQmp.cmd('query-cpus-fast')
    record('qmp_query_cpus', len(oCpus) == SMP, '%d vCPUs, thread-ids %s'
           % (len(oCpus), [oCpu.get('thread-id') for oCpu in oCpus]))
    oBlock = oQmp.cmd('query-block')
    asFormats = sorted(oBlk['inserted']['image']['format'] for oBlk in oBlock
                       if 'inserted' in oBlk and 'image' in oBlk.get('inserted', {}))
    record('qmp_query_block', all(sFmt in asFormats for sFmt in ('raw', 'vdi', 'qcow2')),
           'inserted formats: %s' % asFormats)
    RESULTS['info']['query_block'] = oBlock
    oQmp.cmd('query-blockstats')

    # --- Boot to login over the serial console (task 2, task 5 boot time) ---
    oSer = Serial(os.path.join(RUN, 'serial.sock'))
    print('  waiting up to %ds for the guest login prompt...' % BOOT_TIMEOUT, flush=True)
    oSer.wait(rb'login:\s*$', BOOT_TIMEOUT)
    cBootSecs = time.time() - LAUNCH_EPOCH
    measure('boot_to_login', round(cBootSecs, 1), 's', 'QEMU launch -> serial login prompt')
    record('boot_to_login', True, '%.1f s' % cBootSecs)
    oSer.send('root\n')
    oSer.wait(rb'~#\s*$', 60)
    record('guest_login', True, 'root login on serial console (Alpine live ISO, no password)')

    iRc, sOut, _ = oSer.run('uname -a')
    RESULTS['info']['guest_uname'] = sOut.strip()
    iRc, sOut, _ = oSer.run("grep -m1 'model name' /proc/cpuinfo; nproc; free -m | head -2")
    RESULTS['info']['guest_cpu'] = sOut.strip()
    print('  guest: %s' % RESULTS['info']['guest_uname'], flush=True)
    iRc, sOut, _ = oSer.run('dmesg | grep -iE "ahci|e1000|sd[a-z] " | head -20')
    RESULTS['info']['guest_dmesg_storage_net'] = sOut.strip()

    # --- CPU / memory benchmarks (task 5) ---
    iRc, sOut, cSecs = oSer.run('dd if=/dev/zero bs=1M count=128 2>/dev/null | sha256sum')
    record('bench_sha256_ran', iRc == 0, sOut.strip()[-80:])
    measure('cpu_sha256', round(128.0 / cSecs, 1), 'MB/s', 'busybox sha256sum of 128 MiB of zeros (%.2f s)' % cSecs)
    iRc, sOut, cSecs = oSer.run("awk 'BEGIN{s=0;for(i=0;i<2000000;i++)s+=i%7;print s}'")
    record('bench_int_ran', iRc == 0 and '5999995' in sOut, sOut.strip()[-40:])
    measure('cpu_int_loop', round(2.0 / cSecs, 2), 'Mops/s', 'awk integer loop, 2M iterations (%.2f s)' % cSecs)
    iRc, sOut, cSecs = oSer.run("awk 'BEGIN{s=0;for(i=0;i<1000000;i++)s+=i*0.5;printf \"%.1f\\n\",s}'")
    record('bench_fp_ran', iRc == 0, sOut.strip()[-40:])
    measure('cpu_fp_loop', round(1.0 / cSecs, 2), 'Mops/s', 'awk floating-point loop, 1M iterations (%.2f s)' % cSecs)
    iRc, sOut, cSecs = oSer.run('dd if=/dev/zero of=/dev/null bs=1M count=2048')
    record('bench_mem_ran', iRc == 0, '')
    measure('mem_copy', round(2048.0 / cSecs, 0), 'MB/s', 'dd /dev/zero -> /dev/null, 2 GiB (%.2f s)' % cSecs)

    # --- Disk format attach + I/O + integrity (task 7) ---
    iRc, sOut, _ = oSer.run('ls /dev/sd? 2>/dev/null')
    asDevs = sorted(sOut.split())
    asDevs = [sDev.rsplit('/', 1)[-1] for sDev in asDevs if re.search(r'/sd[a-z]$', sDev)]
    record('guest_sees_3_disks', len(asDevs) == 3, asDevs)
    # Map devices to formats via the ATA serial strings we set on the drives.
    adMap = []
    for sDev in asDevs:
        iRc, sOut, _ = oSer.run('hdparm -i /dev/%s 2>/dev/null' % sDev)
        oMatch = re.search(r'SerialNo=([^ ,\r\n]+)', sOut)
        adMap.append((sDev, oMatch.group(1) if oMatch else ''))
    dFormatBySerial = {'spk-raw': 'raw', 'spk-vdi': 'vdi', 'spk-qcow2': 'qcow2'}
    if all(sSerial in dFormatBySerial for _, sSerial in adMap):
        sMapMethod = 'ATA serial strings'
    else:
        adMap = list(zip(asDevs, ['spk-raw', 'spk-vdi', 'spk-qcow2']))
        sMapMethod = 'AHCI port order fallback'
    RESULTS['info']['disk_map'] = {'method': sMapMethod, 'map': adMap}
    iRc, sOut, cSecs = oSer.run('dd if=/dev/urandom of=/tmp/pat bs=1M count=8')
    record('pattern_created', iRc == 0, '8 MiB urandom pattern (%.2f s)' % cSecs)
    iRc, sPatHash, _ = oSer.run('sha256sum /tmp/pat')
    sPatHash = first_sha256(sPatHash)
    for sDev, sSerial in adMap:
        sFmt = dFormatBySerial.get(sSerial, 'unknown')
        iRc, _, cWr8 = oSer.run('dd if=/tmp/pat of=/dev/%s bs=1M conv=fsync' % sDev)
        if iRc != 0:  # busybox dd without conv=fsync support: plain write + sync
            iRc, _, cWr8 = oSer.run('dd if=/tmp/pat of=/dev/%s bs=1M && sync' % sDev)
        iRc2, _, cRd8 = oSer.run('dd if=/dev/%s of=/tmp/rb bs=1M count=8' % sDev)
        iRc3, sRbHash, _ = oSer.run('sha256sum /tmp/rb')
        sRbHash = first_sha256(sRbHash)
        fIntegrity = (iRc == 0 and iRc2 == 0 and iRc3 == 0 and sPatHash != '' and sRbHash == sPatHash)
        record('disk_%s_integrity' % sFmt, fIntegrity, '/dev/%s write+read 8 MiB, sha256 %s' % (sDev, 'match' if fIntegrity else 'MISMATCH'))
        iRc, _, cWr = oSer.run('dd if=/dev/zero of=/dev/%s bs=1M count=64 conv=fsync' % sDev)
        if iRc != 0:
            iRc, _, cWr = oSer.run('dd if=/dev/zero of=/dev/%s bs=1M count=64 && sync' % sDev)
        iRc2, _, cRd = oSer.run('dd if=/dev/%s of=/dev/null bs=1M count=64' % sDev)
        record('disk_%s_io' % sFmt, iRc == 0 and iRc2 == 0, '')
        measure('disk_%s_write' % sFmt, round(64.0 / cWr, 1), 'MB/s', '64 MiB sequential write (%.2f s)' % cWr)
        measure('disk_%s_read' % sFmt, round(64.0 / cRd, 1), 'MB/s', '64 MiB sequential read (%.2f s)' % cRd)

    # --- slirp NAT outbound + host port forwarding (task 8) ---
    # The Alpine live ISO does not configure networking on its own.
    iRc, sOut, _ = oSer.run('ip link set eth0 up; udhcpc -i eth0 -n -q -t 5 2>&1; ip -4 addr show eth0; ip route; cat /etc/resolv.conf', 60)
    RESULTS['info']['guest_network'] = sOut.strip()
    record('guest_dhcp_slirp', iRc == 0 and '10.0.2.15' in sOut, 'udhcpc on eth0 via slirp (10.0.2.15)')
    iRc, _, cSecs = oSer.run('wget -q -O /tmp/mirrors.txt http://dl-cdn.alpinelinux.org/alpine/MIRRORS.txt', 90)
    iRc2, sSize, _ = oSer.run('wc -c < /tmp/mirrors.txt')
    fNat = iRc == 0 and iRc2 == 0 and first_int(sSize) > 0
    record('nat_outbound_dns_http', fNat, 'guest wget via slirp (DNS + HTTP), %.2f s' % cSecs)
    iRc, _, cSecs = oSer.run('wget -q -O /tmp/apkindex.tar.gz http://dl-cdn.alpinelinux.org/alpine/latest-stable/main/x86_64/APKINDEX.tar.gz', 180)
    iRc2, sSize, _ = oSer.run('wc -c < /tmp/apkindex.tar.gz')
    cBytes = first_int(sSize) if iRc2 == 0 else 0
    if iRc == 0 and cBytes > 0:
        measure('nat_throughput', round(cBytes / 1048576.0 / cSecs, 2), 'MB/s',
                'APKINDEX.tar.gz (%.1f MiB) over slirp in %.2f s' % (cBytes / 1048576.0, cSecs))
    # The Alpine live busybox lacks the httpd applet; use nc as a one-shot
    # HTTP listener on guest port 8080 instead.
    oSer.run('mkdir -p /www; echo vbox-qemu-spike-hostfwd-ok > /www/index.html')
    iRc, sOut, _ = oSer.run("(printf 'HTTP/1.0 200 OK\\r\\nConnection: close\\r\\n\\r\\nvbox-qemu-spike-hostfwd-ok\\n' | nc -l -p 8080 &)")
    RESULTS['info']['hostfwd_listener'] = {'rc': iRc, 'out': sOut.strip()[-120:]}
    time.sleep(1)
    try:
        abBody = urllib.request.urlopen('http://127.0.0.1:%d/' % FWD, timeout=15).read()
        fFwd = b'vbox-qemu-spike-hostfwd-ok' in abBody
        record('hostfwd_inbound', fFwd, 'host curl 127.0.0.1:%d -> guest httpd:8080, body %r' % (FWD, abBody.strip()[:60]))
    except Exception as oXcpt:
        record('hostfwd_inbound', False, str(oXcpt))
    record('no_root_required', os.getuid() != 0, 'spike runs as uid %d; slirp NAT needs no root/vmnet entitlement' % os.getuid())

    # --- QMP pause/resume lifecycle ---
    oQmp.cmd('stop')
    oStatus = oQmp.cmd('query-status')
    fPaused = oStatus.get('status') == 'paused'
    oQmp.cmd('cont')
    oStatus = oQmp.cmd('query-status')
    record('qmp_pause_resume', fPaused and oStatus.get('status') == 'running', 'stop->paused, cont->running')

    # --- Single-threaded TCG evidence (task 6) ---
    with open(os.path.join(RUN, 'mttcg-probe-status.txt')) as oFile:
        sProbeStatus = oFile.read().strip()
    with open(os.path.join(RUN, 'mttcg-probe.log')) as oFile:
        sProbeLog = oFile.read().strip()
    RESULTS['info']['mttcg_probe'] = {'status': sProbeStatus, 'log': sProbeLog}
    oSer.run("(awk 'BEGIN{for(;;)x++}' >/dev/null 2>&1 &)")
    time.sleep(1)
    aoSamples = []
    for _ in range(3):
        oProc = subprocess.run(['ps', '-M', str(QEMU_PID)], capture_output=True, text=True)
        acCpu = []
        cAgg = None
        for sLine in oProc.stdout.splitlines()[1:]:
            if not sLine.strip():
                continue
            asCols = sLine.split()
            if sLine[0].isspace():
                # Indented thread line: PID %CPU STAT PRI STIME UTIME.
                if len(asCols) > 1:
                    try:
                        acCpu.append(float(asCols[1]))
                    except ValueError:
                        pass
            elif len(asCols) > 3:
                # Unindented process aggregate line: USER PID TT %CPU ...
                try:
                    cAgg = float(asCols[3])
                except ValueError:
                    pass
        if not acCpu and cAgg is not None:
            acCpu = [cAgg]
        aoSamples.append(acCpu)
        time.sleep(1)
    oSer.run('pkill awk')
    cDominant = 0.0
    for acCpu in aoSamples:
        cTotal = sum(acCpu)
        if cTotal > 0:
            cDominant = max(cDominant, max(acCpu) / cTotal)
    RESULTS['info']['thread_cpu_samples'] = aoSamples
    if not MTTCG:
        fSingle = cDominant >= 0.80
        record('single_threaded_tcg', fSingle,
               'thread=multi startup probe: %s (%s); default accel under load: one thread holds %.0f%% of QEMU CPU (samples %s)'
               % (sProbeStatus, sProbeLog[:120], cDominant * 100, aoSamples))
    else:
        cBusy = sum(1 for cCpu in (aoSamples[-1] if aoSamples else []) if cCpu > 20.0)
        fMulti = cDominant < 0.80 and cBusy >= 2
        record('mttcg_active', fMulti,
               'thread=multi requested: dominant thread %.0f%% of QEMU CPU, %d threads >20%% (samples %s)'
               % (cDominant * 100, cBusy, aoSamples))

    # --- VNC display + input (task 4) ---
    fVncDisplay = False
    fVncInput = False
    sInputPath = 'none'
    try:
        oVnc = connect_unix(os.path.join(RUN, 'vnc.sock'), 30)
        abVer = recvn(oVnc, 12)
        oVnc.sendall(b'RFB 003.008\n')
        cSecTypes = recvn(oVnc, 1)[0]
        abSecTypes = recvn(oVnc, cSecTypes)
        if 1 not in abSecTypes:
            raise RuntimeError('VNC server demands authentication: %s' % abSecTypes)
        oVnc.sendall(b'\x01')                       # security type: None (local unix socket)
        if struct.unpack('>I', recvn(oVnc, 4))[0] != 0:
            raise RuntimeError('VNC security handshake failed')
        oVnc.sendall(b'\x01')                       # ClientInit: shared
        abInit = recvn(oVnc, 24)
        iWidth, iHeight = struct.unpack('>HH', abInit[:4])
        cNameLen = struct.unpack('>I', abInit[20:24])[0]
        sName = recvn(oVnc, cNameLen).decode('utf-8', 'replace')
        # 32bpp truecolor, R at byte 2 (BGRA on the wire), then raw encoding only.
        oVnc.sendall(b'\x00\x00\x00\x00' + struct.pack('>BBBBHHHBBB', 32, 24, 0, 1, 255, 255, 255, 16, 8, 0) + b'\x00\x00\x00')
        oVnc.sendall(struct.pack('>BBH', 2, 0, 1) + struct.pack('>i', 0))
        oVnc.sendall(struct.pack('>BBHHHH', 3, 0, 0, 0, iWidth, iHeight))
        abHdr = recvn(oVnc, 4)
        if abHdr[0] != 0:
            raise RuntimeError('expected FramebufferUpdate, got message %d' % abHdr[0])
        cRects = struct.unpack('>H', abHdr[2:4])[0]
        abRgb = bytearray(iWidth * iHeight * 3)
        for _ in range(cRects):
            iX, iY, iW, iH, iEnc = struct.unpack('>HHHHi', recvn(oVnc, 12))
            if iEnc != 0:
                raise RuntimeError('unexpected encoding %d' % iEnc)
            abRaw = recvn(oVnc, iW * iH * 4)
            for iRow in range(iH):
                for iCol in range(iW):
                    iSrc = (iRow * iW + iCol) * 4
                    iDst = ((iY + iRow) * iWidth + iX + iCol) * 3
                    abRgb[iDst]     = abRaw[iSrc + 2]
                    abRgb[iDst + 1] = abRaw[iSrc + 1]
                    abRgb[iDst + 2] = abRaw[iSrc]
        sPpmPath = os.path.join(RUN, 'vnc-framebuffer.ppm')
        with open(sPpmPath, 'wb') as oFile:
            oFile.write(b'P6\n%d %d\n255\n' % (iWidth, iHeight))
            oFile.write(abRgb)
        cNonBlack = sum(1 for i in range(0, len(abRgb), 3) if abRgb[i] or abRgb[i+1] or abRgb[i+2])
        cFrac = cNonBlack / float(iWidth * iHeight)
        fVncDisplay = cFrac > 0.001
        record('vnc_display', fVncDisplay, '%dx%d "%s", %.2f%% non-black pixels, saved %s'
               % (iWidth, iHeight, sName, cFrac * 100, sPpmPath))
        measure('vnc_framebuffer', '%dx%d' % (iWidth, iHeight), '', sName)

        # Input: type at the VGA console (tty1) through the VNC socket, then
        # verify the side effect from the serial side.
        iRc, sOut, _ = oSer.run("ps | grep 'getty.*tty1' | grep -v grep | wc -l")
        if first_int(sOut) == 0:
            oSer.run('(/sbin/getty 38400 tty1 >/dev/null 2>&1 &)')
            time.sleep(2)
        def vnc_type(sText):
            for ch in sText:
                iKey = 0xFF0D if ch == '\n' else ord(ch)
                oVnc.sendall(struct.pack('>BBHI', 4, 1, 0, iKey))
                oVnc.sendall(struct.pack('>BBHI', 4, 0, 0, iKey))
                time.sleep(0.03)
        vnc_type('root\n')
        time.sleep(3)
        vnc_type('touch /tmp/vnc-input-ok\n')
        time.sleep(2)
        iRc, _, _ = oSer.run('test -f /tmp/vnc-input-ok')
        if iRc == 0:
            fVncInput = True
            sInputPath = 'vnc-key-events'
        else:
            # Fallback: QMP send-key (same QEMU console layer) to prove input plumbing.
            dQcodes = {'/': 'slash', '-': 'minus', ' ': 'spc', '\n': 'ret', '.': 'dot'}
            aoKeys = [{'type': 'qcode', 'data': dQcodes.get(ch, ch)} for ch in 'root\n']
            oQmp.cmd('send-key', keys=aoKeys)
            time.sleep(3)
            aoKeys = [{'type': 'qcode', 'data': dQcodes.get(ch, ch)} for ch in 'touch /tmp/vnc-input-ok\n']
            oQmp.cmd('send-key', keys=aoKeys)
            time.sleep(2)
            iRc, _, _ = oSer.run('test -f /tmp/vnc-input-ok')
            if iRc == 0:
                fVncInput = True
                sInputPath = 'qmp-send-key'
        record('guest_input', fVncInput, 'typed root login + touch via %s, verified from serial' % sInputPath)
        oVnc.close()
    except Exception as oXcpt:
        record('vnc_display', False, str(oXcpt))
    try:
        oQmp.cmd('screendump', filename=os.path.join(RUN, 'qemu-screendump.ppm'))
        fDump = os.path.getsize(os.path.join(RUN, 'qemu-screendump.ppm')) > 1000
        record('qmp_screendump', fDump, 'QMP screendump saved')
    except Exception as oXcpt:
        record('qmp_screendump', False, str(oXcpt))

    # --- ACPI shutdown via QMP (powerdown), then process teardown ---
    oSer.run('acpid')
    time.sleep(1)
    fAcpi = False
    sShutdownMethod = 'none'
    try:
        oQmp.cmd('system_powerdown')
        try:
            oQmp.wait_event('SHUTDOWN', 90)
            fAcpi = True
            sShutdownMethod = 'qmp-system_powerdown (ACPI, SHUTDOWN event)'
        except (ConnectionError, TimeoutError):
            pass
        tsDeadline = time.time() + 30
        while time.time() < tsDeadline and not qemu_exited():
            time.sleep(0.5)
        if qemu_exited() and not fAcpi:
            fAcpi = True
            sShutdownMethod = 'qmp-system_powerdown (ACPI, process exited)'
    except (ConnectionError, RuntimeError) as oXcpt:
        RESULTS['info']['powerdown_error'] = str(oXcpt)
    record('acpi_shutdown', fAcpi, sShutdownMethod)
    if not qemu_exited():
        sShutdownMethod = 'fallback: guest poweroff -f / qmp quit'
        try:
            oSer.run('poweroff -f', 30)
        except Exception:
            pass
        try:
            oQmp.cmd('quit', 15)
        except Exception:
            pass
        tsDeadline = time.time() + 15
        while time.time() < tsDeadline and not qemu_exited():
            time.sleep(0.5)
    record('qemu_teardown', qemu_exited(), 'shutdown method: %s' % sShutdownMethod)
    RESULTS['info']['shutdown_method'] = sShutdownMethod

    # --- Go/no-go evaluation (plan Phase 0 criteria) ---
    cSha = RESULTS['measurements'].get('cpu_sha256', {}).get('value', 0)
    fPerf = cBootSecs <= BOOT_TIMEOUT and cSha >= 5.0
    record('perf_experimental_floor', fPerf,
           'boot %.1f s <= %ds and sha256 %.1f MB/s >= 5 MB/s (spike floor for experimental light use)'
           % (cBootSecs, BOOT_TIMEOUT, cSha))
    dCriteria = {
        'x86_64_linux_boots_to_login': RESULTS['checks'].get('boot_to_login', {}).get('ok', False)
                                       and RESULTS['checks'].get('guest_login', {}).get('ok', False),
        'qmp_control_works': all(RESULTS['checks'].get(s, {}).get('ok', False) for s in
                                 ('qmp_connect', 'qmp_query_status', 'qmp_pause_resume', 'acpi_shutdown')),
        'display_input_usable': RESULTS['checks'].get('vnc_display', {}).get('ok', False)
                                and RESULTS['checks'].get('guest_input', {}).get('ok', False),
        'performance_acceptable_experimental': fPerf,
        'no_root_for_baseline_nat': RESULTS['checks'].get('nat_outbound_dns_http', {}).get('ok', False)
                                    and RESULTS['checks'].get('hostfwd_inbound', {}).get('ok', False)
                                    and RESULTS['checks'].get('no_root_required', {}).get('ok', False),
    }
    RESULTS['go_no_go'] = {'criteria': dCriteria, 'go': all(dCriteria.values())}
    print('\n  Go/no-go criteria:', flush=True)
    for sName, fOk in dCriteria.items():
        print('    [%s] %s' % ('PASS' if fOk else 'FAIL', sName), flush=True)
    print('  ==> %s\n' % ('GO' if all(dCriteria.values()) else 'NO-GO (see failures above)'), flush=True)

    with open(os.path.join(RUN, 'results.json'), 'w') as oFile:
        json.dump(RESULTS, oFile, indent=2, sort_keys=True)
    with open(os.path.join(RUN, 'summary.md'), 'w') as oFile:
        oFile.write('# QEMU x86-on-ARM spike run (%s, %s)\n\n' % (MACHINE, time.strftime('%Y-%m-%d %H:%M:%S')))
        oFile.write('- QEMU: %s\n- machine: %s, accel: %s, smp: %d, mem: %d MB\n- ISO: %s\n\n'
                    % (RESULTS['info']['qemu_version'], MACHINE, ACCEL, SMP, MEM, RESULTS['info']['iso']))
        oFile.write('## Checks\n\n| Check | Result | Detail |\n|---|---|---|\n')
        for sName, oChk in RESULTS['checks'].items():
            oFile.write('| %s | %s | %s |\n' % (sName, 'PASS' if oChk['ok'] else 'FAIL',
                                                oChk['detail'].replace('|', '\\|')[:200]))
        oFile.write('\n## Measurements\n\n| Metric | Value | Unit | Detail |\n|---|---|---|---|\n')
        for sName, oMeas in RESULTS['measurements'].items():
            oFile.write('| %s | %s | %s | %s |\n' % (sName, oMeas['value'], oMeas['unit'], oMeas['detail']))
        oFile.write('\n## Go/no-go\n\n')
        for sName, fOk in dCriteria.items():
            oFile.write('- %s: %s\n' % (sName, 'PASS' if fOk else 'FAIL'))
        oFile.write('\n**%s**\n' % ('GO' if all(dCriteria.values()) else 'NO-GO'))
    return 0 if all(dCriteria.values()) else 1

try:
    sys.exit(main())
except Exception as oXcpt:
    import traceback
    traceback.print_exc()
    try:
        RESULTS['fatal'] = str(oXcpt)
        with open(os.path.join(RUN, 'results.json'), 'w') as oFile:
            json.dump(RESULTS, oFile, indent=2, sort_keys=True)
    except Exception:
        pass
    sys.exit(2)
PYEOF
PY_RC=$?
set -e

# Reap QEMU and record its exit status; verify no orphan remains.
if kill -0 "$QEMU_PID" 2>/dev/null; then
    log "orchestrator finished with QEMU still running; terminating it"
    kill "$QEMU_PID" 2>/dev/null || true
    sleep 2
    kill -9 "$QEMU_PID" 2>/dev/null || true
fi
wait "$QEMU_PID" && QEMU_RC=0 || QEMU_RC=$?
echo "$QEMU_RC" > "$RUN/qemu-exit-code.txt"
if kill -0 "$QEMU_PID" 2>/dev/null; then
    die "QEMU process $QEMU_PID still alive after teardown (orphan!)"
fi
log "QEMU exit code: $QEMU_RC (reaped, no orphan)"
log "artifacts: $RUN (results.json, summary.md, serial-console.log, qemu-stderr.log, screenshots)"
if [ "$PY_RC" -eq 0 ]; then
    log "SPIKE RESULT: GO"
else
    log "SPIKE RESULT: NOT GO (python orchestrator rc=$PY_RC)"
fi
exit "$PY_RC"
