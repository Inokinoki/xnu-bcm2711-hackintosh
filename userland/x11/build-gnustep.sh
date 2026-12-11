#!/bin/sh
# GNUstep for the BCM2711 userland (phase 3 of docs/x11-gnustep-plan.md): libffi, gnustep-make, gnustep-base,
# gnustep-gui, gnustep-back (X11 server, cairo graphics), GWorkspace and the gstest client, as plain arm64 for the
# Cortex-A72 against our libSystem, libobjc2 (build-libobjc2.sh) and the X libraries (build-x11.sh), installed under
# /usr/GNUstep (GNUstep's own "gnustep" layout: System/Library/Libraries, System/Tools, ...).
#
#   userland/x11/build-gnustep.sh WORKDIR OUTROOT
#
# WORKDIR is build-x11.sh's (its pkg-config copies in WORKDIR/pc), OUTROOT the same root.
#
# How it builds for a root the runner does not have:
# - Every configure runs in cross mode (--host differs from --build): its test programs would load our libraries
#   from paths that do not exist on the runner. gnustep-base takes the answers from gnustep-base-cross.config.
# - gnustep-make is installed with DESTDIR (its makefiles and GNUstep.conf name /usr/GNUstep). The packages after
#   it build against a copy of GNUstep.conf with every /usr/GNUstep path moved into OUTROOT
#   (GNUSTEP_CONFIG_FILE), so they install straight into OUTROOT, and base's own tools (plmerge ...), which the
#   later builds run on the runner, find everything.
# - For the same reason, while building, the libraries in OUTROOT carry OUTROOT install names (libobjc2, libffi
#   and the X libraries are renamed first; GNUstep's get theirs from --enable-absolute-install-paths). At the end
#   every install name and reference under OUTROOT loses the OUTROOT prefix.
# - Objective-C compiles go through objc-cc (COMDATs, see build-libobjc2.sh), with the gnustep-1.9 ABI
#   (library combo ng-gnu-gnu, --with-runtime-abi) and -fno-constant-cfstrings.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "${1:?usage: $0 WORKDIR OUTROOT}" "${2:?usage: $0 WORKDIR OUTROOT}"
WORK=$(cd "$1" && pwd)
OUT=$(cd "$2" && pwd)
G=/usr/GNUstep
X=/usr/X11
NCPU=$(sysctl -n hw.ncpu)
HOSTTRIPLE=aarch64-apple-darwin22.6.0
BUILDTRIPLE=aarch64-apple-darwin$(uname -r)
CROSS="--host=$HOSTTRIPLE --build=$BUILDTRIPLE"

export LC_ALL=C
export MACOSX_DEPLOYMENT_TARGET=13.0

# fetch and unpack libffi and GNUstep (userland/x11/gnustep-sources.txt)
mkdir -p "$WORK/src" "$WORK/tarballs"
grep -v '^#' "$HERE/x11/gnustep-sources.txt" | while read -r name url sum; do
	t="$WORK/tarballs/${url##*/}"
	[ -f "$t" ] || curl -fsSL --retry 6 --retry-delay 10 --retry-all-errors -o "$t" "$url" || { echo "download failed: $url"; exit 1; }
	echo "$sum  $t" | shasum -a 256 -c - >/dev/null || { echo "sha256 mismatch: $t"; exit 1; }
	[ -d "$WORK/src/$name" ] || tar -xf "$t" -C "$WORK/src"
done
export PKG_CONFIG_LIBDIR="$WORK/pc"
unset PKG_CONFIG_PATH

# Mach-O files under DIR...: FILTER is sed applied to every install name and dependency; re-signed when changed
rename_dylibs() {
	filter=$1
	shift
	for f in $(find "$@" -type f); do
		file "$f" | grep -q Mach-O || continue
		changed=
		id=$(otool -D "$f" | sed -n 2p)
		if [ -n "$id" ]; then
			new=$(echo "$id" | sed "$filter")
			[ "$new" = "$id" ] || { install_name_tool -id "$new" "$f"; changed=1; }
		fi
		for dep in $(otool -L "$f" | sed 1d | awk '{print $1}'); do
			new=$(echo "$dep" | sed "$filter")
			[ "$new" = "$dep" ] || { install_name_tool -change "$dep" "$new" "$f"; changed=1; }
		done
		[ -z "$changed" ] || adhoc_sign "$f"
	done
}

