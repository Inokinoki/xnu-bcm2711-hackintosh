#!/usr/bin/env python3
"""Replace arm64e instructions the Pi 4's Cortex-A72 does not have by ARMv8.0 ones, in YOUR OWN extracted copy of the
dyld shared cache of macOS 13.5, in place, and update the hashes of the changed pages.

  rewrite_arm64e.py CACHE_FILE... [--write]

Give all files of the cache (dyld_shared_cache_arm64e and .01). Without --write nothing is changed; the statistics say
what would be, and what is left for the kernel to emulate.

Only one-for-one replacements are made, with the result the kernel's emulation gives (osfmk/arm64/a72_emulate.c),
where pointer authentication does nothing:

  RETAA, RETAB                      RET
  BRAA, BLRAA, ... (all variants)   BR, BLR
  PACIA, AUTDA, XPACD, ...          NOP
  PACGA                             MOV Xd, #0
  LDRAA, LDRAB                      LDR, LDUR or LDR with write-back, if the offset fits
  LDAPR                             LDAR (ordered more strictly)
  LDAPUR, STLUR with offset 0       LDAR, STLR

libcorecrypto.dylib compares its code with a fingerprint (HMAC-SHA256 with a zero key) when macOS starts, and launchd stops
if they differ. The fingerprint is updated; if the original one is not as expected, nothing is written.

Atomic instructions (LDADD, LDCLR, LDEOR, LDSET, SWP, CAS) need a loop. They become a branch to a helper that is written
into the unused space between a library's header and its first section, at most 128 MB away, and branches back:

  stp a, b, [sp, #-160]!            LDADD Ws, Wt, [Xn], whatever its ordering
  str c, [sp, #16]
  1: ldaxr a, [Xn]
     add   b, a, Ws
     stlxr c, b, [Xn]
     cbnz  c, 1b
  mov Wt, a; ldr c, [sp, #16]; ldp a, b, [sp], #160; b back

It changes neither the flags nor the 128 bytes below the stack pointer, which may be in use. CASP, the minimum and maximum
operations, and accesses relative to SP stay for the kernel, and so do instructions that find no room for a helper (LAST). A crash in a helper shows the helper's address.

Half precision arithmetic (FEAT_FP16), UDOT, SDOT, EOR3, BCAX, XAR and FJCVTZS go through helpers, too.

Only sections that the linker marked as pure instructions are touched. The page hashes are updated because the
kernel checks pages against them; Apple's signature over the hashes is broken by that, so only kernels that do not verify
it accept the file.
"""
import bisect
import hashlib
import hmac
import itertools
import struct
import sys

import numpy as np

# there is not enough room for the helpers of all libraries; these come last
LAST = ('VideoToolbox', 'libBNNS.dylib', 'WebCore', 'WebKit', 'JavaScriptCore')
PURE_INSTRUCTIONS = 0x80000000
CHUNK = 1 << 20  # instructions at a time


def u(x):
    return np.uint32(x)


def left(w):
    """names of the instructions that stay, with masks"""
    return (
        ('LDADD, SWP, ... (atomic)', (w & u(0x3B200C00)) == u(0x38200000)),
        ('CAS', (w & u(0x3FA07C00)) == u(0x08A07C00)),
        ('CASP', (w & u(0xBFA07C00)) == u(0x08207C00)),
        ('LDAPUR, STLUR', (w & u(0x3F200C00)) == u(0x19000000)),
        ('LDRAA, LDRAB (far)', (w & u(0xFF200400)) == u(0xF8200400)),
        ('SB', w == u(0xD50330FF)),
        ('RMIF, SETF, CFINV', ((w & u(0xFFE07C10)) == u(0xBA000400)) | ((w & u(0xFFFFBC1F)) == u(0x3A00080D)) |
         (w == u(0xD500401F))),
        ('AES', (w & u(0xFFFF0C00)) == u(0x4E280800)),
        ('SHA', ((w & u(0xFFE08C00)) == u(0x5E000000)) | ((w & u(0xFFFF0C00)) == u(0x5E280800))),
        ('PMULL.1q', (w & u(0xBFE0FC00)) == u(0x0EE0E000)),
        ('SDOT, UDOT', ((w & u(0x9F20FC00)) == u(0x0E009400)) | ((w & u(0x9F00F400)) == u(0x0F00E000))),
        ('FJCVTZS', (w & u(0xFFFFFC00)) == u(0x1E7E0000)),
    )


def helper(w, at, back):
    """the instructions of the helper at address `at` for the instruction w, returning to `back`; None: not done"""
    if w >> 25 & 7 == 7:
        return half_helper(w, at, back) or vector_helper(w, at, back)
    return atomic_helper(w, at, back)


