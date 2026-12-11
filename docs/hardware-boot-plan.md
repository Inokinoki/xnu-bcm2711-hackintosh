# Plan: from the QEMU boot to a real Raspberry Pi 4

Written 2026-11-13. Status of the userland itself is in [userland-plan.md](userland-plan.md).

## Where it stands

Everything below is verified on QEMU `raspi4b` (2 GiB, one CPU) only. Nothing has run on real hardware.

- **Kernel:** xnu-8796.141.3 boots with patches 0001-0043, a GIC-400 driver, and HFS+ and SD-root support.
- **Loader:** drops EL3/EL2 to EL1, unpacks the kernel, device tree and command line, and sets up the GIC for the
  FIQ timer.
- **Userland:** 92 Mach-O files built in CI, booting to a shell from a RAM disk, with `mount` and friends, the
  bootstrap server, notifyd, DNS and libcommonCrypto.

The realistic target is a Darwin system with a shell on the serial console (and later HDMI text). The macOS GUI is
out of reach: WindowServer and the graphics stack are closed and need a GPU driver.

## Phase 0: preparation that needs no hardware

1. **SD-card image in CI.** Done (userland-boot run 43571146554). `tools/mksdimage.py` builds an MBR card: partition 1
   FAT32 with the firmware files (`start4.elf`, `fixup4.dat`, `bcm2711-rpi-4-b.dtb`), `config.txt`, `kernel8.img` (the
   loader) and `payload.bin`; partition 2 the HFS+ root. `tools/mksdcard.sh` assembles it from the loader and payload
   that `tools/pi4-qemu-boot.sh` leaves behind and downloads the firmware from raspberrypi/firmware. Patch 0046 adds
   the boot-arg `sdpart=N`, which exposes MBR partition N as `sdroot0`. The `boot` job of userland-boot boots that
   layout on QEMU (`SDPART=2`, full userland read-write) and publishes the card as the `pi4-sd-image` artifact. The FAT volume passes
   `fsck.fat`; it has never been read by the Pi firmware.
2. **Payload loading without QEMU's `-device loader`.** `config.txt` has `initramfs payload.bin <PAYLOAD_PA>`, so the
   firmware places the payload where the loader expects it. The address comes from `payload.pa`; on
   hardware the card uses the `MEM=HW` layout (`0x27000000`, below the GPU memory hole; phase 1, item 2). Untested.
3. **Boot the full userland with `rd=sdroot0` in QEMU.** Done (userland-boot run 43499519728): the boot job boots
   the same root from an SD card image after the RAM-disk boot, read-write, through to `USERLAND-SELFTEST-OK`.
   It needed two kernel fixes: patch 0038 enabled the SDHCI signal register (`0x38`) instead of the status register
   (`0x34`), so no command completed; patch 0044 drops the root authentication check, which panicked on any
   non-RAM-disk root. The raw HFS+ volume sits at sector 0 of the card: the driver has no partition table support,
   which item 1 needs (a FAT boot partition in front of the root).
4. **4 GiB layout.** Done, in CI (`boot-4g` job of userland-boot, run 43523629464). Upstream QEMU (checked up to
   11.1.2) fixes `raspi4b` at 2 GiB through its board revision, so the job builds QEMU 10.1.0 with the 4 GiB revision
   (`c03115`, cached; `tools/qemu-4g.Dockerfile` does the same in Docker). With `MEM=4G` (kernel window
   `0x10000000`-`0xec000000`, 3.44 GiB) the kernel first printed nothing: the bootstrap page tables (8 pages) only
   cover a window that ends at or below 3 GiB with 4K pages. Patch 0045 raises them to 20 pages; the full userland
   then boots from the RAM disk to `USERLAND-SELFTEST-OK` with `hw.memsize` 3690987520. Not run: 8 GiB (the RAM above
   4 GiB is a second region, which the single contiguous window does not use) and 4 GiB from the SD card.

## Phase 1: first serial output on hardware (RAM-disk root)

The points where hardware differs from QEMU, in the order they will bite. Items 1 and 2 are unverified assumptions
until tried on a board.

1. **GIC security state (largest unknown).** xnu takes the timer as a FIQ in group 0. The stock firmware stub hands
   over in non-secure EL2, where group 0 is not reachable. Recommended: install our loader as the `armstub=` so it
   starts in EL3, and keep the kernel in secure EL1; that matches the register layout the driver already assumes.
   Fallback: move the timer to the IRQ path in the kernel.
2. **GPU memory hole.** The firmware reserves the top of the first 1 GiB for the VideoCore, and the 2 GiB layout's RAM
   window would overlap it. `MEM=HW` (`tools/pi4-qemu-boot.sh`) is the hardware-safe layout: RAM `0x10000000`-
   `0x27000000` (368 MiB, `hw.memsize` 385875968), payload at `0x27000000`, RAM ends at 688 MiB. It boots the full
   userland on QEMU (local run), and the SD card image from `tools/mksdcard.sh` uses it. Later, read the real
   memory map from the firmware to use more RAM.
