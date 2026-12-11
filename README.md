# XNU on Raspberry Pi 4 (BCM2711)

Fork of [xnu-bcm2837-hackintosh](https://github.com/Inokinoki/xnu-bcm2837-hackintosh) (Raspberry Pi 3) retargeted
at the Raspberry Pi 4: Cortex-A72, the BCM2711 peripheral map at `0xFE000000`, and up to 4 GiB of RAM.

## Status

Fork point: upstream `rootfs-ramdisk` (xnu-8796.141.3, HFS+ RAM disk root, SD root driver). What has been checked here:

- **Loader + packing on QEMU `raspi4b`: works.** `tools/pi4-selftest.sh` boots the loader with a stand-in kernel
  (`tools/pi-selftest.S`) and sees the loader banner, correct `boot_args`, the command line, a write/read at the top
  of the kernel's RAM window and `SELFTEST PASS` on the mini UART (checked with `-m 2G`).
- **The BCM2711 kernel builds and boots on `raspi4b -cpu cortex-a72 -m 2G`** (CI run 40585557050, kernel
  `kernel.development.bcm2837`, patches 0001-0039): VM, zones, IOKit, the platform expert and the boot CPU come up
  (`BCM2837 CPU: boot CPU 0 registered`), the same point the Pi 3 port reaches. Checked twice with the default
  layout (kernel gets ~1.5 GiB).
- **Userspace runs on `raspi4b -m 2G`**: with an HFS+ RAM disk root (`rd=md0`) the kernel mounts it, execs the test
  PID 1 and it prints `*** BCM2711 userspace: init running as PID 1 ***` then `still alive` every second
  (loader with the GIC setup below, 150 s run). The root needs a `dev/` directory, or `devfs_kernel_mount` fails (errno 2)
  and PID 1 cannot open `/dev/console`.
- **Timer interrupts: the loader sets up the GIC-400.** On `raspi4b` the architected timer is a GIC PPI, not a BCM2836
  local-controller interrupt as on the Pi 3, and xnu takes its timer as a FIQ (its IRQ handler pointer is NULL). Without
  the setup the kernel booted but stalled after `boot CPU 0 registered`. `loader/main.c` `gic_init()` puts the timer PPIs
  in group 0 and enables FIQ signalling.
- **GIC-400 driver (patch 0040, `BCM2711GIC`)**: an `IOInterruptController` that takes over from the loader: SGIs/SPIs in group 1
  arrive as IRQs, the driver acknowledges (IAR, `GICC_CTLR.AckCtl` set), dispatches to registered vectors and signals EOI;
  the timer PPIs stay group 0/FIQ. It is installed as the boot CPU's IRQ handler and registered as `bcm2711-gic`. Matched
  from a root `gic` ADT node (`tools/pi_adt.py`). Boot prints `BCM2711 GIC: IRQ self-test (SGI 1) OK` (an SGI sent to
  itself goes through IRQ -> handler -> vector); userspace still runs (CI run 40667795554). Not done: secondary CPUs/IPIs, and the real-hardware GIC security
  state (the code assumes QEMU's single-security-state GICC_CTLR layout).
- **First peripheral interrupt consumer (patch 0041, `BCM2711SysTimer`)**: a root `timer` ADT node (`sys-timer-base`,
  `sys-timer-irq` = GIC id 97 = 96 + VideoCore IRQ 1) gets `IOInterruptControllers`/`IOInterruptSpecifiers` naming `bcm2711-gic`;
  the driver calls `registerInterrupt`/`enableInterrupt` on its nub and programs match register 1. **QEMU 9.0.90's `raspi4b`
  does not deliver peripheral interrupts to the GIC** (probed: the system timer counts and sets its match flag, the PL011
  has TXIM set, the legacy `bcm2835-ic` is enabled, and no GIC line goes pending), so the log shows `0/5 match interrupts from
  the hardware`. The driver then pends the SPI by software (`causeInterrupt` -> `GICD_ISPENDR`) and the log shows
  `software-pended SPI 97 through nub -> GIC -> IRQ -> handler: OK` (CI run 40676922758): nub properties -> IOKit vector ->
  SPI group 1 -> IRQ -> `handleInterrupt` -> driver. Real hardware (or a newer QEMU) should show 5/5 from the hardware;
  the GIC id is the ADT property `sys-timer-irq`, so it can be changed without a kernel rebuild.
- Patch 0039 fixed the earlier `kmem_range_init: vm_map_locate_space failing` panic above ~1 GiB: the macOS compressor
  pool is 16x RAM, which plus the 24 GiB zone map overflowed the 48 GiB kernel map.
- Boot args now include `wdt=-1`: QEMU is slow enough to trip the interrupts-disabled watchdog otherwise.
- **4 GiB layout: boots in CI** on a QEMU built with the 4 GiB `raspi4b` revision (upstream only accepts 2 GiB, also in 11.1;
  `boot-4g` job, `tools/qemu-4g.Dockerfile`). It needed patch 0045: with 4K pages the 8 bootstrap page-table pages only
  cover a RAM window ending at or below 3 GiB. The full userland runs at `hw.memsize` 3.44 GiB; 1G and 8G have not been run.
- **SD card root on `raspi4b`: works** (`rd=sdroot0`, userland-boot run 43499519728): the full userland boots read-write
  from a raw HFS+ card image on QEMU's EMMC controller (`0xfe300000`). Plan for real hardware: `docs/hardware-boot-plan.md`.
- **Pi 4 SD card image** (`tools/mksdimage.py`, `tools/mksdcard.sh`; CI artifact `pi4-sd-image`): MBR with a FAT32 boot
  partition (firmware, `config.txt`, loader as `kernel8.img`, `payload.bin`) and the HFS+ root as partition 2 (`sdpart=2`,
  patch 0046). Layout checked with `fsck.fat` and a QEMU boot of partition 2; never read by the Pi firmware.
- **Graphics layers (Darwin-native, no window system): works on QEMU.** Patch 0048 `BCM2837Framebuffer` and 0049
  `BCM2837Pointer` are IOKit services with user clients; `/usr/bin/fbtest` (boot-arg `fbtest=1`, `userland/src/iokit-lite`)
  maps the framebuffer, draws bars/gradient/marker and moves a pointer from serial-mouse reports on the PL011. CI
  checks a screendump pixel by pixel (`tools/check-fbtest.py`). The pointer queue (IOSharedDataQueue) does not share
  memory with a 16K-page task here, so events are read with an external method instead.
- **X11, Window Maker and GNUstep: work on QEMU** (boot-arg `x11=1`, plan and details in
  [docs/x11-gnustep-plan.md](docs/x11-gnustep-plan.md)). Xpi, a patched xorg-server 21.1.15 Xvfb, draws on the
  IOKit framebuffer and takes the serial pointer; Window Maker 0.96.0 manages it; GNUstep (libobjc2 2.3, base
  1.30.0, gui 0.31.1, back 0.31.0 with cairo) runs a test window (`gstest`) and GWorkspace 1.1.0 with its File
  Viewer. Everything is plain arm64 for the Cortex-A72, built by workflow `userland-x11` into `/usr/X11` and
  `/usr/GNUstep`; the SD boot checks the screendump (`tools/check-xpi.py`: background, Dock, windows, cursor).
  Apple's own window system is out of reach (arm64e, its GPU and display kexts).
- **dyld shared cache: used by every process.** `dyld-cache` builds Apple's cache builder; `userland-boot` builds a
  cache for its own root (`tools/mkdsc.sh`, 37 dylibs), dyld maps it and the `shared_region ... check_np` errors are
  gone (CI asserts it). Patch 0050 skips the trust cache query, whose lock is never initialized on this kernel.
- Real Pi 4 hardware: untested. Known open points: mini UART baud (kernel driver assumes `core_freq=250`),
  SD slot is EMMC2 on hardware (`sdbase=0xfe340000` boot-arg; QEMU uses EMMC at `0xfe300000`), rng200 seed
  (loader built with `LOADER_CFLAGS=-DUSE_RNG200`; QEMU has no RNG so the default is a non-secure counter seed).
- **SMP: 4 cores on QEMU** (patch 0051, userland-boot run 47871743321): cores 1-3 drop to EL1 in the loader and wait
  in a holding pen (`cpu_release` at `0x80040`, ADT `cpu-release-addr`); `BCM2837CPU` starts each with
  `processor_start`, writing xnu's reset vector there. IPIs are GIC SGI 0; each core sets up its banked GIC state and
  timer FIQ on first start. Boot prints `BCM2837 CPU: 4 of 4 CPUs running`, userland sees `hw.activecpu: 4`, and the
  full self-test passes. `cpus=4` is the default of `tools/pi4-qemu-boot.sh` (`CPUS=1` for one core). SPIs still go
  to CPU 0 only; no CPU suspend or halt. On the Pi the loader sends the firmware's armstub spin table
  (`0xe0`/`0xe8`/`0xf0`) to the same pen; untested.

xnu's own Pi board config is spelled `BCM2837` (`MACHINE_CONFIG`, `ARM64_BOARD_CONFIG_BCM2837`); it is kept so the
upstream xnu sources still match, the patches change what it means.

## Build, run and validate

```
# kernel: push, then GitHub Actions "xnu-8796.141.3-bcm2711" -> artifact xnu-8796.141.3-bcm2711-kernel
# loader + payload + QEMU (needs aarch64 clang/gcc, qemu-system-aarch64 with raspi4b, python3):
MEM=2G tools/pi4-qemu-boot.sh KERNEL 60                  # runs: qemu-system-aarch64 -machine raspi4b -cpu cortex-a72 -m 2G ...
RAMDISK=root.img MEM=2G tools/pi4-qemu-boot.sh KERNEL    # HFS+ root: mkdir -p root/sbin root/dev; tools/mkpi-init.sh root/sbin/launchd; tools/mkhfsroot.py root root.img
SDIMG=sd.img tools/pi4-qemu-boot.sh KERNEL               # rd=sdroot0
# X11 + GNUstep (root with the userland-x11 tar unpacked into it), screendump when /etc/rc is done:
EXTRA_BOOTARGS=x11=1 MOUSE=1 SHOT=x11.ppm SHOT_WHEN="rc: done" SHOT_AFTER=1750 SDIMG=sd.img tools/pi4-qemu-boot.sh KERNEL 1800
# validate the loader without a kernel build:
MEM=2G CC="clang --target=aarch64-linux-gnu" OBJCOPY=llvm-objcopy tools/pi4-selftest.sh
```

Equivalent to `qemu-system-aarch64 -machine raspi4b -cpu cortex-a72 -m 2G -kernel loader.elf -device loader,file=payload.bin,addr=PAYLOAD_PA,force-raw=on -serial null -serial file:uart1.log`.
Memory layout: RAM from `0x10000000`; the payload sits 256 MiB under the top of RAM (below the `0xfc000000`
peripheral window on 4G) and the kernel gets everything in between (about 1.5 GiB with `-m 2G`, about 3.4 GiB with 4G).

## Upstream roadmap (Pi 3 port, carried over)


XNU Kernel:

- [x] Compile Mach-O (xnu-8796.141.3, `xnu/patches-8796.141.3/`, built by `.github/workflows/xnu-8796.141.3-bcm2711.yml`)
- [x] Mach-O loader (`loader/`): EL3/EL2 to EL1, copy the segments, boot_args and a minimal ADT, jump
- [x] Make sure the kernel is bootable (on QEMU `raspi4b`; real hardware untested)
- [x] Make sure UART works (the mini UART, set up without an ADT)
- [ ] Root filesystem and `launchd`
- [ ] Try to make a VC4 driver
- [ ] USB (PCIe + VL805 xHCI)
- [ ] Ethernet (GENET)
- [ ] Peripheral interrupts (SPIs) routed to cores 1-3 (plan in `docs/hardware-boot-plan.md`, phase 4)

Hackintosh:

- [ ] Try to make an ARM64 macOS sysroot

## How it is built and booted

- `xnu/patches-8796.141.3/` are applied on top of xnu-8796.141.3 by
  [blacktop/darwin-xnu-build](https://github.com/blacktop/darwin-xnu-build) on a macOS runner.
  The kernel is plain arm64 (no PAC), built for the Cortex-A72, with 4K pages and the
  standard non-large-memory layout (linked at `0xfffffff007004000`).
- `tools/mkpi_payload.py` packs the kernel Mach-O, a generated ADT (`tools/pi_adt.py`) and the
  command line; `loader/` is the Pi-side image that unpacks it.
- `tools/pi4-qemu-boot.sh KERNEL [SECONDS]` builds the loader, packs the kernel and boots QEMU
  `raspi4b`; the kernel console is QEMU's second serial port (the mini UART).
  `tools/pi4-qemu-panic.sh` catches the first panic under gdb; `tools/macho_sym.py` looks up symbols.

Needs: an aarch64 gcc, `qemu-system-aarch64`, `gdb-multiarch` (optional) and Python 3.

The first attempt used xnu-7195.81.3 ([notes](Build/XNU-7195.81.3.md), patches in `xnu/patches-7195.81.3/`).
It is kept for reference but superseded: iOS 16 userland needs the xnu-8796.141.3 kernel.

## 16K user pages on the 4K kernel

iOS 16 userland is built for 16K pages. `tools/pi-pagesize.S` (build with
`SRC=pi-pagesize.S tools/mkpi-init.sh OUT`, run as `/sbin/launchd`) shows what a process sees on this
4K-page kernel (QEMU `raspi4b`): `hw.pagesize` = 0x4000, commpage user page shift = 14 (kernel shift 12),
a 64K anonymous mmap is 16K aligned, and a 4K `mprotect` inside a 16K block fails. So user maps use 16K
pages on top of 4K hardware pages. Real dyld and libsystem are still untested (they need the dyld shared
cache, about 2 GB, so the root must be on block storage, not a RAM disk).