def atomic_helper(w, at, back):
    size, rn, rt, rs = w >> 30, w >> 5 & 31, w & 31, w >> 16 & 31
    cas = w & 0x3FA07C00 == 0x08A07C00
    op = w >> 12 & 15
    if rn == 31 or not (cas or (w & 0x3F200C00 == 0x38200000 and op in (0, 1, 2, 3, 8))):
        return None
    a, b, c = [x for x in range(9, 18) if x not in (rn, rt, rs)][:3]
    x64 = size == 3
    sf = 0x80000000 if x64 else 0
    mov = 0x2A0003E0 | sf                                   # ORR Rd, ZR, Rm
    out = [0xA9B60000 | 0 | b << 10 | 31 << 5 | a,          # stp a, b, [sp, #-160]!
           0xF9000BE0 | c,                                  # str c, [sp, #16]
           0x085FFC00 | size << 30 | rn << 5 | a]           # ldaxr a, [Xn]
    if cas:
        out.append(0x4A000000 | sf | rs << 16 | a << 5 | b)     # eor b, a, Rs
        if size < 2:
            out.append(0x12000000 | (7 if size == 0 else 15) << 10 | b << 5 | b)    # and b, b, #0xff or #0xffff
        out.append(0x35000000 | sf | 3 << 5 | b)            # cbnz b, 2f
        out.append(0x0800FC00 | size << 30 | c << 16 | rn << 5 | rt)    # stlxr c, Rt, [Xn]
        last = len(out)
        out.append(0x35000000 | (2 - last & 0x7FFFF) << 5 | c)          # cbnz c, 1b
        if rs != 31:                                        # 2: Rs = the old value
            out.append(mov | a << 16 | rs)
    else:
        if op == 8:                                         # SWP
            new = rs
        else:
            new = b
            out.append({0: 0x0B000000, 1: 0x0A200000, 2: 0x4A000000, 3: 0x2A000000}[op] | sf | rs << 16 | a << 5 | b)
        out.append(0x0800FC00 | size << 30 | c << 16 | rn << 5 | new)   # stlxr c, new, [Xn]
        last = len(out)
        out.append(0x35000000 | (2 - last & 0x7FFFF) << 5 | c)          # cbnz c, 1b
        if rt != 31:
            out.append(mov | a << 16 | rt)
    out.append(0xF9400BE0 | c)                              # ldr c, [sp, #16]
    out.append(0xA8CA0000 | b << 10 | 31 << 5 | a)          # ldp a, b, [sp], #160
    out.append(branch(at + 4 * len(out), back))
    return out


FCVTL, FCVTL2, FCVTN, FCVTN2 = 0x0E217800, 0x4E217800, 0x0E216800, 0x4E216800   # .4s <-> .4h, .8h


