#!/bin/sh
# The X server for the BCM2711 userland: X libraries, xkbcomp and keymaps, and Xpi (Xvfb patched to draw on the
# IOKit framebuffer, userland/x11/xorg-server-xpi.patch), plus the xpitest client (phase 1 of
# docs/x11-gnustep-plan.md); Xext, Xrender, freetype, fontconfig, Xft, libtiff, DejaVu fonts and Window Maker
# (phase 2); cairo (phase 3, for GNUstep). Plain arm64 for the Cortex-A72 against our libSystem, installed under /usr/X11. macOS with Xcode,
# meson, ninja, pkgconf and gperf.
#
#   userland/x11/build-x11.sh WORKDIR OUTROOT
#
# Sources are the tarballs in userland/x11/sources.txt (sha256 checked). Each package is installed into OUTROOT
# with DESTDIR; the build looks for them through copies of their .pc files with /usr/X11 pointing into OUTROOT
# (WORKDIR/pc, the only pkg-config search path, so nothing from Homebrew is picked up). Libtool archives are
# removed after each install, since they name /usr/X11 paths.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "${1:?usage: $0 WORKDIR OUTROOT}" "${2:?usage: $0 WORKDIR OUTROOT}"
WORK=$(cd "$1" && pwd)
OUT=$(cd "$2" && pwd)
X=/usr/X11
SDK=${SDK:-$(xcrun --sdk macosx --show-sdk-path)}

# libX11's locale files go through sed with LC_CTYPE=C, which a UTF-8 LC_ALL (the runner's) overrides
export LC_ALL=C
export MACOSX_DEPLOYMENT_TARGET=13.0
export CC=clang CXX=clang++
export CFLAGS="-mcpu=cortex-a72 -O2 -g"
export CXXFLAGS="$CFLAGS"
export LDFLAGS="-Wl,-headerpad_max_install_names"
export PKG_CONFIG_LIBDIR="$WORK/pc:$WORK/host/share/pkgconfig:$WORK/host/lib/pkgconfig"
unset PKG_CONFIG_PATH
mkdir -p "$WORK/src" "$WORK/build" "$WORK/pc" "$WORK/tarballs"

# fetch and unpack every source
grep -v '^#' "$HERE/x11/sources.txt" | while read -r name url sum; do
	[ -n "$name" ] || continue
	t="$WORK/tarballs/${url##*/}"
	# --retry-all-errors: download.osgeo.org (libtiff) answers 500 now and then
	[ -f "$t" ] || curl -fsSL --retry 6 --retry-delay 10 --retry-all-errors -o "$t" "$url" || { echo "download failed: $url"; exit 1; }
	echo "$sum  $t" | shasum -a 256 -c - >/dev/null || { echo "sha256 mismatch: $t"; exit 1; }
	[ -d "$WORK/src/$name" ] || tar -xf "$t" -C "$WORK/src"
done

# .pc files of everything installed so far, with /usr/X11 pointing into OUTROOT
sync_pc() {
	for f in "$OUT$X"/lib/pkgconfig/*.pc "$OUT$X"/share/pkgconfig/*.pc; do
		[ -f "$f" ] || continue
		sed "s|$X|$OUT$X|g" "$f" > "$WORK/pc/${f##*/}"
	done
	find "$OUT$X" -name '*.la' -delete
}

# autotools package: NAME [configure options]
at() {
	name=$1
	shift
	echo "=== $name"
	mkdir -p "$WORK/build/$name"
	(cd "$WORK/build/$name" && "$WORK/src/$name/configure" --prefix=$X --disable-static --enable-shared \
		--disable-silent-rules "$@" >configure.out 2>&1) || {
		tail -30 "$WORK/build/$name/configure.out"
		echo "--- config.log, the last failed tests:"
		grep -n -B12 "^configure:[0-9]*: result: no\|error:" "$WORK/build/$name/config.log" | tail -80
		exit 1
	}
	make -C "$WORK/build/$name" -j"$(sysctl -n hw.ncpu)"
	make -C "$WORK/build/$name" install DESTDIR="$OUT" >/dev/null
	sync_pc
}

