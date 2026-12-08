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
   - **Console output ends with rc.** rc is the console's session leader, and when it exits the kernel revokes the
     tty. No background process's output reaches the serial log after that, not even through a freshly opened
     `/dev/console` (fbtest's pointer lines are lost the same way). The boot test therefore sends the mouse reports
     as soon as the log shows `rc: x11 socket`, while rc still runs (`MOUSE_WHEN` in `tools/pi4-qemu-boot.sh`).
     Later phases that check a client's output must do the same, or read it some other way.
   - Diagnostics on the console: Xpi logs its first pointer report and, every minute, its poll and report counts and
     pointer position; xpitest logs a heartbeat. Both are only visible while rc runs. Xpi also has a crash handler
     (signal, pc, lr, frames resolved with `dladdr`) on stderr.
   - CI (`userland-boot`, SD boot): `Xpi: framebuffer 1024x768`, `xpitest: XPITEST-PASS`, `tools/check-xpi.py`
     (10 probes) and `xpitest: pointer at 812 534` (three reports of (100, 50) from the centre, no acceleration).
2. **Clients and Window Maker.** libX11 stack, Window Maker; CI: screendump shows the Window Maker dock tile at its
   fixed position, and a pointer move (injected serial mouse packets) moves the X cursor.
3. **GNUstep.** libffi, gnustep-make/base/gui/back; CI: a test app opens a window with a known title and colour
   at a fixed position; screendump check. Then GWorkspace.
4. **Docs.** README, `docs/hardware-boot-plan.md` phase 3.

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
