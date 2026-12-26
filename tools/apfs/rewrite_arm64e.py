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

libcorecrypto.dylib is left alone: its self test compares its code with a fingerprint, and launchd stops when that fails.

Atomic instructions (LDADD, CAS, SWP, ...) need a loop and stay as they are. Only sections that the linker marked as
pure instructions are touched. The page hashes are updated because the kernel checks pages against them; Apple's
signature over the hashes is broken by that, so only kernels that do not verify it accept the file.
"""
import hashlib
import struct
import sys

import numpy as np

PURE_INSTRUCTIONS = 0x80000000
CHUNK = 1 << 20  # instructions at a time
UNTOUCHED = (b'/usr/lib/system/libcorecrypto.dylib',)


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


def text_sections(files):
    """(file, offset, bytes) of every section of pure instructions"""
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
        if main.read(name, 1024).split(b'\0')[0] in UNTOUCHED:
            continue
        f, h = find(address)
        if f is None:
            sys.exit('a file of the cache is missing')
        ncmds, size = struct.unpack('<II', f.read(h + 16, 8))
        head, q = f.read(h, 32 + size), 32
        for _ in range(ncmds):
            cmd, length = struct.unpack_from('<II', head, q)
            if cmd == 0x19:
                for k in range(struct.unpack_from('<I', head, q + 64)[0]):
                    s = q + 72 + 80 * k
                    address, n = struct.unpack_from('<QQ', head, s + 32)
                    if struct.unpack_from('<I', head, s + 64)[0] & PURE_INSTRUCTIONS and n >= 4:
                        g, off = find(address)
                        yield g, off, n & ~3
            q += length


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

    def check(f, page):
        start, count, size = tables[f]
        if page >= count or hashlib.sha256(f.read(page * size, size)).digest() != f.read(start + 32 * page, 32):
            sys.exit('%s: the hash of page %d is wrong already' % (f.path, page))

    for f, off, n in text_sections(files):
        for at in range(off, off + n, CHUNK * 4):
            old = np.frombuffer(f.data[at:min(at + CHUNK * 4, off + n)].tobytes(), '<u4')
            new, stats = rewrite(old)
            total += len(old)
            for k, v in stats.items():
                done[k] = done.get(k, 0) + v
            for k, mask in left(new):
                stay[k] = stay.get(k, 0) + int(np.count_nonzero(mask))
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
    if write:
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
    print('left to the kernel:')
    for k, v in sorted(stay.items(), key=lambda x: -x[1]):
        if v:
            print('  %10d  %s' % (v, k))


if __name__ == '__main__':
    main()
