# Plan: X11 and GNUstep on the BCM2711 userland

Goal: an X server that draws on the IOKit framebuffer (`BCM2837Framebuffer`, patch 0048) and takes input from the
serial pointer (`BCM2837Pointer`, patch 0049) and the console tty, with Window Maker and GNUstep applications on
top. Verified the way `fbtest` is: a QEMU screendump in CI.

Apple's own window system cannot run here (arm64e only, needs pointer authentication, which the Cortex-A72 lacks,
plus Apple's GPU and display kexts), so everything above the kernel is open source, built as plain arm64 for the
Cortex-A72 like the rest of the userland.

## Stack

| Layer | Component | Notes |
|---|---|---|
| X server | xorg-server, Xvfb DDX only, patched ("Xpi") | screen memory = the mapped IOKit framebuffer; input from the pointer user client and the tty |
| Server deps | pixman, xorgproto, xtrans, libXau, libXdmcp, libXfont2, libfontenc, freetype, libxkbfile, xkbcomp, xkeyboard-config | `-Dsha1=CommonCrypto` (our BearSSL-backed libcommonCrypto) |
| Client libs | libxcb (+ xcb-proto), libX11, libXext, libXrender, libXfixes, libXrandr, libXinerama, libXft, libXmu, libXpm | |
| Fonts | fontconfig, expat, DejaVu TTF | |
| Window manager | Window Maker (WINGs, wraster with libpng/libjpeg) | NeXT look, the usual companion of GNUstep |
| ObjC runtime | libobjc2 *or* Apple objc4 (decided in phase 0) | see risks |
| GNUstep | libffi, gnustep-make, gnustep-base, gnustep-gui, gnustep-back (cairo) | cairo + pixman + freetype + fontconfig |
| Apps | a small test app (window, button, text), then GWorkspace / Ink | |

## Why a patched Xvfb rather than a new DDX

Xvfb already keeps the whole screen in one memory block (`fb` layer) and has no hardware code. The patch:
- `InitOutput`: open `BCM2837Framebuffer` with iokit-lite, read width/height/rowBytes/depth, map it, use it as
  the screen pixmap (24-bit depth, 32 bpp, stride = rowBytes), turn the kernel console mirror off; back on in
  `AbortDDX`/`ddxGiveUp` so a crash leaves a readable screen.
- `InitInput`: a pointer device fed by the `BCM2837Pointer` external method (polled from a timer, it has no fd),
  and a keyboard device fed by the tty in raw mode (bytes -> keysyms via a small table, XKB default "us" map).

Fallback if mapping the framebuffer as the screen fails: stock Xvfb plus a copier process that uses XDamage to copy
dirty rectangles into the framebuffer and XTEST to inject input.

## Build

- New workflow `userland-x11.yml` on `macos-15`, after `userland-arm64` (needs its root for the link gate).
  Tarballs pinned by URL and sha256 in `userland/x11/sources.txt`, built in dependency order by
  `userland/x11/build.sh` (meson/cmake/autotools, `CC` with `-target arm64-apple-macos13.0 -mcpu=cortex-a72`),
  installed under `/usr/X11` and `/usr/GNUstep` in a separate root.
- The runner is arm64 macOS, so configure tests that run programs work; nothing may link against an SDK library our
  root does not have (CoreFoundation, Foundation, libiconv, libxml2 ...): `tools/macho_undef.py` and
  `tools/check-arm64-plain.sh` gate the merged root, as for the base userland.
- Artifact `userland-x11-root`; `userland-boot` merges it into the partitioned SD image only (the RAM disk boot stays
  small).

## Phases

