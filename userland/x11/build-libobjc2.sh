#!/bin/sh
# GNUstep's Objective-C runtime (libobjc2) and userland/src/objctest.m, as plain arm64 for the Cortex-A72 against
# our libSystem, installed under /usr/GNUstep. Phase 0 of docs/x11-gnustep-plan.md. macOS with Xcode only.
#
#   userland/x11/build-libobjc2.sh WORKDIR OUTROOT
#
# Darwin changes (userland/x11/libobjc2-darwin.patch): Mach-O page relocations in the aarch64 objc_msgSend; the
# runtime's own Objective-C sources use the gnustep-1.9 ABI (constructor-registered modules: gnustep-2.0 finds its
# metadata through ELF/COFF section bounds); the blocks runtime is libSystem's (Apple's libclosure, which has
# _Block_use_RR2), with its Block_private.h from the macOS 13.5 libclosure sources.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "${1:?usage: $0 WORKDIR OUTROOT}" "${2:?usage: $0 WORKDIR OUTROOT}"
WORK=$(cd "$1" && pwd)
OUT=$(cd "$2" && pwd)
PREFIX=/usr/GNUstep

LIBOBJC2_TAG=v2.3
LIBOBJC2_COMMIT=e877e782fb965c4e870d2ecf6aff58dddc6290ae
ROBINMAP_TAG=v1.4.0

TARGET_FLAGS="-mcpu=cortex-a72"
# LIBOBJC2_DEBUG_EH=1: libobjc2's exception-handling trace on stderr (personality and throw decisions)
[ -z "${LIBOBJC2_DEBUG_EH:-}" ] || TARGET_FLAGS="$TARGET_FLAGS -DDEBUG_EXCEPTIONS"
# Objective-C goes through objc-cc (clang's GNU runtime code generation emits COMDATs, which Mach-O lacks)
mkdir -p "$WORK/bin"
ln -sf "$HERE/x11/objc-cc" "$WORK/bin/objc-cc"
ln -sf "$HERE/x11/objc-cc" "$WORK/bin/objc-c++"
OBJCC=$WORK/bin/objc-cc
OBJCXX=$WORK/bin/objc-c++
export MACOSX_DEPLOYMENT_TARGET=13.0

# sources
if [ ! -d "$WORK/libobjc2" ]; then
	git clone -q --depth 1 --branch "$LIBOBJC2_TAG" https://github.com/gnustep/libobjc2 "$WORK/libobjc2"
	[ "$(git -C "$WORK/libobjc2" rev-parse HEAD)" = "$LIBOBJC2_COMMIT" ] || { echo "libobjc2 $LIBOBJC2_TAG is not $LIBOBJC2_COMMIT"; exit 1; }
	git -C "$WORK/libobjc2" apply "$HERE/x11/libobjc2-darwin.patch"
fi
[ -d "$WORK/robin-map" ] || git clone -q --depth 1 --branch "$ROBINMAP_TAG" https://github.com/Tessil/robin-map "$WORK/robin-map"
[ -d "$WORK/apple/libclosure" ] || python3 -I "$HERE/fetch-sources.py" "$WORK/apple" libclosure
CLOSURE=$(cd "$WORK/apple/libclosure" && pwd)

# runtime
cmake -S "$WORK/libobjc2" -B "$WORK/libobjc2-build" -G Ninja \
	-DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang \
	-DCMAKE_OBJC_COMPILER="$OBJCC" -DCMAKE_OBJCXX_COMPILER="$OBJCXX" \
	-DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
	-DCMAKE_C_FLAGS="$TARGET_FLAGS -I$CLOSURE -DNO_OBJCXX" -DCMAKE_CXX_FLAGS="$TARGET_FLAGS -I$CLOSURE" \
	-DCMAKE_OBJC_FLAGS="$TARGET_FLAGS -I$CLOSURE" -DCMAKE_OBJCXX_FLAGS="$TARGET_FLAGS -I$CLOSURE" \
	-DCMAKE_ASM_FLAGS="$TARGET_FLAGS" -DCMAKE_SHARED_LINKER_FLAGS=-Wl,-headerpad_max_install_names \
	-DCMAKE_INSTALL_PREFIX=$PREFIX -DCMAKE_INSTALL_NAME_DIR=$PREFIX/lib -DCMAKE_MACOSX_RPATH=OFF \
	-DGNUSTEP_INSTALL_TYPE=NONE -DTESTS=OFF -DOLDABI_COMPAT=ON -DLIBOBJC_RUNTIME_ABI=gnustep-1.9 \
	-DEMBEDDED_BLOCKS_RUNTIME=OFF -DBUILD_STATIC_LIBOBJC=OFF \
	-DFETCHCONTENT_SOURCE_DIR_ROBINMAP="$WORK/robin-map"
cmake --build "$WORK/libobjc2-build"
DESTDIR="$OUT" cmake --install "$WORK/libobjc2-build"

# test program
mkdir -p "$OUT$PREFIX/bin"
"$OBJCC" -target arm64-apple-macos13.0 $TARGET_FLAGS -O1 -g \
	-fobjc-runtime=gnustep-1.9 -fblocks -fobjc-exceptions -fno-constant-cfstrings \
	-Wno-objc-root-class -I"$OUT$PREFIX/include" -I"$CLOSURE" \
	-c "$HERE/src/objctest.m" -o "$WORK/objctest.o"
clang -target arm64-apple-macos13.0 "$WORK/objctest.o" -L"$OUT$PREFIX/lib" -lobjc -o "$OUT$PREFIX/bin/objctest"
# plain C++ exceptions, to tell libobjc2 problems from libc++abi/libunwind ones
xcrun clang++ -target arm64-apple-macos13.0 $TARGET_FLAGS -O1 -g -std=c++17 "$HERE/src/cxxtest.cc" -o "$OUT$PREFIX/bin/cxxtest"

find "$OUT$PREFIX" -type f | sort
otool -L "$OUT$PREFIX/bin/objctest" "$OUT$PREFIX"/lib/libobjc*.dylib
# exception tables: personality and LSDA of main, unwind info of objc_exception_throw
xcrun llvm-objdump --unwind-info "$OUT$PREFIX/bin/objctest" | head -40 || true
nm -m "$OUT$PREFIX/bin/objctest" | grep -Ei "personality|eh_typename|objc_exception" || true
xcrun llvm-objdump --unwind-info "$OUT$PREFIX"/lib/libobjc.*.*.dylib | grep -c "start:" || true