# meson package: NAME [meson options]
ms() {
	name=$1
	shift
	echo "=== $name"
	meson setup "$WORK/build/$name" "$WORK/src/$name" --prefix=$X --libdir=lib --buildtype=release \
		-Ddefault_library=shared --wrap-mode=nodownload "$@"
	meson compile -C "$WORK/build/$name"
	DESTDIR="$OUT" meson install -C "$WORK/build/$name" --no-rebuild
	sync_pc
}

ms xorgproto-2024.1 -Dlegacy=false
# xcb-proto is only needed to build libxcb (protocol XML and its Python generator): a host install
echo "=== xcb-proto-1.17.0"
mkdir -p "$WORK/build/xcb-proto"
(cd "$WORK/build/xcb-proto" && "$WORK/src/xcb-proto-1.17.0/configure" --prefix="$WORK/host" >/dev/null && make install >/dev/null)
at libXau-1.0.12
at xtrans-1.5.2 --disable-docs
at libxcb-1.17.0 --disable-devel-docs --without-doxygen
at libX11-1.8.10 --disable-specs --without-xmlto --without-fop --without-launchd --disable-xf86bigfont
ms libxkbfile-1.1.3
at xkbcomp-1.4.7 --with-xkb-config-root=$X/share/X11/xkb
ms xkeyboard-config-2.43 -Dnls=false -Dxkb-base=$X/share/X11/xkb
ms pixman-0.44.2 -Dtests=disabled -Ddemos=disabled -Dgtk=disabled -Dlibpng=disabled -Dopenmp=disabled
at libfontenc-1.1.8
# built-in fonts only (fixed and cursor, compiled into the library): clients draw text with Xft, not core fonts
at libXfont2-2.0.7 --disable-devel-docs --disable-freetype --disable-fc --without-bzip2

# the IOKit client calls Xpi uses (userland/src/iokit-lite), with MIG stubs from the device.defs of our xnu
echo "=== iokit-lite"
[ -d "$WORK/apple/xnu" ] || python3 -I "$HERE/fetch-sources.py" "$WORK/apple" xnu
mkdir -p "$WORK/iokit"
(cd "$WORK/iokit" && xcrun mig -arch arm64 -isysroot "$SDK" -DIOKIT=1 -I"$WORK/apple/xnu/osfmk" \
	-user iokitmig.c -header iokitmig.h -server /dev/null -sheader /dev/null "$WORK/apple/xnu/osfmk/device/device.defs")
for f in "$HERE/src/iokit-lite/iokit_lite.c" "$WORK/iokit/iokitmig.c"; do
	clang -target arm64-apple-macos13.0 $CFLAGS -I"$WORK/iokit" -I"$HERE/src/iokit-lite" -c "$f" \
		-o "$WORK/iokit/$(basename "$f" .c).o"
done
rm -f "$WORK/iokit/libiokit-lite.a"
ar rcs "$WORK/iokit/libiokit-lite.a" "$WORK/iokit/iokit_lite.o" "$WORK/iokit/iokitmig.o"

if [ ! -f "$WORK/src/xorg-server-21.1.15/hw/vfb/xpi.c" ]; then
	(cd "$WORK/src/xorg-server-21.1.15" && patch -p1 < "$HERE/x11/xorg-server-xpi.patch")