def half_helper(w, at, back):
    """like helper(), for half precision (FEAT_FP16): widen to single precision, compute, narrow. The result is the
    same as with FP16 except that fused multiply-add rounds twice and that NaNs may differ in their payload."""
    rd, rn, rm, ra = w & 31, w >> 5 & 31, w >> 16 & 31, w >> 10 & 31
    t = [x for x in range(16, 32) if x not in (rd, rn, rm, ra)][:4]
    if len(t) < 4:
        return None
    a, b, c, d = t
    out = [0xADBA0000 | b << 10 | 31 << 5 | a,              # stp qa, qb, [sp, #-192]!
           0xAD0103E0 | d << 10 | c]                        # stp qc, qd, [sp, #32]
    low = lambda dst, src: 0x5E020400 | src << 5 | dst      # mov Hdst, Vsrc.h[0]
    s_h = lambda dst, src: 0x1EE24000 | src << 5 | dst      # fcvt Sdst, Hsrc
    h_s = lambda dst, src: 0x1E23C000 | src << 5 | dst      # fcvt Hdst, Ssrc
    q = w & 1 << 30

    def lanes(op, sources, result, accumulate=False):
        """op(dst, src...) on the low, then the high half"""
        for high in range(2 if q else 1):
            dst = d if high else a
            regs = []
            if accumulate:
                out.append((FCVTL2 if high else FCVTL) | rd << 5 | dst)
            for src, tmp in zip(sources, (b, c)):
                out.append((FCVTL2 if high else FCVTL) | src << 5 | tmp)
                regs.append(tmp)
            out.append(op(dst, *regs))
        n1, n2 = {'float': (FCVTN, FCVTN2), 'mask': (0x0E612800, 0x4E612800),           # xtn
                  'signed': (0x0E614800, 0x4E614800), 'unsigned': (0x2E614800, 0x6E614800)}[result]
        out.append(n1 | a << 5 | a)
        if q:
            out.append(n2 | d << 5 | a)
        out.append((0x4EA01C00 if q else 0x0EA01C00) | a << 16 | a << 5 | rd)           # mov Vd, Va

    if w & 0xFFE00C00 == 0x1EE00800 and w >> 12 & 15 <= 8:                              # FMUL ... FNMUL Hd, Hn, Hm
        out += [s_h(a, rn), s_h(b, rm), 0x1E200800 | w & 0xF000 | b << 16 | a << 5 | a, h_s(rd, a)]
    elif w & 0xFFC00000 == 0x1FC00000:                                                  # FMADD ...
        out += [s_h(a, rn), s_h(b, rm), s_h(c, ra), 0x1F000000 | w & 0x208000 | b << 16 | c << 10 | a << 5 | a,
                h_s(rd, a)]
    elif w & 0xFFE0FC07 == 0x1EE02000:                                                  # FCMP, FCMPE
        out += [s_h(a, rn), s_h(b, rm), 0x1E202000 | w & 0x18 | (0 if w & 8 else b << 16) | a << 5]
    elif w & 0xFFE00C00 == 0x1EE00400:                                                  # FCCMP, FCCMPE
        out += [s_h(a, rn), s_h(b, rm), 0x1E200400 | w & 0xF01F | b << 16 | a << 5]
    elif w & 0xFFE00C00 == 0x1EE00C00:                                                  # FCSEL
        out += [low(a, rn), low(b, rm), 0x1E200C00 | w & 0xF000 | b << 16 | a << 5 | rd]
    elif w & 0xFFE01FE0 == 0x1EE01000:                                                  # FMOV Hd, #imm
        i = w >> 13 & 255
        half = (i >> 7) << 15 | (1 - (i >> 6 & 1)) << 14 | (3 if i >> 6 & 1 else 0) << 12 | (i & 63) << 6
        out = [0x0F008400 | (half >> 5 & 7) << 16 | (half & 31) << 5 | rd,    # movi Vd.4h, #low
               0x0F00B400 | (half >> 13) << 16 | (half >> 8 & 31) << 5 | rd,       # orr Vd.4h, #high, lsl #8
               low(rd, rd)]
        return out + [branch(at + 4 * len(out), back)]
    elif w & 0xFFFE7C00 == 0x1EE04000:                                                  # FMOV, FABS, FNEG, FSQRT
        kind = w >> 15 & 3
        if kind == 0:
            out += [low(rd, rn)]
        else:
            out += [s_h(a, rn), 0x1E204000 | kind << 15 | a << 5 | a, h_s(rd, a)]
    elif w & 0xFFFC7C00 == 0x1EE44000 and w >> 15 & 7 != 5:                             # FRINT*
        out += [s_h(a, rn), 0x1E204000 | w & 0x3F8000 | a << 5 | a, h_s(rd, a)]
    elif w & 0x7FE0FC00 == 0x1EE00000:                                                  # conversions, integer register
        kind = w >> 16 & 31
        if kind == 6:                                                                   # FMOV Wd, Hn
            if rd == 31:
                return None
            out = [0x0E023C00 | rn << 5 | rd]
            return out + [branch(at + 4, back)]
        if kind == 7:                                                                   # FMOV Hd, Wn
            out = [0x1E270000 | rn << 5 | rd, low(rd, rd)]
            return out + [branch(at + 8, back)]
        if kind in (2, 3):                                                              # SCVTF, UCVTF Hd, Rn
            if w >> 31:
                return None                                                             # 64 bits would round twice
            out += [0x1E600000 | kind << 16 | rn << 5 | a,             # through double, exact
                    0x1E63C000 | a << 5 | rd]
        elif kind & 7 in (0, 1, 4, 5) and (kind >> 3 == 0 or kind & 7 < 2):
            out += [s_h(a, rn), 0x1E200000 | w & 0x801F0000 | a << 5 | rd]
        else:
            return None
    elif w & 0xDFFFFC00 == 0x5E79D800:                                                  # SCVTF, UCVTF Hd, Hn
        out += [low(a, rn), (0x2F10A400 if w >> 29 & 1 else 0x0F10A400) | a << 5 | a,   # ushll, sshll Va.4s
                0x5E21D800 | w & 1 << 29 | a << 5 | a, h_s(rd, a)]
    elif w & 0x9F60C400 == 0x0E400400:                                                  # three vectors
        op, u, e = w >> 11 & 7, w >> 29 & 1, w >> 23 & 1
        kinds = {(0, 0, 0): 'float', (0, 0, 1): 'float', (0, 1, 0): 'acc', (0, 1, 1): 'acc', (0, 2, 0): 'float',
                 (0, 2, 1): 'float', (0, 3, 0): 'float', (0, 4, 0): 'mask', (0, 6, 0): 'float', (0, 6, 1): 'float',
                 (0, 7, 0): 'float', (0, 7, 1): 'float', (1, 3, 0): 'float', (1, 4, 0): 'mask', (1, 4, 1): 'mask',
                 (1, 5, 0): 'mask', (1, 5, 1): 'mask', (1, 7, 0): 'float', (1, 2, 1): 'float',
                 (1, 0, 0): 'pair', (1, 2, 0): 'pair', (1, 6, 0): 'pair', (1, 6, 1): 'pair', (1, 0, 1): 'pair'}
        kind = kinds.get((u, op, e))
        if kind is None:
            return None
        base = 0x4E20C400 | w & (1 << 29 | 1 << 23 | 7 << 11)
        three = lambda dst, x, y: base | y << 16 | x << 5 | dst
        if kind == 'pair':
            if not q:
                out += [FCVTL | rn << 5 | a, FCVTL | rm << 5 | b, three(a, a, b), FCVTN | a << 5 | rd]
            else:
                out += [FCVTL | rn << 5 | a, FCVTL2 | rn << 5 | b, three(a, a, b),
                        FCVTL | rm << 5 | b, FCVTL2 | rm << 5 | c, three(b, b, c),
                        FCVTN | a << 5 | a, FCVTN2 | b << 5 | a, 0x4EA01C00 | a << 16 | a << 5 | rd]
        else:
            lanes(three, (rn, rm), 'mask' if kind == 'mask' else 'float', kind == 'acc')
    elif w & 0x9F7E0C00 == 0x0E780800:                                                  # one vector
        op, key = w >> 12 & 31, (w >> 29 & 1, w >> 23 & 1, w >> 12 & 31)
        floats = {(0, 1, 15), (1, 1, 15), (1, 1, 31), (0, 0, 24), (0, 0, 25), (0, 1, 24), (0, 1, 25), (1, 0, 24),
                  (1, 0, 25), (1, 1, 25)}
        base = 0x4E200800 | w & (1 << 29 | 1 << 23 | 1 << 16 | 31 << 12)
        one = lambda dst, x: base | x << 5 | dst
        if key in floats:
            lanes(one, (rn,), 'float')
        elif (w >> 23 & 1, op) in ((1, 12), (1, 13), (1, 14)) and key != (1, 1, 14):    # compare with zero
            lanes(one, (rn,), 'mask')
        elif op in (26, 27) or key[1:] == (0, 28):                                      # FCVT*S, FCVT*U
            lanes(one, (rn,), 'unsigned' if key[0] else 'signed')
        elif key[1:] == (0, 29):                                                        # SCVTF, UCVTF
            for high in range(2 if q else 1):
                x = d if high else a
                out += [0x0F10A400 | w & 1 << 29 | high << 30 | rn << 5 | x, one(x, x)]
            out.append(FCVTN | a << 5 | a)
            if q:
                out.append(FCVTN2 | d << 5 | a)
            out.append((0x4EA01C00 if q else 0x0EA01C00) | a << 16 | a << 5 | rd)
        else:
            return None                                     # the estimates (FRECPE, FRSQRTE) have their own tables
    elif w & 0xBFC0F400 & ~0x0800 in (0x0F001000, 0x0F005000, 0x0F009000):              # FMLA, FMLS, FMUL by element
        rm &= 15
        index = (w >> 11 & 1) << 2 | (w >> 21 & 1) << 1 | w >> 20 & 1
        t = [x for x in range(16, 32) if x not in (rd, rn, rm)][:4]
        a, b, c, d = t
        out = [0xADBA0000 | b << 10 | 31 << 5 | a, 0xAD0103E0 | d << 10 | c]
        out += [0x5E000400 | (index << 2 | 2) << 16 | rm << 5 | c, s_h(c, c)]           # mov Hc, Vm.h[i]; fcvt Sc, Hc
        base = 0x4F800000 | w & 0xF000 | c << 16
        lanes(lambda dst, x: base | x << 5 | dst, (rn,), 'float', w & 0xF000 != 0x9000)
    else:
        return None
    out += [0xAD4103E0 | d << 10 | c,                       # ldp qc, qd, [sp, #32]
            0xACC60000 | b << 10 | 31 << 5 | a]             # ldp qa, qb, [sp], #192
    return out + [branch(at + 4 * len(out), back)]


