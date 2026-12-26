# First boot on a real Raspberry Pi 4

**Nobody has done this yet.** Everything here was only run on QEMU, which does not check the Pi's firmware, memory, clocks or
GPU. The card below holds the kernel and a tiny test program, no macOS. The goal is to see how far the kernel gets, and
whether the GPU driver's self test passes. Nothing is written to the card or to the Pi's flash memory.

You need a Pi 4, a micro SD card of 1 GB or more (**it is erased**), a card reader, and a screen on the HDMI port next to the
USB-C connector. A 3.3 V USB serial adapter helps but is not needed: the log is on the screen, too.

## Write the card

Unpack the image, then use Raspberry Pi Imager: *Choose OS*, *Use custom*, the `.img` file, your card; no customization. Or
balenaEtcher. Eject the card, put it in the Pi, connect the screen, then the power.

To build the image yourself:

```
tools/mkpi-init.sh build/init
MEM=HW QEMU=true RAMDISK=build/init OUT=build/card LOADER_CFLAGS=-DUSE_RNG200 EXTRA_BOOTARGS="a72_arm64e=1" \
    tools/pi4-qemu-boot.sh KERNEL 1
tools/mksdcard.sh pi4-first-boot.img - build/card
```

## What you see, and what it means

| On the screen | How far it got |
|---|---|
| nothing, green LED does not blink | the card is not read: write it again, try another card |
| nothing, green LED blinks in a pattern | the firmware reports an error; count the blinks |
| the rainbow picture stays | the firmware did not start our code, or the loader stopped before it had a screen |
| blue background with `[loader]` lines | the loader runs. `no payload at PAYLOAD_PA`: `payload.bin` was not put where it belongs. After `jump` the kernel starts |
| black background, lines of text, then it stops | the kernel stopped; the last lines say where |
| `panic(cpu ...` | the kernel found an error; the lines after it matter most |
| `V3D: generation 4.2, 8 processors, self test passed` | **the GPU filled a picture correctly** |
| `V3D: ... self test FAILED`, or other lines with `V3D:` | the GPU was reached but did not do what the driver expects |
| `BCM2711 init: still alive`, again and again | everything on this card works |

Take a photo of the whole screen when it stops, and a video of the start if it goes by too fast. If the screen stays at a line
about USB or the GPU for more than a minute, that is where it hangs.

## With a serial adapter

3.3 V, **not 5 V**: adapter GND to pin 6, adapter RX to pin 8 (GPIO 14), adapter TX to pin 10 (GPIO 15). 115200 baud, 8N1. The
output is the same as on the screen.

## Known differences from QEMU

- The timer is a FIQ, which needs the secure side of the interrupt controller. `loader/armstub.S` replaces the firmware's
  start-up code for that. Tested on QEMU from address 0 on, without the registers QEMU does not have.
- Only 368 MB of the memory are used, below what the firmware keeps for the GPU. The macOS desktop needs more; that comes later.
- The card slot is another controller than QEMU's, and the USB-A ports have no driver.