# ad-hoc signature after install_name_tool. Signed as a copy outside any folder: codesign takes the executable
# of a GNUstep bundle (X.bundle/X, no Contents/) for part of a bundle and refuses it
adhoc_sign() {
	cp "$1" "$WORK/sign.tmp"
	codesign -f -s - "$WORK/sign.tmp" || { echo "codesign failed: $1"; exit 1; }
	cat "$WORK/sign.tmp" > "$1"
	rm -f "$WORK/sign.tmp"
}

# autotools package, built in its source tree: NAME [configure options]
at() {
	name=$1
	shift
	echo "=== $name"
	(cd "$WORK/src/$name" && ./configure "$@" >configure.out 2>&1) || {
		tail -30 "$WORK/src/$name/configure.out"
		echo "--- config.log, the last failed tests:"
		grep -n -B12 "^configure:[0-9]*: result: no\|error:" "$WORK/src/$name/config.log" | tail -80
		exit 1
	}
}

# libffi (gnustep-base's NSInvocation and forwarding), plain C
echo "=== libffi-3.4.8"
(cd "$WORK/src/libffi-3.4.8" && CC=clang CFLAGS="-mcpu=cortex-a72 -O2 -g" \
	LDFLAGS="-Wl,-headerpad_max_install_names" ./configure --prefix=$G --disable-static --enable-shared \
	--disable-docs --disable-multi-os-directory >configure.out 2>&1) || { tail -40 "$WORK/src/libffi-3.4.8/configure.out"; exit 1; }
make -C "$WORK/src/libffi-3.4.8" -j"$NCPU"
make -C "$WORK/src/libffi-3.4.8" install DESTDIR="$OUT" >/dev/null
find "$OUT$G" -name '*.la' -delete

# build-time install names: OUTROOT paths for everything GNUstep links
rename_dylibs "s|^$G/|$OUT$G/|; s|^$X/|$OUT$X/|" "$OUT$G/lib" "$OUT$X/lib"

mkdir -p "$WORK/bin"
ln -sf "$HERE/x11/objc-cc" "$WORK/bin/objc-cc"
ln -sf "$HERE/x11/objc-cc" "$WORK/bin/objc-c++"
export CC="$WORK/bin/objc-cc" CXX="$WORK/bin/objc-c++"
export CFLAGS="-mcpu=cortex-a72 -O2 -g -fno-constant-cfstrings"
export CXXFLAGS="$CFLAGS"
export OBJCFLAGS="-fno-constant-cfstrings"
# OS_OBJECT_USE_OBJC=0: Foundation.h includes the SDK's dispatch.h when it exists, and under ARC its os/object.h
# would make dispatch objects Objective-C classes from Apple's objc/NSObject.h, which libobjc2's headers clash with
export CPPFLAGS="-I$OUT$G/include -I$OUT$X/include -I$OUT$X/include/freetype2 -DOS_OBJECT_USE_OBJC=0"
export LDFLAGS="-Wl,-headerpad_max_install_names -L$OUT$G/lib -L$OUT$X/lib"

# gnustep-make. Darwin's GNU-runtime link line has -read_only_relocs, which the arm64 linker refuses
echo "=== gnustep-make-2.9.2"
sed -i '' 's/ -read_only_relocs warning//' "$WORK/src/gnustep-make-2.9.2/target.make"
at gnustep-make-2.9.2 $CROSS --prefix=$G --with-layout=gnustep --with-config-file=$G/GNUstep.conf \
	--with-library-combo=ng-gnu-gnu --with-runtime-abi=gnustep-1.9 --disable-objc-arc \
	--enable-absolute-install-paths --enable-native-objc-exceptions
make -C "$WORK/src/gnustep-make-2.9.2" install DESTDIR="$OUT" >/dev/null
cat "$OUT$G/GNUstep.conf" | grep -v '^#' | grep .