def vector_helper(w, at, back):
    """like helper(), for UDOT, SDOT, EOR3, BCAX, XAR, FJCVTZS and more half precision instructions"""
    rd, rn, rm, ra = w & 31, w >> 5 & 31, w >> 16 & 31, w >> 10 & 31
    q = w & 1 << 30
    a, b, c, d = [x for x in range(16, 32) if x not in (rd, rn, rm, ra, rm & 15)][:4]
    out = [0xADBA0000 | b << 10 | 31 << 5 | a, 0xAD0103E0 | d << 10 | c]
    low = lambda dst, src, i=0: 0x5E000400 | (i << 2 | 2) << 16 | src << 5 | dst    # mov Hdst, Vsrc.h[i]
    s_h = lambda dst, src: 0x1EE24000 | src << 5 | dst                              # fcvt Sdst, Hsrc
    h_s = lambda dst, src: 0x1E23C000 | src << 5 | dst                              # fcvt Hdst, Ssrc
    three = lambda op, dst, x, y: op | y << 16 | x << 5 | dst
    half = (w >> 11 & 1) << 2 | (w >> 21 & 1) << 1 | w >> 20 & 1                    # index of a half precision element

    if w & 0x9FE0FC00 == 0x0E809400 or w & 0x9FC0F400 == 0x0F80E000:                # SDOT, UDOT; by element
        if w >> 24 & 1:
            out.append(0x4E040400 | ((w >> 11 & 1) << 1 | w >> 21 & 1) << 19 | rm << 5 | c)     # dup Vc.4s, Vm.s[i]
            rm = c
        u = w & 1 << 29
        out += [three(0x0E20C000 | u, a, rn, rm), 0x4E602800 | u | a << 5 | a]      # umull, uaddlp
        if q:
            out += [three(0x4E20C000 | u, b, rn, rm), 0x4E602800 | u | b << 5 | b]
        out += [three(0x4EA0BC00, a, a, b if q else a), three(0x4EA08400 if q else 0x0EA08400, rd, rd, a)]  # addp, add
    elif w & 0xFFE08000 == 0xCE000000:                                              # EOR3
        out += [three(0x6E201C00, a, rm, ra), three(0x6E201C00, rd, rn, a)]
    elif w & 0xFFE08000 == 0xCE200000:                                              # BCAX
        out += [three(0x4E601C00, a, rm, ra), three(0x6E201C00, rd, rn, a)]
    elif w & 0xFFE00000 == 0xCE800000:                                              # XAR
        out += [three(0x6E201C00, a, rn, rm)]
        if ra or w >> 15 & 1:
            by = w >> 10 & 63
            out += [0x6F000400 | (128 - by) << 16 | a << 5 | b, 0x6F005400 | (128 - by) << 16 | a << 5 | b]     # ushr, sli
            a = b
        out += [three(0x4EA01C00, rd, a, a)]
        a = out[0] & 31
    elif w & 0xFFFFFC00 == 0x1E7E0000:                                              # FJCVTZS Wd, Dn; sets the flags
        x, y, z = [i for i in range(9, 18) if i != rd][:3]
        out = [0xA9B40000 | y << 10 | 31 << 5 | x, 0xF9000BE0 | z, 0x3D800BE0 | a,  # stp; str z, [sp, #16]; str qa, [sp, #32]
               0x9E780000 | rn << 5 | x,                                            # fcvtzs x, Dn: right if below 2^63
               0x9E660000 | rn << 5 | y,                                            # fmov y, Dn
               0xD374F800 | y << 5 | z,                                             # ubfx z, y, #52, #11
               0xF110F81F | z << 5,                                                 # cmp z, #1086
               0x54000003 | 9 << 5,                                                 # b.lo over the next 8
               0xD110CC00 | z << 5 | z,                                             # sub z, z, #1075
               0x9240CC00 | y << 5 | x, 0xB24C0000 | x << 5 | x,                    # the mantissa
               0xF100FC1F | z << 5,                                                 # cmp z, #63
               0x9AC02000 | z << 16 | x << 5 | x, 0x9A9F9000 | x << 5 | x,          # lsl x, x, z; csel x, x, xzr, ls
               0xB6000000 | 31 << 19 | 2 << 5 | y,                                  # tbz y, #63, over the next
               0xCB0003E0 | x << 16 | x,                                            # neg x, x
               0x1E620000 | x << 5 | a, 0x9E660000 | a << 5 | z,                    # was it exact? scvtf Da, Wx; fmov z, Da
               0xCA000000 | y << 16 | z << 5 | z, 0xF100001F | z << 5,              # eor z, z, y; cmp z, #0
               0x1A9F07E0 | z, 0x6A00001F | z << 16 | z << 5]                       # cset z, ne; tst z, z
        if rd != 31:
            out.append(0x2A0003E0 | x << 16 | rd)
        out += [0x3DC00BE0 | a, 0xF9400BE0 | z, 0xA8CC0000 | y << 10 | 31 << 5 | x]
        return out + [branch(at + 4 * len(out), back)]
    elif w & 0xFFC0F400 in (0x5F009000, 0x5F001000, 0x5F005000):                    # FMUL, FMLA, FMLS Hd, Hn, Vm.h[i]
        out += [low(b, rm & 15, half), s_h(b, b), s_h(a, rn), s_h(c, rd),
                three(0x5F800000 | w & 0xF000, c, a, b), h_s(rd, c)]
    elif w & 0x9FC0F400 in (0x0F800000, 0x0F804000, 0x2F808000, 0x2F80C000):   # FMLAL(2), FMLSL(2) by element
        high = w >> 29 & 1
        if high != w >> 15 & 1:
            return None
        out += [low(b, rm & 15, half), s_h(b, b)]
        if high and not q:
            out += [0x0E0C0400 | rn << 5 | a, 0x0E217800 | a << 5 | a]          # dup Va.2s, Vn.s[1]
        else:
            out += [(0x4E217800 if high else 0x0E217800) | rn << 5 | a]
        out += [three(0x0F801000 | q | w & 0x4000, rd, a, b)]
    elif w & 0xFFFFFC00 == 0x5E30D800:                                              # FADDP Hd, Vn.2h
        out += [0x0E217800 | rn << 5 | a, 0x7E30D800 | a << 5 | a, h_s(rd, a)]
    elif w & 0xFFFE0000 == 0x9EE20000 and w >> 10 & 63 == 0:                        # SCVTF, UCVTF Hd, Xn: rounds twice
        out += [0x9E620000 | w & 1 << 16 | rn << 5 | a, 0x1E63C000 | a << 5 | rd]
    elif w & 0x9FFFFC00 in (0x0EF9D800, 0x2EF9D800):                                # FRECPE, FRSQRTE: a better estimate
        base = 0x4EA1D800 | w & 1 << 29
        out += [0x0E217800 | rn << 5 | a, base | a << 5 | a]
        if q:
            out += [0x4E217800 | rn << 5 | b, base | b << 5 | b]
        out += [0x0E216800 | a << 5 | a]
        if q:
            out += [0x4E216800 | b << 5 | a]
        out += [three(0x4EA01C00 if q else 0x0EA01C00, rd, a, a)]
    else:
        return None
    a, b, c, d = out[0] & 31, out[0] >> 10 & 31, out[1] & 31, out[1] >> 10 & 31
    out += [0xAD4103E0 | d << 10 | c, 0xACC60000 | b << 10 | 31 << 5 | a]
    return out + [branch(at + 4 * len(out), back)]