fi
# Xvfb and Xpi only; no GLX, DRI, MIT-SHM (SysV shared memory is untested here), XDMCP or input thread; fonts are
# the built-in ones; compiled keymaps go to /tmp. Listening: without abstract sockets (Darwin) xtrans's "unix" is
# an alias and "local" is the /tmp/.X11-unix socket, so listen_local must be on. XTRANSDEBUG=1: listener errors
(export CFLAGS="$CFLAGS -DXTRANSDEBUG=1"
ms xorg-server-21.1.15 \
	-Dxorg=false -Dxephyr=false -Dxnest=false -Dxwin=false -Dxquartz=false -Dxvfb=true \
	-Dglx=false -Dglamor=false -Ddri1=false -Ddri2=false -Ddri3=false -Ddrm=false \
	-Dmitshm=false -Dxdmcp=false -Dxdm-auth-1=false -Dsecure-rpc=false -Dinput_thread=false \
	-Dxselinux=false -Dxcsecurity=false -Ddga=false -Dxvmc=false -Dudev=false -Dudev_kms=false \
	-Dhal=false -Dsystemd_logind=false -Dlibunwind=false -Ddtrace=false \
	-Ddocs=false -Ddevel-docs=false -Ddocs-pdf=false \
	-Dsha1=CommonCrypto -Dlisten_tcp=false -Dlisten_local=true -Dlisten_unix=true \
	-Ddefault_font_path=built-ins \
	-Dxkb_dir=$X/share/X11/xkb -Dxkb_bin_dir=$X/bin -Dxkb_output_dir=/tmp \
	-Dxpi_iokit="$WORK/iokit/libiokit-lite.a" -Dxpi_iokit_include="$HERE/src/iokit-lite")

# phase 2: client libraries, Xft with fontconfig and freetype, DejaVu fonts, Window Maker
at libXext-1.3.6 --disable-specs --without-xmlto --without-fop
at libXrender-0.9.12
# no compressed fonts, no colour bitmaps, no hinting help from HarfBuzz: none of their libraries is in our root
ms freetype-2.13.3 -Dzlib=none -Dbzip2=disabled -Dpng=disabled -Dharfbuzz=disabled -Dbrotli=disabled \
	-Dtests=disabled
at expat-2.6.4 --without-xmlwf --without-examples --without-tests --without-docbook
# fonts from /usr/X11/share/fonts only (not the macOS font folders, which this root does not have)
ms fontconfig-2.15.0 -Ddoc=disabled -Dnls=disabled -Dtests=disabled -Dtools=enabled -Dcache-build=disabled \
	-Ddefault-fonts-dirs=$X/share/fonts -Dadditional-fonts-dirs=no
at libXft-2.3.8
# TIFF: Window Maker's own icons are TIFF (and gnustep-gui needs libtiff in phase 3); deflate through our libz
at tiff-4.7.0 --disable-tools --disable-tests --disable-contrib --disable-docs --disable-cxx --disable-jpeg \
	--disable-old-jpeg --disable-jbig --disable-lerc --disable-lzma --disable-zstd --disable-webp --disable-libdeflate
echo "=== dejavu-fonts-ttf-2.37"
mkdir -p "$OUT$X/share/fonts/TTF"
for f in DejaVuSans DejaVuSans-Bold DejaVuSansMono DejaVuSansMono-Bold DejaVuSerif; do
	cp "$WORK/src/dejavu-fonts-ttf-2.37/ttf/$f.ttf" "$OUT$X/share/fonts/TTF/"
done
# Window Maker with TIFF only; no MIT-SHM (the server has none), no Pango, no libbsd. Its header tests (TIFF,
# XShape) do not use --with-incs-from, so the paths go into CPPFLAGS and LDFLAGS as well. util/ looks for the
# generated WINGs/WINGsP.h in the source tree only: the build tree's WINGs is added for it
at WindowMaker-0.96.0 --x-includes="$OUT$X/include" --x-libraries="$OUT$X/lib" \
	CPPFLAGS="-I$OUT$X/include -I$OUT$X/include/freetype2 -I$WORK/build/WindowMaker-0.96.0/WINGs" \
	LDFLAGS="$LDFLAGS -L$OUT$X/lib" \
	--with-incs-from="-I$OUT$X/include -I$OUT$X/include/freetype2" --with-libs-from="-L$OUT$X/lib" \
	--disable-png --disable-jpeg --disable-gif --disable-webp --disable-magick --disable-xpm --disable-pango \
	--disable-shm --without-libbsd --enable-tiff

