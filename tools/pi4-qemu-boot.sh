#!/bin/sh
# Boot an xnu-bcm2711 kernel on QEMU raspi4b through the loader.
#
#   [RAMDISK=image | SDIMG=image] [CMDLINE=...] tools/pi4-qemu-boot.sh KERNEL [SECONDS]
#
# MEM (default 2G) is the -m value and sets the layout: RAM is 0..MEM minus the
# peripheral window at 0xfc000000, the payload sits 256 MiB below the top of
# that, and the kernel gets 0x10000000 up to the payload. QEMU 9.0 only accepts
# -m 2G for raspi4b ("Invalid RAM size, should be 2 GiB"); 4G needs a newer QEMU.
# MEM=HW is the layout for a real Pi 4 (run on QEMU with -m 2G): RAM ends at 688 MiB, below the GPU memory
# hole the firmware reserves, and the payload sits only 64 MiB under that (the firmware places it with
# `initramfs`; tools/mksdcard.sh writes the address from payload.pa).
#
# Needs an aarch64 gcc (CC, default aarch64-linux-gnu-gcc), qemu-system-aarch64
# (QEMU, default qemu-system-aarch64) and python3. The mini UART (what the
# kernel's Pi 4 driver uses) is QEMU's serial1; the log lands in OUT/uart1.log.
set -eu
KERNEL=${1:?usage: $0 KERNEL [SECONDS]}
SECS=${2:-60}
CC=${CC:-aarch64-linux-gnu-gcc}
QEMU=${QEMU:-qemu-system-aarch64}
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$HERE/build/qemu-pi4}
MEM=${MEM:-2G}
CPUS=${CPUS:-4}          # cores xnu enables (boot-arg cpus=N; 1 = no SMP); QEMU raspi4b always has 4
case "$MEM" in
    1G) TOP=0x40000000 ;; 2G) TOP=0x80000000 ;; 4G|8G) TOP=0xfc000000 ;;
    HW) TOP=0x2b000000; PAYLOAD_OFF=0x04000000; QEMU_M=${QEMU_M:-2G} ;;
    *) echo "MEM must be 1G, 2G, 4G, 8G or HW"; exit 1 ;;
esac
PAYLOAD_PA=$((TOP - ${PAYLOAD_OFF:-0x10000000}))
MEM_SIZE=${MEM_SIZE:-$((PAYLOAD_PA - 0x10000000))}
mkdir -p "$OUT"

# 1. loader (loader/*.S, loader/*.c, loader/link.ld) at 0x80000
$CC -c -march=armv8-a "$HERE/loader/start.S" -o "$OUT/start.o"
$CC -c -march=armv8-a ${LOADER_CFLAGS:-} -DPAYLOAD_PA=$(printf 0x%xUL $PAYLOAD_PA) -mgeneral-regs-only -ffreestanding -fno-builtin \
    -fno-stack-protector -fno-pic -Wall -Wextra -O2 "$HERE/loader/main.c" -o "$OUT/main.o"
$CC -nostdlib -static -T "$HERE/loader/link.ld" -o "$OUT/loader.elf" "$OUT/start.o" "$OUT/main.o"

# 2. payload: the kernel's segments + ADT + command line, placed at PAYLOAD_PA
# RAMDISK=image makes the payload carry a RAM disk root (boot-arg rd=md0);
# SDIMG=image attaches it as the SD card (a power-of-two size) and roots on it (rd=sdroot0); with SDPART=N
# the root is MBR partition N of the card (boot-arg sdpart=N) instead of the whole card.
# CMDLINE overrides the default boot-args.
set -- "$KERNEL" "$OUT/payload.bin" --mem-size "$MEM_SIZE"
# Spinlock timeouts: xnu's defaults are timebase ticks sized for Apple's 24 MHz (0.25 s, ticket locks 0.125 s);
# at the Pi's 54 MHz they are 0.11 s and 55 ms. Emulated cores are host threads, and a host with fewer cores than
# the guest deschedules a lock holder for longer than that, so a ticket-lock waiter panics ("Ticket spinlock ...
# timeout", seen in CI with cpus=4 on a 3-core runner). With SMP, wait up to 10 s (spin) and 5 s (ticket).
LOCK_ARGS=
[ "$CPUS" -le 1 ] || LOCK_ARGS=" slto_us=10000000 tlto_us=5000000"
if [ -n "${RAMDISK:-}" ]; then
    set -- "$@" --ramdisk "$RAMDISK"
    : "${CMDLINE:=debug=0xc serial=3 cpus=$CPUS$LOCK_ARGS wdt=-1 keepsyms=1 kt_fixed_zones=120 -noprogress rd=md0}"