def rewrite(w):
    """instructions (uint32 array) -> (new array, {name: how many})"""
    out, stats = w.copy(), {}

    def put(name, mask, new):
        n = int(np.count_nonzero(mask))
        if n:
            out[mask] = new[mask] if isinstance(new, np.ndarray) else u(new)
            stats[name] = stats.get(name, 0) + n

    rn, rt = w & u(0x3E0), w & u(0x1F)
    put('RETAA, RETAB', (w & u(0xFFFFFBFF)) == u(0xD65F0BFF), 0xD65F03C0)
    branch = ((w & u(0xFFDFF81F)) == u(0xD61F081F)) | ((w & u(0xFFDFF800)) == u(0xD71F0800))
    put('BRAA, BLRAA, ...', branch, u(0xD61F0000) | (w & u(0x200000)) | rn)
    op = (w >> u(10)) & u(0x3F)
    put('PAC*, AUT*, XPAC*', ((w & u(0xFFFF0000)) == u(0xDAC10000)) & ((op < 8) | ((op < 18) & (rn == u(0x3E0)))),
        0xD503201F)
    put('PACGA', (w & u(0xFFE0FC00)) == u(0x9AC03000), u(0xD2800000) | rt)

    ldra = (w & u(0xFF200400)) == u(0xF8200400)
    if ldra.any():
        s = w.astype(np.int64)
        imm = ((s >> 22 & 1) << 9 | (s >> 12 & 0x1FF))
        imm = ((imm ^ 0x200) - 0x200) * 8
        near = (imm >= -256) & (imm <= 255)
        back = (w & u(0x800)) != 0
        imm9 = ((imm & 0x1FF) << 12).astype(np.uint32)
        scaled = ((imm & 0x7FFF) >> 3 << 10).astype(np.uint32)
        put('LDRAA, LDRAB', ldra & ~back & (imm >= 0), u(0xF9400000) | scaled | rn | rt)
        put('LDRAA, LDRAB', ldra & ~back & (imm < 0) & near, u(0xF8400000) | imm9 | rn | rt)
        put('LDRAA, LDRAB', ldra & back & near & (rn >> u(5) != rt), u(0xF8400C00) | imm9 | rn | rt)

    size = w & u(0xC0000000)
    put('LDAPR', (w & u(0x3FFFFC00)) == u(0x38BFC000), u(0x08DFFC00) | size | rn | rt)
    put('LDAPUR 0', (w & u(0x3FFFFC00)) == u(0x19400000), u(0x08DFFC00) | size | rn | rt)
    put('STLUR 0', (w & u(0x3FFFFC00)) == u(0x19000000), u(0x089FFC00) | size | rn | rt)
    return out, stats


