# Development QEMU for the macOS login screen

The driver prototypes that were here became patches 0063 to 0065 in `xnu/patches-8796.141.3/`; see "The login screen" in
`docs/arm64e-on-a72.md`.

`qemu/dev-qemu.diff` (against the QEMU sources used for this work) makes development faster. It is not needed to run
anything, and it is **not** a Cortex-A72 any more:

- LSE, PAC and other instructions of newer CPUs run directly instead of trapping to the kernel's emulation (about 10
  times faster; keys stay off, `PACGA` gives 0 like the emulation);
- `loadvm` restores the timer interrupt and the size of the display.