fi
if [ -n "${SDIMG:-}" ]; then
    : "${CMDLINE:=debug=0xc serial=3 cpus=$CPUS$LOCK_ARGS wdt=-1 keepsyms=1 kt_fixed_zones=120 -noprogress rd=sdroot0${SDPART:+ sdpart=$SDPART}}"
fi
# EXTRA_BOOTARGS is appended to the default boot-args (e.g. fbtest=1)
[ -n "${CMDLINE:-}" ] && [ -n "${EXTRA_BOOTARGS:-}" ] && CMDLINE="$CMDLINE $EXTRA_BOOTARGS"
[ -n "${CMDLINE:-}" ] && set -- "$@" --cmdline "$CMDLINE"
python3 "$HERE/tools/mkpi_payload.py" "$@"
echo "$PAYLOAD_PA" > "$OUT/payload.pa"
echo "$MEM" > "$OUT/payload.mem"

# 3. run; QEMU's generic loader puts the payload at PAYLOAD_PA
rm -f "$OUT/uart1.log"
# SHOT=file.ppm: take a screendump of the emulated display SHOT_AFTER (default 90) seconds after the start.
# MOUSE=1: the PL011 (serial0) is a unix socket, and three Microsoft serial mouse reports (dx 100, dy 50 each)
# are written to it 15 seconds before the screendump, or, with MOUSE_WHEN=pattern, as soon as the console log
# (uart1.log) has a line matching that grep pattern (for a client that only reports while /etc/rc runs: after rc the
# console tty is revoked and background output is lost).
send_mouse() {
    python3 - "$OUT/mouse.sock" <<'PY' || true
import socket, sys, time
c = socket.socket(socket.AF_UNIX)
c.connect(sys.argv[1])
for _ in range(3):
    c.sendall(bytes([0x41, 0x24, 0x32]))
    time.sleep(0.5)
time.sleep(1)
PY
}
rm -f "$OUT/mon.sock" "$OUT/mouse.sock"
if [ -n "${MOUSE:-}" ] && [ -n "${MOUSE_WHEN:-}" ]; then
    (
        i=0
        until grep -aq -- "$MOUSE_WHEN" "$OUT/uart1.log" 2>/dev/null; do
            sleep 0.5
            i=$((i + 1))
            [ "$i" -lt $(( SECS * 2 )) ] || exit 0
        done
        echo "mouse: reports sent after \"$MOUSE_WHEN\""
        send_mouse
    ) &
fi
if [ -n "${SHOT:-}" ]; then
    (
        sleep "$(( ${SHOT_AFTER:-90} - 15 ))"
        [ -z "${MOUSE:-}" ] || [ -n "${MOUSE_WHEN:-}" ] || send_mouse
        sleep 12
        python3 - "$OUT/mon.sock" "$SHOT" <<'PY' || true
import socket, sys, time
c = socket.socket(socket.AF_UNIX)
c.connect(sys.argv[1])
time.sleep(0.5)
c.recv(4096)
c.sendall(('screendump %s\n' % sys.argv[2]).encode())
time.sleep(2)
PY
    ) &
