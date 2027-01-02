#!/usr/bin/env bash
# Boot the U64-II firmware in ue2emu and run one unit of suites against it.
#
#   run.sh UNIT FIRMWARE OUT
#
# UNIT is a name in plan.py, FIRMWARE an ultimate.elf or ultimate.app, OUT a directory for the
# results. ue2emu and a python3 with tests/requirements.txt must be on PATH. The exit status is
# that of run-tests.
#
# The emulator forwards the device's own ports on 127.0.0.1, so the suites need no setting. They
# are below 1024: on Linux, allow that once with
#   sudo sysctl -w net.ipv4.ip_unprivileged_port_start=0
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
unit=${1:?usage: run.sh UNIT FIRMWARE OUT}
firmware=${2:?usage: run.sh UNIT FIRMWARE OUT}
out=${3:?usage: run.sh UNIT FIRMWARE OUT}
control=16400
pid=

suites=()
names=$("$root/tests/emulator/plan.py" suites "$unit")
for suite in $names; do suites+=(-s "$suite"); done

mkdir -p "$out"
work=$(mktemp -d)

# REST, FTP, Telnet and the DMA service, and the ports the FTP server hands out for data
# connections: one after the other from 51000, starting over with each boot.
forwards=tcp:80:80,tcp:21:21,tcp:23:23,tcp:64:64
for port in $(seq 51000 51999); do forwards+=,tcp:$port:$port; done

stop() {
    [ -n "$pid" ] || return 0
    # "quit" writes the flash image back; a kill would lose it.
    (exec 3<>"/dev/tcp/127.0.0.1/$control" && echo quit >&3 && cat <&3) >/dev/null 2>&1 || kill "$pid" 2>/dev/null || true
    wait "$pid" || true
    pid=
}
trap 'stop; rm -rf "$work"' EXIT

boot() {
    ue2emu run --headless --firmware "$firmware" --roms "$root/roms" --c64-roms "$work/c64" \
        --flash "$work/flash.bin" --net user --hostfwd "$forwards" --control "127.0.0.1:$control" \
        >>"$out/console.log" 2>>"$out/emulator.log" &
    pid=$!
    for _ in $(seq 120); do
        curl -fsS -m 2 http://127.0.0.1/v1/version >/dev/null 2>&1 && return
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.5
    done
    echo "run.sh: the firmware did not answer over REST; the end of the logs:" >&2
    tail -n 20 "$out/emulator.log" "$out/console.log" >&2
    exit 1
}

# The C64 ROMs, all from roms/: system_roms.bin is BASIC followed by the KERNAL.
mkdir "$work/c64"
cp "$root/roms/characters.901225-01.bin" "$work/c64/"
cp "$root/roms/basic.bin" "$work/c64/basic.901226-01.bin"
tail -c 8192 "$root/roms/system_roms.bin" >"$work/c64/kernal.901227-03.bin"

# The flash starts empty. Store the drive ROMs and sounds the updater installs on a real
# device (update_u64ii.cc), then boot again so that the drives start with them.
boot
for drive in 1541 1571 1581; do
    curl -fsS -T "$root/roms/$drive.bin" "ftp://127.0.0.1/Flash/roms/$drive.rom"
    curl -fsS -T "$root/roms/snds$drive.bin" "ftp://127.0.0.1/Flash/roms/snds$drive.bin"
done
stop
boot

status=0
"$root/run-tests" --profile quick "${suites[@]}" --attempts 2 -o "$out/run" 127.0.0.1 || status=$?
python3 "$root/tools/e2e_report.py" "$out/run" >/dev/null || true
exit "$status"
