#!/bin/sh
# libcompiler_rt.dylib: the toolchain's compiler-rt builtins (libclang_rt.osx.a, arm64 slice) wrapped
# into the dylib the other libraries link as -lcompiler_rt. The gate checks that the builtins carry no
# LSE or PAC code (Xcode's are generic arm64).
#
#   userland/build-compiler-rt.sh OUTROOT
#
# Added from upstream compiler-rt (llvmorg-17.0.6, the LLVM runtimes' version), since Apple's libcompiler_rt has them
# and the toolchain's archive does not: __gcc_personality_v0 (C compiled with -fexceptions and cleanups, e.g.
# libobjc2) and __clear_cache (sys_icache_invalidate on Darwin); __udivti3 and __udivmodti4, which the archive has
# only hidden. They bind to libunwind and libsystem_platform, and compiler-rt's abort helper they pull in to libsystem_c's
# __assert_rtn.
set -eu
mkdir -p "${1:?usage: $0 OUTROOT}/usr/lib/system"
OUTROOT=$(cd "$1" && pwd)
SDK=${SDK:-$(xcrun --sdk macosx --show-sdk-path)}
A=$(xcrun clang -print-resource-dir)/lib/darwin/libclang_rt.osx.a
test -f "$A"
HERE=$(cd "$(dirname "$0")" && pwd)
CRT_TAG=llvmorg-17.0.6
W=$OUTROOT/../compiler-rt-extra
mkdir -p "$W"
for f in gcc_personality_v0.c clear_cache.c int_lib.h int_types.h int_endianness.h int_util.h; do
	[ -f "$W/$f" ] || curl -fsSL --retry 4 -o "$W/$f" "https://raw.githubusercontent.com/llvm/llvm-project/$CRT_TAG/compiler-rt/lib/builtins/$f"
done
CF="-target arm64-apple-macos13.0 -mcpu=cortex-a72 -O2 -isysroot $SDK"
# ___chkstk_darwin is in Apple's libcompiler_rt but not in the toolchain's builtins
xcrun clang $CF -c "$HERE/src/chkstk_darwin.s" -o "$W/chkstk_darwin.o"
xcrun clang $CF -fexceptions -c "$W/gcc_personality_v0.c" -o "$W/gcc_personality_v0.o"
xcrun clang $CF -c "$W/clear_cache.c" -o "$W/clear_cache.o"
# 128-bit division (__udivti3, from cairo): the toolchain's archive has it hidden (private extern), so the dylib
# does not export it. Its members are taken out of a copy of the arm64 slice and upstream's are linked instead
lipo -thin arm64 "$A" -output "$W/rt-arm64.a" 2>/dev/null || cp "$A" "$W/rt-arm64.a"
nm -m "$W/rt-arm64.a" 2>/dev/null | grep -E '___udiv(ti3|modti4)$' || true
for m in $(ar t "$W/rt-arm64.a" | grep -E '^(udivti3|udivmodti4)\.'); do ar d "$W/rt-arm64.a" "$m"; done
ranlib "$W/rt-arm64.a"
A=$W/rt-arm64.a
EXTRA=
for f in udivti3.c udivmodti4.c; do
	[ -f "$W/$f" ] || curl -fsSL --retry 4 -o "$W/$f" "https://raw.githubusercontent.com/llvm/llvm-project/$CRT_TAG/compiler-rt/lib/builtins/$f"
	xcrun clang $CF -c "$W/$f" -o "$W/${f%.c}.o"
	EXTRA="$EXTRA $W/${f%.c}.o"
done
xcrun clang -target arm64-apple-macos13.0 -isysroot "$SDK" -dynamiclib -nostdlib \
	-install_name /usr/lib/system/libcompiler_rt.dylib -umbrella System \
	-compatibility_version 1 -current_version 1 \
	-L"$OUTROOT/usr/lib/system" -lsystem_kernel -L"$SDK/usr/lib/system" -lunwind -lsystem_platform -lsystem_c \
	-Wl,-all_load "$A" "$W/chkstk_darwin.o" "$W/gcc_personality_v0.o" "$W/clear_cache.o" $EXTRA \
	-o "$OUTROOT/usr/lib/system/libcompiler_rt.dylib"
nm -gU "$OUTROOT/usr/lib/system/libcompiler_rt.dylib" | grep -E "___gcc_personality_v0|___clear_cache|___chkstk_darwin|___udivti3"