# the build-time configuration: every /usr/GNUstep path inside OUTROOT
sed "s|=$G|=$OUT$G|" "$OUT$G/GNUstep.conf" > "$WORK/GNUstep-build.conf"
export GNUSTEP_CONFIG_FILE="$WORK/GNUstep-build.conf"
export GNUSTEP_USER_CONFIG_FILE=/nonexistent/.GNUstep.conf
export GNUSTEP_MAKEFILES="$OUT$G/System/Library/Makefiles"
# the System domain for building too: absolute install names come from the domain at link time
export GNUSTEP_INSTALLATION_DOMAIN=SYSTEM
export PATH="$OUT$G/System/Tools:$PATH"
gnustep-config --objc-flags
gnustep-config --base-libs

# gnustep-base: no iconv, ICU, libxml2, TLS, zeroconf, libdispatch, curl/NSURLSession, unwind (none in our root,
# and the runner's SDK has some of them, which configure would otherwise pick up)
at gnustep-base-1.30.0 $CROSS --with-cross-compilation-info="$HERE/x11/gnustep-base-cross.config" \
	--with-config-file=$G/GNUstep.conf --with-default-config="$OUT$G/GNUstep.conf" \
	--disable-iconv --disable-xml --disable-tls --disable-icu --disable-zeroconf --disable-libdispatch \
	--disable-nsurlsession --with-curl=/nonexistent --without-unwind --disable-bfd \
	--with-ffi-include="$OUT$G/include" --with-ffi-library="$OUT$G/lib"
grep -E "^#define (HAVE_LOAD_METHOD|GS_FAKE_MAIN|HAVE_POLL_F|USE_LIBFFI|HAVE_FFI)" \
	"$WORK/src/gnustep-base-1.30.0/Headers/GNUstepBase/config.h" || true
make -C "$WORK/src/gnustep-base-1.30.0" -j"$NCPU"
make -C "$WORK/src/gnustep-base-1.30.0" install >/dev/null

# gnustep-make runs plmerge for bundles' Info-gnustep.plist (gnustep-back's) and pl2link for applications' .desktop
# files. Ours is built for the Pi: on the
# runner, with Apple's Objective-C runtime loaded next to libobjc2, it crashes before main. Host stand-ins
# (userland/x11/plmerge-host) come first in PATH instead
mkdir -p "$WORK/hostbin"
ln -sf "$HERE/x11/plmerge-host" "$WORK/hostbin/plmerge"
ln -sf "$HERE/x11/plmerge-host" "$WORK/hostbin/pl2link"
export PATH="$WORK/hostbin:$PATH"

# gnustep-gui: TIFF only (libtiff from build-x11.sh); no JPEG, PNG, GIF, ImageMagick, ICU, aspell, sound,
# speech, CUPS
at gnustep-gui-0.31.1 $CROSS --with-tiff-include="$OUT$X/include" --with-tiff-library="$OUT$X/lib" \
	--disable-jpeg --disable-png --disable-ungif --disable-libgif --disable-imagemagick --disable-icu \
	--disable-aspell --disable-sound --disable-speech --disable-speech-recognizer --disable-cups
# gnustep-gui-noxml.c: the NSXMLElement class reference of the XIB/storyboard loaders (no NSXML in base)
if ! grep -q gnustep-gui-noxml.c "$WORK/src/gnustep-gui-0.31.1/Source/GNUmakefile"; then
	cp "$HERE/x11/gnustep-gui-noxml.c" "$WORK/src/gnustep-gui-0.31.1/Source/"
	sed -i '' 's/^libgnustep-gui_C_FILES =$/libgnustep-gui_C_FILES = gnustep-gui-noxml.c/' \
		"$WORK/src/gnustep-gui-0.31.1/Source/GNUmakefile"
	grep -q gnustep-gui-noxml.c "$WORK/src/gnustep-gui-0.31.1/Source/GNUmakefile"
fi
make -C "$WORK/src/gnustep-gui-0.31.1" -j"$NCPU"
make -C "$WORK/src/gnustep-gui-0.31.1" install >/dev/null

