#!/bin/sh
# Test the arm64e emulation of patch 0055 on Linux, without a kernel build. The sources come out of the
# patch itself. Needs clang, lld, llvm-mc, aarch64 glibc headers and qemu-aarch64, or docker:
#
#   docker build -t a72-compat tools/a72-compat
#   docker run --rm -u $(id -u):$(id -g) -v $PWD:/w -w /w a72-compat tools/a72-compat/run.sh
set -eu
ulimit -c 0       # the control run below is meant to crash
HERE=$(cd "$(dirname "$0")" && pwd)
PATCH=$(ls "$HERE"/../../xnu/patches-8796.141.3/0055-*.patch)
OUT=${OUT:-$HERE/../../build/a72-compat}
ROUNDS=${ROUNDS:-20000}
mkdir -p "$OUT/arm64"

python3 - "$PATCH" "$OUT" <<'PY'
import re, sys
patch, out = open(sys.argv[1]).read(), sys.argv[2]
files = {m[1]: m[2] for m in re.finditer(r"^diff --git a/(\S+) .*\n((?:(?!diff --git ).*\n)*)", patch, re.M)}
def added(name):
    return "".join(l[1:] + "\n" for l in files[name].split("\n") if l.startswith("+") and not l.startswith("+++ "))
for name in ("a72_emulate.c", "a72_emulate.h"):
    open(f"{out}/arm64/{name}", "w").write(added(f"osfmk/arm64/{name}"))
open(f"{out}/user_asm.S", "w").write('#include "user_asm_macros.S"\n' + added("osfmk/arm64/machine_routines_asm.s"))
PY

CC="clang --target=aarch64-linux-gnu -O2 -I$OUT -I$HERE"
# xnu's -Weverything -Werror, minus what it turns off itself (makedefs/MakeInc.def)
$CC -march=armv8-a -c -std=gnu11 -Werror -Weverything -Wno-pedantic -Wno-padded -Wno-c++-compat -Wno-c++98-compat \
	-Wno-switch-enum -Wno-covered-switch-default -Wno-declaration-after-statement -Wno-sign-conversion \
	-Wno-unsafe-buffer-usage -Wno-switch-default -Wno-reserved-macro-identifier \
	"$OUT/arm64/a72_emulate.c" -o "$OUT/a72_emulate.o"
$CC -march=armv8-a -c "$OUT/user_asm.S" -o "$OUT/user_asm.o"
for t in difftest e2e; do
	$CC -march=armv8-a -Wall -Wextra -fuse-ld=lld -static "$HERE/$t.c" "$OUT/a72_emulate.o" "$OUT/user_asm.o" -lpthread -o "$OUT/$t"
done

qemu-aarch64 -cpu max "$OUT/difftest" "$ROUNDS" > "$OUT/difftest.log" 2>&1 & p1=$!
(qemu-aarch64 -cpu max "$OUT/difftest" 4000 "$OUT/words.txt" && python3 "$HERE/check_decode.py" "$OUT/words.txt") > "$OUT/decode.log" 2>&1 & p2=$!
qemu-aarch64 -cpu cortex-a72 "$OUT/e2e" emulate > "$OUT/e2e.log" 2>&1 & p3=$!
status=0
wait $p1 || status=1
wait $p2 || status=1
wait $p3 || status=1
cat "$OUT/difftest.log" "$OUT/decode.log" "$OUT/e2e.log"
# control: the same program without the emulation must not get through (132 = SIGILL)
rc=0; qemu-aarch64 -cpu cortex-a72 "$OUT/e2e" > "$OUT/control.log" 2>&1 || rc=$?
if [ "$rc" = 132 ]; then echo "CONTROL PASS (SIGILL without emulation)"; else echo "CONTROL FAIL (exit $rc)"; status=1; fi
if [ $status = 0 ]; then echo "A72-COMPAT PASS"; else echo "A72-COMPAT FAIL"; fi
exit $status
