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

0. **Runtime spike.** Build libobjc2 for `arm64-apple-macos13.0` (gnustep-1.9 ABI, which registers classes from
   constructors and so does not depend on ELF sections; its aarch64 `objc_msgSend` assembly needs Mach-O symbol
   names) and run a Hello-NSObject on QEMU. If that stalls, try Apple's open-source objc4 with gnustep-base's
   Apple-runtime path. Decides the runtime before anything depends on it.
1. **X server.** Server deps, Xpi patch, xkbcomp + keymaps, fonts. CI: boot with `x11=1`, `Xpi` draws its root
   weave and an `xsetroot -solid` colour; screendump check.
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