0. **Runtime spike: done, libobjc2 works.** libobjc2 v2.3 for `arm64-apple-macos13.0`
   (`userland/x11/build-libobjc2.sh`, workflow `userland-x11`, installed in `/usr/GNUstep`); `objctest` passes on
   QEMU with 4 cores: message sends, super, categories, protocols, classes made at run time, block IMPs (trampolines
   mapped executable at run time), associated objects, weak references, `@synchronized` from four threads,
   `@try`/`@catch`/`@finally`. What it took:
   - **gnustep-1.9 ABI** everywhere, the runtime's own sources included: gnustep-2.0 finds its metadata through
     ELF/COFF section bounds, which Mach-O does not have.
   - **`userland/x11/objc-cc`**: clang's GNU runtime code generation puts selector names in COMDATs, which the Mach-O
     backend refuses; the wrapper compiles Objective-C to IR, drops the COMDATs (the strings stay linkonce_odr, weak
     definitions on Mach-O) and compiles the IR. Every GNUstep Objective-C compile must go through it.
   - **Patch** (`userland/x11/libobjc2-darwin.patch`): `@PAGE`/`@PAGEOFF` relocations in the aarch64
     `objc_msgSend`; the blocks runtime is libSystem's (Apple's libclosure has `_Block_use_RR2`).
   - **`NO_OBJCXX`**: libobjc2's probe of the C++ exception class (a C++ exception thrown through a trampoline whose
     personality is renamed in generated assembly) is not caught on Mach-O, although plain C++ exceptions work
     (`cxxtest`). Objective-C and C++ exceptions therefore do not interoperate; GNUstep does not need that.
   - **Base userland:** `__gcc_personality_v0` and `__clear_cache` added to `libcompiler_rt` (from compiler-rt).
   - Code that uses its own root class must set `_objc_weak_load` for weak references; gnustep-base's NSObject does.
   - Constant strings need `-fno-constant-cfstrings` (Darwin defaults to CFString constants).