class CacheFile:
    def __init__(self, path):
        self.path, self.data = path, np.memmap(path, np.uint8, 'r')
        if not bytes(self.data[:15]).startswith(b'dyld_v1  arm64e'):
            sys.exit(path + ': not an arm64e dyld shared cache')
        off, count = struct.unpack('<II', self.read(16, 8))
        self.maps = [struct.unpack('<QQQII', self.read(off + 32 * i, 32)) for i in range(count)]

    def read(self, off, n):
        return bytes(self.data[off:off + n])

    def hashes(self):
        """(offset of the first page hash, number of pages, page size) of the SHA-256 code directory"""
        sig = struct.unpack('<Q', self.read(0x28, 8))[0]
        for i in range(struct.unpack('>I', self.read(sig + 8, 4))[0]):
            blob = sig + struct.unpack('>I', self.read(sig + 12 + 8 * i + 4, 4))[0]
            f = struct.unpack('>9I4B', self.read(blob, 40))
            if f[0] == 0xFADE0C02 and f[10] == 2:
                return blob + f[4], f[7], 1 << f[12]
        sys.exit(self.path + ': no SHA-256 code directory')


def text_sections(files, caves, crypto):
    """(address, file, offset, bytes) of every section of pure instructions; collects the unused space after the
    headers in caves: [address, end, file, offset of the address], and the code and the fingerprint of libcorecrypto"""
    def find(address):
        for f in files:
            for a, size, off, _, _ in f.maps:
                if a <= address < a + size:
                    return f, off + address - a
        return None, 0

    main = files[0]
    table, count = struct.unpack('<II', main.read(0x1C0, 8))
    for i in range(count):
        address, _, _, name = struct.unpack('<QQQI', main.read(table + 32 * i, 28))
        header, name = address, main.read(name, 1024).split(b'\0')[0]
        f, h = find(header)
        if f is None:
            sys.exit('a file of the cache is missing')
        ncmds, size = struct.unpack('<II', f.read(h + 16, 8))
        head, q = f.read(h, 32 + size), 32
        for _ in range(ncmds):
            cmd, length = struct.unpack_from('<II', head, q)
            if cmd == 0x19:
                first, text = 1 << 63, head[q + 8:q + 24].rstrip(b'\0') == b'__TEXT'
                for k in range(struct.unpack_from('<I', head, q + 64)[0]):
                    s = q + 72 + 80 * k
                    address, n = struct.unpack_from('<QQ', head, s + 32)
                    first = min(first, address)
                    if name == b'/usr/lib/system/libcorecrypto.dylib' and text:
                        crypto[head[s:s + 16].rstrip(b'\0')] = (*find(address), n)
                    if struct.unpack_from('<I', head, s + 64)[0] & PURE_INSTRUCTIONS and n >= 4:
                        g, off = find(address)
                        if name.decode().split('/')[-1] in LAST:
                            crypto.setdefault('last', []).append((address, address + n))
                        yield address, g, off, n & ~3
                if text and first < 1 << 63:
                    start, end = header + 32 + size + 31 & ~15, first
                    if end - start >= 64:
                        g, off = find(start)
                        if not g.data[off:off + end - start].any():
                            caves.append([start, end, g, off])
            q += length