# phase 3: cairo for gnustep-back (userland/x11/build-gnustep.sh), image and Xlib/Xrender surfaces with FreeType
# and fontconfig fonts, PDF and PostScript surfaces (gnustep-back has printing contexts on them; zlib is our libz).
# No Quartz (CoreGraphics is not in our root), no XCB surface, no PNG (no SVG glyphs or PNG surfaces).
# cairo-ft-color.patch: cairo declares FT_Color only with SVG glyphs (PNG), but uses it for COLR v1 glyphs too
if [ ! -f "$WORK/src/cairo-1.18.2/.ftcolor" ]; then
	(cd "$WORK/src/cairo-1.18.2" && patch -p1 < "$HERE/x11/cairo-ft-color.patch")
	touch "$WORK/src/cairo-1.18.2/.ftcolor"
fi
# 128-bit division (__udivti3): linked from the toolchain's builtins archive, ahead of libSystem; our
# libcompiler_rt does not export it (the archive has it as a private external)
(export LDFLAGS="$LDFLAGS $(xcrun clang -print-resource-dir)/lib/darwin/libclang_rt.osx.a"
ms cairo-1.18.2 -Dquartz=disabled -Dxlib=enabled -Dxcb=disabled -Dxlib-xcb=disabled -Dpng=disabled \
	-Dzlib=enabled -Dfontconfig=enabled -Dfreetype=enabled -Dtee=disabled -Dglib=disabled -Dspectre=disabled \
	-Dsymbol-lookup=disabled -Dtests=disabled -Dgtk2-utils=disabled -Ddwrite=disabled -Dgtk_doc=false)
# cairo-trace (an LD_PRELOAD-style tracer: lib/cairo/libcairo-trace.dylib and its launcher) is not wanted here
rm -rf "$OUT$X/lib/cairo" "$OUT$X/bin/cairo-trace"

# test client, and setsid (for starting X programs from /etc/rc outside its process group)
clang -target arm64-apple-macos13.0 $CFLAGS -I"$OUT$X/include" "$HERE/src/xpitest.c" -L"$OUT$X/lib" -lX11 \
	-o "$OUT$X/bin/xpitest"
clang -target arm64-apple-macos13.0 $CFLAGS "$HERE/src/setsid.c" -o "$OUT$X/bin/setsid"
# xwait: waits for a window by name and reports where it is (the boot test's GNUstep checks)
clang -target arm64-apple-macos13.0 $CFLAGS -I"$OUT$X/include" "$HERE/src/xwait.c" -L"$OUT$X/lib" -lX11 \
	-o "$OUT$X/bin/xwait"

# meson gives its libraries @rpath install names: point them, and references to them, at /usr/X11/lib
for f in $(find "$OUT$X/lib" "$OUT$X/bin" -type f); do
	file "$f" | grep -q Mach-O || continue
	changed=
	id=$(otool -D "$f" | sed -n 2p)
	case "$id" in
	@rpath/*) install_name_tool -id "$X/lib/${id#@rpath/}" "$f"; changed=1 ;;
	esac
	for dep in $(otool -L "$f" | sed 1d | awk '{print $1}' | grep '^@rpath/' || true); do
		install_name_tool -change "$dep" "$X/lib/${dep#@rpath/}" "$f"
		changed=1
	done
	for rp in $(otool -l "$f" | awk '/cmd LC_RPATH/{getline; getline; print $2}'); do
		install_name_tool -delete_rpath "$rp" "$f"
		changed=1
	done
	[ -z "$changed" ] || codesign -f -s - "$f" 2>/dev/null
done

du -sh "$OUT$X" "$OUT$X"/*
ls -l "$OUT$X/bin"
otool -L "$OUT$X/bin/Xpi" "$OUT$X/bin/xpitest" "$OUT$X/bin/xkbcomp" "$OUT$X/bin/wmaker" "$OUT$X/bin/wmsetbg"