1. **X server: done, Xpi draws on the framebuffer and takes the serial pointer.** xorg-server 21.1.15's Xvfb with
   `userland/x11/xorg-server-xpi.patch` (`hw/vfb/xpi.c`, built with `-DXPI`), its libraries and keymaps from
   `userland/x11/build-x11.sh`. The SD boot with `x11=1` starts `Xpi :0` from `/etc/rc`, then `xpitest`
   (`userland/src/xpitest.c`), which paints the root teal and maps an orange window at (100, 100). Three serial
   mouse reports move the pointer to (812, 534). CI checks the serial lines and the screendump
   (`tools/check-xpi.py`). What it took:
   - **`__sincos_stret` / `__sincosf_stret`** in libm (`userland/src/libm_extra.c`): clang on Darwin turns `sin`
     and `cos` of the same value into one call to them.
   - **`-Dlisten_local=true`**: Darwin has no abstract sockets, so xtrans's "unix" transport is only an alias.
     "local" is the real `/tmp/.X11-unix` listener; without it the server had "no listening sockets".
     `XTRANSDEBUG=1` stays on, so listener errors say why.
   - **Kernel patch 0052**: under QEMU's 2 GiB and 4 GiB layouts the firmware framebuffer lies inside the RAM the
     kernel manages. The VM handed its pages out, so other memory overwrote the screen and Xpi died. `pmap_is_bad_ram`
     now covers the framebuffer: the pages stay in `vm_pages`, which cannot have holes, but never reach a free list.
   - **`setsid`** in Xpi and xpitest: started with `&` by `/etc/rc`, they were in its process group. When rc exited,
     that group got SIGHUP. For the X server that means a reset, which closed the framebuffer and turned the console
     mirror back on.
   - **Console output and the end of rc.** rc is the console's session leader; when it exits the kernel revokes
     the tty, and output a background process writes to the stdout or stderr it inherited from rc is lost
     (fbtest's pointer lines too). Lines written to a freshly opened `/dev/console` do arrive. In phase 2's boots,
     Xpi's and xpitest's heartbeats keep coming after rc ends; in one phase 1 diagnostic boot they stopped instead,
     and that was not explained. The boot test sends the mouse reports while rc still runs and rc waits for them
     (`MOUSE_WHEN` in `tools/pi4-qemu-boot.sh`, `/tmp/xpitest.moved`); later phases that check a client's output
     should do the same.
   - Diagnostics on the console (`/dev/console`): Xpi logs its first pointer report and, every minute, its poll and
     report counts and pointer position; xpitest logs a heartbeat with the pointer position. Xpi also has a crash
     handler (signal, pc, lr, frames resolved with `dladdr`) on stderr.
   - The kernel prints `IOMemoryDescriptor physical with managed page 0x3c100000` and a backtrace when Xpi maps the
     framebuffer on the 2 GiB layout: those pages are in `vm_pages` since 0052. It is a warning; the mapping works.
   - The X cursor does not show in phase 1: the server keeps the root cursor hidden (`CursorVisible`) until a
     client sets a cursor on a window; Window Maker does (phase 2).
2. **Window Maker: done.** Window Maker 0.96.0 manages Xpi's screen: workspace background (set by `wmsetbg`), the
   Clip with its workspace name in DejaVu Sans through Xft, the Dock tile with the Window Maker logo (TIFF), the
   root cursor, which follows the serial mouse. Built by `userland/x11/build-x11.sh` with libXext, libXrender,
   freetype (no zlib/bzip2/PNG/HarfBuzz/Brotli), expat, fontconfig (fonts from `/usr/X11/share/fonts` only),
   libXft, libtiff (deflate through our libz) and five DejaVu TTFs. Window Maker has TIFF only (no PNG, JPEG, GIF,
   WebP, XPM), no MIT-SHM, no Pango; its switch panel's PNG images therefore do not load (a warning). What it took:
   - **Configure paths**: Window Maker's TIFF and XShape tests ignore `--with-incs-from`, so the X root goes into
     `CPPFLAGS`/`LDFLAGS`; `util/` needs the build tree's generated `WINGs/WINGsP.h` (out-of-tree build bug).
   - **`/usr/X11/bin/setsid`** (`userland/src/setsid.c`): Window Maker takes SIGHUP as "exit", so rc starts it in
     a session of its own, with `HOME=/tmp/wm` and the global `WindowMaker` defaults copied there, which keeps it
     from running `wmaker.inst`.
   - xpitest waits for `_NET_SUPPORTING_WM_CHECK` (about 9 s after the X socket on QEMU) and no longer paints the
     root.
   - The SD boot with `x11=1` runs 900 s (screendump at 840 s).
   - CI (`userland-boot`, SD boot): `Xpi: framebuffer 1024x768`, `xpitest: window manager after`,
     `xpitest: XPITEST-PASS`, `xpitest: pointer at 812 534` (three reports of (100, 50) from the centre, no
     acceleration) and `tools/check-xpi.py`: background, Dock tile gradient, orange window (13 probes), and the
     black-and-white cursor at (812, 534) with nothing left at the centre.
3. **GNUstep: done (test app and GWorkspace).** gnustep-make 2.9.2, gnustep-base 1.30.0, gnustep-gui
   0.31.1 and gnustep-back 0.31.0 (X11 server, cairo graphics) with libffi 3.4.8, built by
   `userland/x11/build-gnustep.sh` into `/usr/GNUstep` (GNUstep's own layout: `System/Library/Libraries`,
   `System/Tools`, `System/Library/Bundles`); cairo 1.18.2 (Xlib/Xrender, FreeType, fontconfig, PDF/PS through our
   libz) comes from `build-x11.sh`. `gstest` (`userland/src/gstest.m`) opens a titled window "GSTEST" whose
   400x300 content is rgb(32, 160, 96), with a label and a button; Window Maker decorates it. The SD boot with
   `x11=1` starts it from `/etc/rc` after Window Maker and xpitest; it reports its window about 16 s later. What it
   took:
   - **Darwin's variadic convention.** libobjc2's `IMP` is `id (*)(id, SEL, ...)`, and GNUstep calls IMPs
     directly with arguments everywhere (`(*autorelease_imp)(autorelease_class, autorelease_sel, self)`). Darwin
     arm64 passes variadic arguments on the stack, while the method reads registers: Foundation crashed at once
     (`+[NSAutoreleasePool addObject:]` got a junk pointer, found when the pool was emptied). The Darwin patch makes
     `IMP` unprototyped (`id (*)()`) for C and Objective-C on Darwin arm64: such calls use the fixed-argument
     convention, with the default promotions (`float` arguments become `double`; GNUstep's `CGFloat` is `double`).
     C++ keeps the variadic type (libobjc2's one such call is cast).
   - **Cross-mode configures.** Test programs could not run on the runner (our libraries are not installed there),
     so every configure runs with `--host` != `--build`; gnustep-base's answers are in
     `userland/x11/gnustep-base-cross.config`. Library combo `ng-gnu-gnu` with `--with-runtime-abi=gnustep-1.9`.
     No iconv, ICU, libxml2, TLS, zeroconf, libdispatch, curl in base (the SDK has some, which configure would
     otherwise pick); TIFF only in gui (no PNG/JPEG/GIF/CUPS/sound).
   - **Building into a root the runner does not have.** gnustep-make is installed with `DESTDIR`; the rest builds
     against a copy of `GNUstep.conf` with every path moved into the output root, with absolute install names there
     (libobjc2, libffi and the X libraries are renamed into it first), all stripped at the end. gnustep-make's
     `plmerge` (bundle Info plists) is `userland/x11/plmerge-host` on the runner: ours crashes there, where Apple's
     Objective-C runtime is loaded next to libobjc2. The X root is cached in CI by its inputs.
   - **`objc-cc`** now also compiles without `-o` and compiles-and-links in one command (configure tests).
   - **libobjc2:** block classes are cleared before they become NSObject subclasses (their storage is
     libclosure's, not ours); `OBJC_CHECK_AUTORELEASE=1` (debugging) reads each autoreleased object's class at
     once, so a non-object crashes where it is autoreleased.
   - **Symbols our root lacked:** `__exp10`/`__exp10f` in libm (clang turns `pow(10, x)` into them);
     `__udivti3` for cairo, linked from the toolchain's builtins archive (its copy is a private external, so
     libcompiler_rt cannot export it); gnustep-gui's NSXMLElement class reference (XIB/storyboard loaders, no NSXML
     without libxml2) is defined by `userland/x11/gnustep-gui-noxml.c`.
   - Smaller ones: `OS_OBJECT_USE_OBJC=0` (Foundation.h includes the SDK's dispatch.h); gnustep-back's libXmu
     call (PseudoColor standard colormaps) dropped and its libXt test removed (unused); cairo's `FT_Color`
     declaration for COLR v1 without PNG (`cairo-ft-color.patch`); `GNUSTEP_INSTALLATION_DOMAIN=SYSTEM` for the
     build as well as the install; no `/./` in install names; cairo-trace dropped; GNUstep bundle executables
     re-signed as copies outside the bundle.
   - `gstest` reports a crash on the console (signal, registers, frames as image+offset), which is how the IMP
     problem was found; it also opens the backend bundle itself first, so a load failure prints `dlerror`.
   - The boot test now takes the screendump 15 s after `/etc/rc` ends and stops QEMU (`SHOT_WHEN`, `SHOT_QUIT` in
     `tools/pi4-qemu-boot.sh`; at 1750 s at the latest). CI checks `gstest: GSTEST-PASS window "GSTEST"` and
     `tools/check-xpi.py --gstest`: the 400x300 green rectangle (anywhere) with Window Maker's title bar above it.
   - **GWorkspace 1.1.0** (the workspace manager) is built by the same script into
     `/usr/GNUstep/System/Applications/GWorkspace.app`, with its frameworks (FSNode, DBKit, Inspector, Operation)
     and helpers (fswatcher, ddbd, Recycler). `/etc/rc` starts it after gstest with `-no_desktop YES` and the file
     viewer's geometry set to the screen's free upper right, then `xwait "File Viewer"` reports where the viewer
     is drawn. The viewer shows `/` with the host icon and the directory browser; gdnc, gpbs, fswatcher and ddbd
     start on their own. What it took:
     - its subprojects built in dependency order, each framework given a `libNAME.dylib` link (the apps link
       `-lFSNode` from the framework folder, and gnustep-make names a Darwin framework's library without the
       `lib` prefix);
     - `pl2link` (applications' `.desktop` files) is `plmerge-host` too, for the same reason as `plmerge`;
     - `xwait` (`userland/src/xwait.c`) compares the bytes of `WM_NAME`/`_NET_WM_NAME`: GNUstep sets the title as
       `UTF8_STRING`, which `XFetchName` does not return;
     - the X root travels between workflows as a tar: an artifact's zip turned every library symlink into a copy
       (89 MiB), and the RAM disk (291 MiB) outgrew the loader's 256 MiB payload window, so RAM-disk boots stopped
       in the loader's segment copy.
   - CI checks the `xwait: window "File Viewer" at X Y WxH` line and `check-xpi.py --window X,Y,W,H`: the
     rectangle is in the free area and drawn (neither background nor gstest's green). GNUstep's main menus sit
     at the top left, over two of the earlier probes, which moved out of their way.
4. **Docs: done.** README (status and how to boot it) and `docs/hardware-boot-plan.md` phase 3.

## Risks

- **Objective-C runtime on Darwin without Apple's.** libobjc2's CI covers Linux, FreeBSD and Windows, not
  Mach-O; gnustep-base against Apple's runtime has a poor history. Phase 0 exists for this.
- **Kernel features the X stack uses that nothing has exercised yet:** SysV shared memory (MIT-SHM; can be turned
  off), `select`/`poll` on many fds, Unix sockets under `/tmp/.X11-unix`, `setitimer`.
- **Input.** On QEMU the pointer is the PL011 serial mouse and the keyboard is the console tty; on hardware both are
  stopgaps until USB.
- **Speed.** Software rendering only, at 1024x768x32 on QEMU's emulated A72; fine for a test, slow for real use.
- **Size.** X plus GNUstep is roughly 100-200 MB, so SD image only.
- **Build time.** Several CI iterations per phase; each X/GNUstep rebuild is separate from the base userland build.