3. **Mini UART baud.** The driver assumes a 250 MHz core clock. Set `enable_uart=1` and verify the divisor on the
   wire.
4. **RNG.** Build the loader with `LOADER_CFLAGS=-DUSE_RNG200` instead of the counter seed.
5. **Watchdog and boot-args.** Drop `wdt=-1` once timing is real. Try `cpus=1` first: secondary cores start through the firmware's
   armstub spin table (`0xe0`/`0xe8`/`0xf0` -> loader `_start` -> holding pen), which QEMU does not exercise.

Done when the serial console shows the same `rc:` and `semtest:` lines as the CI boot.

## Phase 2: root on the SD card

- The hardware slot is EMMC2 at `0xfe340000` (`sdbase=` boot-arg), not QEMU's EMMC at `0xfe300000`. Expect clock
  and card-power work through the firmware mailbox.
- Switch the root from the RAM disk to `rd=sdroot0`, then mount read-write and run `fsck_hfs`.

## Phase 3: make it usable

- **HDMI text console:** done on QEMU. The loader asks the firmware for a 1024x768x32 framebuffer over the mailbox
  and passes it in `boot_args.Video`; patch 0047 turns on the kernel's video console and mirrors the serial console
  on it. A screendump of the partitioned SD boot (`SHOT=` in `tools/pi4-qemu-boot.sh`) shows the log and the shell
  prompt; CI keeps it as `build/screen.ppm` in the `qemu-boot-log` artifact. Not tried on hardware: the real
  firmware's framebuffer address and pixel order are assumptions.
- **IOKit framebuffer and serial pointer:** done on QEMU (patches 0048, 0049, `fbtest`); on hardware the PL011 pins
  are the console's, so a serial mouse needs another pin assignment until USB exists.
- **X11 and GNUstep:** done on QEMU ([x11-gnustep-plan.md](x11-gnustep-plan.md)): Xpi on the IOKit framebuffer,
  Window Maker, GNUstep apps (`gstest`, GWorkspace) with boot-arg `x11=1`. On hardware it inherits the framebuffer
  assumptions above and needs a pointer (serial mouse on other pins, or USB); keyboard input is the console tty.
  Under QEMU in CI, gstest's window appears about 20 s after it starts and GWorkspace's viewer about 15 s after
  that; speed on the Pi is unknown.
- **dyld shared cache:** done (`tools/mkdsc.sh`); a card image should ship the cache at
  `/System/Library/dyld/dyld_shared_cache_arm64`.
- **Peripheral interrupts:** confirm the system timer shows 5/5 from hardware, then make the UART interrupt-driven.
- **Missing commands:** `reboot`/`halt` (needs the watchdog reset), `login`/`getty`, `hostinfo`, `arch`.
- **SMP:** done on QEMU (4 cores, patch 0051, IPIs as GIC SGI 0). Open: SPIs routed to CPU 0 only (planned with
  USB and Ethernet, phase 4), no CPU idle power-down or halt, and the armstub spin-table path on hardware.

## Phase 4: larger drivers (each its own project)

- Ethernet (GENET), which would put the DNS resolver to real use.
- USB, which on the Pi 4 means PCIe plus the VL805 xHCI controller.
- SPI routing to cores 1-3, together with USB and Ethernet (today only the system timer is an SPI, so there is
  little to gain before them). `BCM2711GIC` writes every `GICD_ITARGETSR` byte as CPU 0. Plan:
  - one target core per line (not the 1-of-N `0x0f` mask, which interrupts every core and can run an edge handler
    on two cores at once), chosen by round robin, an ADT `interrupt-affinity` property or a boot-arg;
  - only cores whose GIC CPU interface is up (`initCPU`), with a rebalance pass once the last core is done
    (`cpuDone`), since lines registered at boot predate the secondaries; byte writes to `ITARGETSR`;
  - in `handleInterrupt`, a full barrier between setting `interruptActive` and reading `interruptDisabledSoft`
    (the other half of `IOInterruptController::disableInterrupt`'s handshake);
  - audit drivers for state shared between interrupt and thread context that relied on interrupts being off;
  - per-core interrupt counts per line, and a CI check that a line routed to CPU 2 is counted there.
  Separate small fix: the `BCM2837Pointer` event ring is read without an acquire barrier and is not safe for two
  readers at once.
- 4 GiB and 8 GiB memory layouts.

## Hardware needed

A Pi 4, a 3.3 V USB serial adapter on GPIO 14/15, and an SD card. Phases 1-3 can be done with those alone.
