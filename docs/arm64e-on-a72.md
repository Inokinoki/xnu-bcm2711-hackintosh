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

## Apple's own binaries from macOS 13.5

Tried with files of `UniversalMac_13.5_22G74_Restore.ipsw`, unmodified: `/usr/lib/dyld`, the arm64e shared cache and four
commands. **Apple's files stay on the local disk (`build/`, ignored by git): do not commit them or put them in CI artifacts.**

Where they are: the system volume is `096-63007-081.dmg` (`4.apfs` inside it holds `bin`, `sbin`, `usr`), and the shared
cache is in the SystemOS cryptex `096-62994-081.dmg`, `System/Library/dyld/dyld_shared_cache_arm64e` and `.01`, 3.4 GB.
7-Zip reads both images, but the cache files are compressed with decmpfs type 14 (LZBITMAP, 64K chunks in the resource
fork), which it does not know; [libzbitmap](https://github.com/eafer/libzbitmap) decodes it. The page hashes in the code
signatures of the cache and the four commands match after unpacking.

`tools/pi-run.S` is a PID 1 that runs a list of commands and prints their wait status. The cache does not fit in a RAM disk:

```
SRC=pi-run.S tools/mkpi-init.sh root/sbin/launchd      # root: also bin, usr/bin, usr/lib/dyld, System/Library/dyld, dev
tools/mkhfsroot.py root sd.img --size 4G
SDIMG=sd.img EXTRA_BOOTARGS=a72_arm64e=1 tools/pi4-qemu-boot.sh KERNEL 60
```

| QEMU `raspi4b` | `ls -l /` | `echo`, `uname -a`, `zsh` (pipe, loop, floating point) |
|---|---|---|
| CI run 51468988168 (patches 0055 and 0056) | works | work |
| same, `a72_arm64e=0` | exec fails, errno 86 | exec fails, errno 86 |
| CI run 51456246513 (0055 only) | works | killed (status 0xa): `fixup_page(): unknown pointer_format 12` |

- The shared cache needed nothing: without pointer authentication `vm_shared_region_slide_page_v3()` already writes
  authenticated pointers as plain ones.
- The kernel's page-in fixups knew the arm64e formats only with `HAS_APPLE_PAC`. **Patch 0056** enables them with unsigned
  pointers.
- Harmless messages: `not in trust cache`, and `nano zone abandoned due to inability to reserve vm space`.

## Apple's launchd

### The whole system volume

Apple's complete 13.5 system volume (425,125 entries, 18 GB) boots on QEMU `raspi4b` with the kernel of CI run 51534091001
(patches 0053-0058), the real `fsck` and nothing stubbed: `launchd` finishes early boot, starts daemons, and `getty`
prints `Darwin/BSD (localhost) (console)` and `login:`. `sw_vers` says macOS 13.5, 22G74. Text console only.

```
unzip UniversalMac_13.5_22G74_Restore.ipsw 096-63007-081.dmg 096-62994-081.dmg    # 12 GB download, from Apple
7z e 096-63007-081.dmg 4.apfs                                                     # 096-62994-081.dmg is APFS already
mkdir -p build/apfs
gcc -O2 -shared -fPIC -o build/apfs/liblzvn.so tools/apfs/lzvn.c
gcc -O2 -shared -fPIC -Ilibzbitmap -o build/apfs/libzbm.so libzbitmap/libzbitmap.c
tools/apfs/extract.py 4.apfs system system.json
tools/apfs/extract.py 096-62994-081.dmg cryptex cryptex.json '^(?!.*(x86_64|aot_shared))'
tools/apfs/check_signatures.py cryptex/System/Library/dyld/dyld_shared_cache_arm64e*   # page hashes against Apple's signature
tools/apfs/stage.py system system.json cryptex cryptex.json stage meta.json            # says what is left out and why
tools/mkhfsroot.py stage mac.img --size 32G --journal --meta meta.json
SDIMG=mac.img SIP0=0x7f EXTRA_BOOTARGS=a72_arm64e=1 tools/pi4-qemu-boot.sh KERNEL 1500
```

With all 383 services enabled the restarts swamp the machine, so `stage.py` enables 20. From `launchd`'s log:

| Service | Problem | Fix |
|---|---|---|
| `usbmuxd`, `configd`, the command `perl` | `dyld` refuses arm64e libraries that are not in the shared cache: the kernel passes `arm64e_abi` to dyld only when built with pointer authentication | patch 0059, built and booted |
| `opendirectoryd` (exit 71), `distnoted` (exit 1) | they quit when `sandbox_init()` fails, and there is no Sandbox policy | patch 0060 says yes to entering a sandbox. **Nothing is sandboxed** |
| `UserEventAgent` | "Error setting low space io policy": needs an entitlement, the kernel's AMFI stub has none | patch 0060 drops that check with `a72_arm64e=1` |
| `diskarbitrationd` (exit 70), `logd` (exit 78) | not found, gone with patch 0060 | |
| `notifyd` (SIGTRAP at "Event publisher error") | the kernel has no `csrctl()`, so `launchd` takes System Integrity Protection to be on and refuses: "Non-system service tried to claim event stream" | patch 0061, and boot with `SIP0=0x7f` (what `csrutil disable` sets) |
| `opendirectoryd` (SIGSYS) | its SystemCache module calls `identitysvc()`, not configured | patch 0062 |
| `securityd` (SIGABRT, once) | not investigated | |

0060 to 0062 are **not built yet**. 0060 and 0061 were tried by changing the 0059 kernel binary: all of the services above but the
last two stay up and `login:` appears. `dscl` still fails, and nobody has logged in.

`auearlyboot` cannot enter its sandbox (no Sandbox kext) and `launchctl list` dies of SIGPIPE; the boot goes on.

What stood in the way of `launchd` before:

| Symptom | Cause | Fix |
|---|---|---|
| assertion `launchd + 89116`: `0x4e` | `setaudit_addr()` gives ENOSYS, the BCM2837 configuration has no `config_audit` | patch 0058 |
| `fsck` fails: could not freeze volume | HFS+ freezes only a volume with a journal | `tools/mkhfsroot.py --journal` |
| panic in `sd_xfer()` when `fsck` reads `/dev/rsdroot0` | our SD driver wrote to the user address `physio()` gave it | patch 0057 |
| one boot hung while the other CPUs started | not investigated; patches 0053 and 0054 (branch `claude/smp-self-ipi`) are about such hangs | taken into this branch |

`tools/pi-probe.S` is a PID 1 that checks 0057 and 0058 (audit calls, raw SD reads and writes; it **writes** at 240 MiB of
the card, use a 256 MiB image).

- The boot tasks that must be there: `fsck`, `mount`, `cc_fips_test`, `dirs_cleaner` (their plist is inside `launchd`).
  `cc_fips_test` passes all of corecrypto's self tests, a good check of the emulation.
- `/etc`, `/var` and `/tmp` are links into `private`, whose contents come from `System/Library/Templates/Data`. An
  executable `/etc/rc.server` runs as a boot task, handy to look around with `ps`.
- It is slow: about 8 minutes to the end of early boot with the whole volume.

## Not done

1. Real hardware.
2. Build and boot 0060 to 0062, log in, then more of the daemons.
3. Speed: rewrite the instructions with a one-to-one replacement when the root image is built, then sign the files again.
4. FP16, dot product, `SQRDMLAH`, FCMA, FHM, `FRINT32/64`, `FJCVTZS`, and Apple's private registers. Not emulated: SIGILL.
5. The macOS desktop needs much more than CPU instructions: WindowServer and a GPU driver, `launchd` and XPC, and
   the closed kernel extensions those expect.