# gnustep-back: the X11 server with cairo graphics (Xlib surfaces, FreeType/fontconfig fonts); no GLX, no XIM.
# context.c's one libXmu call (standard colormaps for PseudoColor visuals) is dropped: no libXmu here. configure
# insists on libXt for the X11 server, which none of back's sources uses: that test is taken out
echo "=== gnustep-back-0.31.0"
[ -f "$WORK/src/gnustep-back-0.31.0/.noxmu" ] || {
	(cd "$WORK/src/gnustep-back-0.31.0" && patch -p1 < "$HERE/x11/gnustep-back-noxmu.patch")
	sed -i '' 's/if test "$ac_cv_lib_Xt_main" = no; then/if false; then/' "$WORK/src/gnustep-back-0.31.0/configure"
	grep -q 'if false; then' "$WORK/src/gnustep-back-0.31.0/configure" || { echo "libXt test not found"; exit 1; }
	touch "$WORK/src/gnustep-back-0.31.0/.noxmu"
}
at gnustep-back-0.31.0 $CROSS --enable-server=x11 --enable-graphics=cairo --disable-glx --disable-xim \
	--x-includes="$OUT$X/include" --x-libraries="$OUT$X/lib"
make -C "$WORK/src/gnustep-back-0.31.0" -j"$NCPU"
make -C "$WORK/src/gnustep-back-0.31.0" install >/dev/null

# GWorkspace, the workspace manager: file viewer, desktop, inspector, recycler and their tools (ddbd, fswatcher
# by polling: no inotify on Darwin). No GWMetadata (it needs sqlite). Its Inspector looks for PDFKit only in the
# GNUstep header folders, so there is no PDF viewer either
# Its subprojects link each other's frameworks as -lFSNode with -L../FSNode/FSNode.framework, the layout of other
# systems; on Darwin the framework's library is FSNode.framework/Versions/Current/FSNode. So the subprojects are
# built in order, each framework getting a libNAME.dylib link in its folder, then installed
at gworkspace-1.1.0 $CROSS
for sub in FSNode DBKit Tools Inspector Operation Recycler GWorkspace; do
	make -C "$WORK/src/gworkspace-1.1.0/$sub" -j"$NCPU"
	for fw in "$WORK/src/gworkspace-1.1.0/$sub"/*.framework; do
		[ -d "$fw" ] || continue
		n=$(basename "$fw" .framework)
		ln -sf "Versions/Current/$n" "$fw/lib$n.dylib"
	done
done
make -C "$WORK/src/gworkspace-1.1.0" install >/dev/null

# gstest (userland/src/gstest.m)
echo "=== gstest"
mkdir -p "$OUT$G/bin"
set -x
# shellcheck disable=SC2046
"$CC" $CFLAGS $(gnustep-config --objc-flags) -c "$HERE/src/gstest.m" -o "$WORK/gstest.o"
# shellcheck disable=SC2046
"$CC" "$WORK/gstest.o" $LDFLAGS $(gnustep-config --gui-libs) -o "$OUT$G/bin/gstest"
set +x
echo "=== install names"

# final install names: no OUTROOT prefix anywhere
# (and no "/./": gnustep-make's absolute install names are LIBRARIES/./libX.dylib)
rename_dylibs "s|^$OUT/|/|; s|/\\./|/|g" "$OUT$G" "$OUT$X"

du -sh "$OUT$G" "$OUT$G"/System/Library/*
find "$OUT$G/System/Library/Libraries" "$OUT$G/System/Library/Bundles" "$OUT$G/System/Library/Frameworks" \
	"$OUT$G/System/Applications" -maxdepth 2 | sort | head -80
otool -L "$OUT$G/System/Applications/GWorkspace.app/GWorkspace"
ls -l "$OUT$G/System/Tools" "$OUT$G/bin"
otool -L "$OUT$G/bin/gstest" "$OUT$G"/System/Library/Libraries/libgnustep-base.dylib \
	"$OUT$G"/System/Library/Libraries/libgnustep-gui.dylib \
	"$OUT$G"/System/Library/Bundles/libgnustep-back-*.bundle/libgnustep-back-*
