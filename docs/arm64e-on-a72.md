# Running Apple's arm64e binaries on the Pi 4

[Pectin](https://github.com/Cosmo/pectin) (looked at: commit `0bbd493`) boots Apple's own macOS kernel on the Pi 5.
This is what carries over to the Pi 4, and what does not.

## Pectin's kernel cannot run here

Pectin patches Apple's prebuilt `vma2` kernel, which uses 16K translation tables. The Cortex-A72 MMU has no 16K granule:

| | `ID_AA64MMFR0_EL1` | TGran16, bits 23:20 | 16K pages |
|---|---|---|---|
| Cortex-A72 (Pi 4) | `0x1124` | 0 | no |
| Cortex-A76 (Pi 5) | `0x101122` | 1 | yes |

(Read on QEMU's CPU models.) Rewriting instructions does not help. It would take shadow page tables maintained at EL2, or
a pmap rebuilt for 4K inside a closed binary. The same kernel also uses LSE atomics, which the A76 has and the A72 does
not, and pectin's drivers are for the BCM2712 and RP1.

This repository's kernel is built from source with 4K tables and presents 16K pages to user space, so it does not have
that problem. What it can take from Pectin is the user space half: trap the instructions the CPU lacks.

## Patch 0055: emulate them at EL0

Boot-arg `a72_arm64e=1`, off by default. `grade_binary()` then accepts arm64e (an arm64 slice still wins), and
`handle_uncategorized()` gives undefined instructions from 64-bit user space to `osfmk/arm64/a72_emulate.c`:

| Group | Handling |
|---|---|
| `PAC*`, `AUT*`, `XPAC*`, `RETA*`, `BRA*`, `BLRA*`, `LDRA*`, `PACGA` | no signing, no checking; `PACGA` gives 0 |
| LSE atomics (`LDADD`..., `SWP`, `CAS`, `CASP`) | `LDAXR`/`STLXR` on the user address, faults through the copyio recovery table |
| `LDAPR`, `LDAPUR`, `STLUR` | `LDAR`/`STLR` |
| FlagM, `SB`, DIT, SSBS, `CNTVCTSS_EL0` | emulated or ignored |
| AES, `PMULL`, SHA-1/256/512, SHA-3 | in C; the BCM2711 has no crypto extension |

**There is no pointer authentication**: a corrupted pointer is used as it is.

Differences from Pectin: LSE, RCpc and AES/SHA/PMULL are extra (the A76 has them). Pectin also rewrites whole code pages in
place, so that a PAC instruction traps only once. The patch does not: constants in a code page can look like PAC
instructions, and the pages belong to the file cache, so `read()` and `cp` would return the changed bytes. The price is
one exception for every such instruction executed, including every authenticated return.

## Tests

`tools/a72-compat/run.sh` needs no kernel build. It takes the sources out of the patch, including the assembly, and

- compares random encodings of each group with native execution on QEMU `-cpu max` (registers, flags, memory);
- compares which words the emulator accepts with LLVM's disassembler;
- runs a program with PAC returns and contended LSE atomics on 4 threads on `-cpu cortex-a72`, where it dies of SIGILL
  without the emulation.

`tools/pi-arm64e.S` is a static PID 1 that checks the same in the kernel, with page faults, copy-on-write, two processes
on shared memory, bad and misaligned addresses, and an instruction that must stay illegal:

```
SRC=pi-arm64e.S ARM64E=1 tools/mkpi-init.sh root/sbin/launchd       # without ARM64E=1: marked as plain arm64
mkdir -p root/dev && tools/mkhfsroot.py root root.img               # mockfs panics on this image, use HFS+
RAMDISK=root.img EXTRA_BOOTARGS=a72_arm64e=1 tools/pi4-qemu-boot.sh KERNEL 60
```

Result with the kernel of CI run 51456246513 on QEMU `raspi4b`, 4 CPUs:

| PID 1 marked | `a72_arm64e=1` | default |
|---|---|---|
| arm64 | `ARM64E PASS` | killed by SIGILL |
| arm64e | `ARM64E PASS` | exec fails, errno 86 |

QEMU's Cortex-A72 has AES, PMULL, SHA-1 and SHA-256, unlike the BCM2711: those were only checked by `run.sh`.

## Not done

1. Real hardware, and one of Apple's own binaries.
2. dyld: accept arm64e images, and apply their authenticated fixups as plain pointers. The kernel's own page-in fixups
   (`vm_dyld_pager.c`) only know the arm64e formats with `HAS_APPLE_PAC`.
3. Speed: rewrite the instructions with a one-to-one replacement when the root image is built, then sign the files again.
4. FP16, dot product, `SQRDMLAH`, FCMA, FHM, `FRINT32/64`, `FJCVTZS`, and Apple's private registers. Not emulated: SIGILL.
5. The macOS desktop needs much more than CPU instructions: WindowServer and a GPU driver, `launchd` and XPC, and
   the closed kernel extensions those expect.