fi
# HANG_SECS (default 240, 0 = off): when the console log has not grown for that long, dump every vCPU's PC and
# frame-pointer backtrace through the monitor (tools/qemu-cpu-dump.py) into OUT/hang-N.txt and stdout; again after
# each further stall. HANG_WORDS: kernel symbols whose 64-bit values go into the dump too. The watch ends when the
# log matches HANG_UNTIL (default USERLAND-SELFTEST-OK: after /etc/rc a booted system sits quietly at its prompt);
# then one more dump, with each CPU's cpu_signal, goes into OUT/booted.txt.
rm -f "$OUT"/hang-*.txt
if [ "${HANG_SECS:-240}" -gt 0 ]; then
    (
        n=0; last=-1; quiet=0
        while sleep 5; do
            [ -S "$OUT/mon.sock" ] || continue
            if grep -aq -- "${HANG_UNTIL:-USERLAND-SELFTEST-OK}" "$OUT/uart1.log" 2>/dev/null; then
                python3 "$HERE/tools/qemu-cpu-dump.py" "$OUT/mon.sock" "$KERNEL" cpu_signal ${HANG_WORDS:-} > "$OUT/booted.txt" 2>&1 || true
                break
            fi
            size=$(wc -c < "$OUT/uart1.log" 2>/dev/null || echo 0)
            if [ "$size" != "$last" ]; then last=$size; quiet=0; continue; fi
            quiet=$((quiet + 5))
            [ "$quiet" -eq "${HANG_SECS:-240}" ] || continue
            n=$((n + 1))
            python3 "$HERE/tools/qemu-cpu-dump.py" "$OUT/mon.sock" "$KERNEL" ${HANG_WORDS:-} > "$OUT/hang-$n.txt" 2>&1 || true
            echo "----- console silent for ${quiet}s at $size bytes: vCPU state ($OUT/hang-$n.txt)"
            cat "$OUT/hang-$n.txt"
        done
    ) &
    WATCH=$!
fi
# STOP_WHEN=pattern: quit QEMU (through the monitor) as soon as the console log has a line matching it.
# STOP_DUMP=N: wait N seconds first, then dump the vCPUs and each CPU's cpu_signal into OUT/stop.txt.
if [ -n "${STOP_WHEN:-}" ]; then
    (
        until grep -aq -- "$STOP_WHEN" "$OUT/uart1.log" 2>/dev/null; do sleep 1; done
        if [ -n "${STOP_DUMP:-}" ]; then
            sleep "$STOP_DUMP"
            python3 "$HERE/tools/qemu-cpu-dump.py" "$OUT/mon.sock" "$KERNEL" cpu_signal ${HANG_WORDS:-} > "$OUT/stop.txt" 2>&1 || true
        fi
        python3 - "$OUT/mon.sock" <<'PY' || true
import socket, sys, time
c = socket.socket(socket.AF_UNIX)
c.connect(sys.argv[1])
time.sleep(0.5)
c.sendall(b'quit\n')
time.sleep(1)
PY
    ) &
    STOPPER=$!
fi
SERIAL0=null
[ -z "${MOUSE:-}" ] || SERIAL0="unix:$OUT/mouse.sock,server,nowait"
set +e
timeout "$SECS" "$QEMU" -M raspi4b -cpu cortex-a72 -m "${QEMU_M:-$MEM}" -kernel "$OUT/loader.elf" \
    -device loader,file="$OUT/payload.bin",addr=$PAYLOAD_PA,force-raw=on \
    ${SDIMG:+-drive file="$SDIMG",if=sd,format=raw} \
    -monitor unix:"$OUT/mon.sock",server,nowait \
    -display none -serial "$SERIAL0" -serial file:"$OUT/uart1.log" \
    -D "$OUT/qemu.log" -d ${QEMU_D:-guest_errors} -no-reboot
rc=$?
[ -z "${WATCH:-}" ] || kill "$WATCH" 2>/dev/null
[ -z "${STOPPER:-}" ] || kill "$STOPPER" 2>/dev/null
set -e
echo "qemu exit=$rc (124 = still running at the timeout)"
echo "uart1 log: $OUT/uart1.log"