class Finder:
    """the nearest cave with at least `need` bytes left; caves only ever get fuller"""

    def __init__(self, caves, need):
        self.caves, self.need, self.starts = caves, need, [c[0] for c in caves]
        # where to look on from boundary i, downwards and upwards; the paths get shorter with use
        self.links = {-1: list(range(len(caves) + 1)), 1: list(range(len(caves) + 1))}

    def walk(self, i, step):
        links, path = self.links[step], []
        while 0 < i if step < 0 else i < len(self.caves):
            at, end, _, _ = self.caves[i - 1 if step < 0 else i]
            if end - at >= self.need:
                break
            path.append(i)
            i = links[i] if links[i] != i else i + step
        for j in path:
            links[j] = i
        return i

    def nearest(self, address):
        i = bisect.bisect(self.starts, address)
        found = [self.caves[k] for k in (self.walk(i, -1) - 1, self.walk(i, 1)) if 0 <= k < len(self.caves)]
        found = [c for c in found if abs(c[0] - address) < (1 << 27) - 4096]    # the reach of a branch
        return min(found, key=lambda c: abs(c[0] - address), default=None)


def place_helpers(sites, caves, longest):
    """yield (site, address to branch to, [(file, offset, instructions)]) for each instruction that gets a helper; if
    there is no room for it within reach, two branches there lead to one farther away and back"""
    big, small = Finder(caves, longest), Finder(caves, 8)

    def take(cave, code):
        out = cave[2], cave[3], code
        cave[0] += 4 * len(code)
        cave[3] += 4 * len(code)
        return out

    for site in sites:
        address, _, _, w = site
        cave = big.nearest(address)
        if cave:
            at = cave[0]
            yield site, at, [take(cave, helper(w, at, address + 4))]
            continue
        relay = small.nearest(address)
        cave = relay and big.nearest(relay[0])
        if cave:
            via, at = relay[0], cave[0]
            code = helper(w, at, via + 4)
            # the caves cannot be the same one: this one has no room for a helper
            yield site, via, [take(relay, [branch(via, at), branch(via + 4, address + 4)]), take(cave, code)]


def branch(at, to):
    return 0x14000000 | (to - at >> 2 & 0x3FFFFFF)


def main():
    args = [a for a in sys.argv[1:] if a != '--write']
    if not args or any(a.startswith('-') for a in args):
        sys.exit(__doc__)
    write = '--write' in sys.argv
    files = [CacheFile(a) for a in args]
    done, stay, total, dirty = {}, {}, 0, {f: set() for f in files}
    handles = {f: open(f.path, 'r+b') if write else None for f in files}
    tables = {f: f.hashes() for f in files}
    if write:  # refuse a file whose hashes are wrong already (checks every page that will change, before changing it)
        verified = {f: set() for f in files}

    list(text_sections(files, [], crypto := {}))
    f, off, n = crypto[b'__text']
    g, at, _ = crypto[b'__fips_hmacs']
    if hmac.new(bytes(1), f.read(off, n), hashlib.sha256).digest() != g.read(at, 32):
        sys.exit('the fingerprint of libcorecrypto.dylib is not as expected')

    def check(f, page):
        start, count, size = tables[f]
        if page >= count or hashlib.sha256(f.read(page * size, size)).digest() != f.read(start + 32 * page, 32):
            sys.exit('%s: the hash of page %d is wrong already' % (f.path, page))

    caves, sites = [], []
    for address, f, off, n in text_sections(files, caves, crypto):
        for at in range(off, off + n, CHUNK * 4):
            old = np.frombuffer(f.data[at:min(at + CHUNK * 4, off + n)].tobytes(), '<u4')
            new, stats = rewrite(old)
            total += len(old)
            for k, v in stats.items():
                done[k] = done.get(k, 0) + v
            for k, mask in left(new):
                stay[k] = stay.get(k, 0) + int(np.count_nonzero(mask))
            # Some of these sections contain tables, too. A word there can look like an instruction with many operand
            # bits by chance, so helpers are only for places without words that cannot be instructions (bits 28:25
            # are 0 to 3; AMX is the exception) among the 16 before and after.
            data = (((new >> u(25)) & u(15)) < 4) & ((new & u(0xFFFFFC00)) != u(0x201000))
            table = np.concatenate(([0], np.cumsum(data)))
            index = np.arange(len(new))
            code = table[np.minimum(index + 17, len(new))] == table[np.maximum(index - 16, 0)]
            atomic = ((new & u(0x3B200C00)) == u(0x38200000)) | ((new & u(0x3FA07C00)) == u(0x08A07C00))
            half = (((new & u(0x7F600000)) == u(0x1E600000)) & ((new & u(0x00800000)) != 0)) | \
                ((new & u(0xFFC00000)) == u(0x1FC00000)) | ((new & u(0x9F60C400)) == u(0x0E400400)) | \
                ((new & u(0x9F7E0C00)) == u(0x0E780800)) | ((new & u(0xDFFFFC00)) == u(0x5E79D800)) | \
                ((new & u(0xBFC00400)) == u(0x0F000000)) | ((new & u(0xFF000000)) == u(0xCE000000)) | \
                ((new & u(0xFFFFFC00)) == u(0x1E7E0000)) | ((new & u(0x9FE0FC00)) == u(0x0E809400)) | \
                ((new & u(0x9F800400)) == u(0x0F800000)) | ((new & u(0xFF800400)) == u(0x5F000000)) | \
                ((new & u(0xFFFFFC00)) == u(0x5E30D800)) | ((new & u(0xFFFEFC00)) == u(0x9EE20000))
            for i in np.nonzero((atomic | half) & code)[0].tolist():
                sites.append((address + at - off + 4 * i, f, at + 4 * i, int(new[i])))
            changed = np.nonzero(old != new)[0]
            if write and len(changed):
                size = tables[f][2]
                for page in np.unique((at + 4 * changed) // size).tolist():
                    if page not in verified[f]:
                        check(f, page)
                        verified[f].add(page)
                    dirty[f].add(page)
                handles[f].seek(at)
                handles[f].write(new.tobytes())
    sites.sort(key=lambda x: x[0])
    room = sum(c[1] - c[0] for c in caves)

    def patch(f, off, words):
        size = tables[f][2]
        for page in range(off // size, (off + 4 * len(words) - 1) // size + 1):
            if page not in verified[f]:
                check(f, page)
                verified[f].add(page)
            dirty[f].add(page)
        handles[f].seek(off)
        handles[f].write(struct.pack('<%dI' % len(words), *words))

    def fingerprint():
        f, off, n = crypto[b'__text']
        if write:
            handles[f].flush()
        with open(f.path, 'rb') as x:
            x.seek(off)
            return hmac.new(bytes(1), x.read(n), hashlib.sha256).digest()

    helpers = used = halves = relays = important = 0
    # what the kernel cannot emulate comes before what it can
    caves.sort(key=lambda c: c[0])
    sites = [x for x in sites if helper(x[3], 0, 0)]
    groups = {(last, atomic): [] for last in (False, True) for atomic in (False, True)}
    for x in sites:
        last = any(a <= x[0] < b for a, b in crypto['last'])
        groups[last, x[3] >> 25 & 7 != 7].append(x)
    placed = itertools.chain.from_iterable(place_helpers(group, caves, 48 if atomic else 112)
                                           for (_, atomic), group in sorted(groups.items()))
    for (address, f, off, w), at, parts in placed:
        helpers += 1
        relays += len(parts) > 1
        used += sum(4 * len(code) for _, _, code in parts)
        if w >> 25 & 7 == 7:
            halves += 1
            important += not any(a <= address < b for a, b in crypto['last'])
        else:
            stay['CAS' if w & 0x3FA07C00 == 0x08A07C00 else 'LDADD, SWP, ... (atomic)'] -= 1
        if write:
            for part in parts:
                patch(*part)
            patch(f, off, [branch(address, at)])
    if write:
        f, off, _ = crypto[b'__fips_hmacs']
        patch(f, off, struct.unpack('<8I', fingerprint()))
        for f, h in handles.items():
            h.flush()
            start, _, size = tables[f]
            with open(f.path, 'rb') as r:
                for page in sorted(dirty[f]):
                    r.seek(page * size)
                    digest = hashlib.sha256(r.read(size)).digest()
                    h.seek(start + 32 * page)
                    h.write(digest)
            h.close()
            print('%s: %d pages rewritten' % (f.path, len(dirty[f])))
    print('%d instructions; %s:' % (total, 'replaced' if write else 'can be replaced'))
    for k, v in sorted(done.items(), key=lambda x: -x[1]):
        print('  %10d  %s' % (v, k))
    print('  %10d  atomic and %d vector instructions through helpers (%d KB of the %d KB after the headers)' %
          (helpers - halves, halves, used >> 10, room >> 10))
    print('  %10d  of these through relays' % relays)
    print('no room for instructions the kernel does not emulate: %d in %s; %d elsewhere' %
          (len(groups[True, False]) - halves + important, ', '.join(LAST[:2]), len(groups[False, False]) - important))
    print('left to the kernel:')
    for k, v in sorted(stay.items(), key=lambda x: -x[1]):
        if v:
            print('  %10d  %s' % (v, k))


if __name__ == '__main__':
    main()
