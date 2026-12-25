#!/usr/bin/env python3
"""Let WindowServer of macOS 13.5 (22G74) run without a GPU: change two instructions of SkyLight in YOUR OWN extracted
copy of the dyld shared cache, in place, and the hashes of the pages they are on.

  patch_skylight.py DYLD_SHARED_CACHE_ARM64E [--undo] [--list]

1. WSSystemCanCompositeWithMetal gives up after 30 s without a Metal device; now it goes on, and SkyLight uses its own
   software compositor.
2. WSCAWindowBacking::UpdateFlatteningIfNeeded pre-draws idle windows on the GPU, which crashes WindowServer (a null
   pointer) about a minute after the login screen appears; now it never does.

The page hashes are updated because the kernel checks pages against them. Apple's signature over those hashes is
broken by that; only kernels that do not verify it, like this repository's, accept the file. Any other version of the
cache is refused. --list prints "offset old new" (hexadecimal) for each change instead of writing.
"""
import hashlib
import os
import struct
import sys

PATCHES = (  # unslid address, old instruction, new instruction
    (0x18541ABC4, 0xD2800000, 0x1400000F),  # mov x0, #0             -> b 0x18541ac00
    (0x1852EB2F8, 0x370001E8, 0x1400000F),  # tbnz w8, #0, 0x1852eb334 -> b 0x1852eb334
)


def u32(f, off, big=False):
    f.seek(off)
    return struct.unpack('>I' if big else '<I', f.read(4))[0]


def changes(f, undo):
    """yield (file offset, old bytes, new bytes); the hashes last"""
    f.seek(0)
    header = f.read(0x38)
    if not header.startswith(b'dyld_v1  arm64e'):
        sys.exit('not an arm64e dyld shared cache')
    map_off, map_count = struct.unpack_from('<II', header, 16)
    sig_off = struct.unpack_from('<Q', header, 0x28)[0]
    f.seek(map_off)
    maps = [struct.unpack('<QQQII', f.read(32)) for _ in range(map_count)]
    # the code directory with the SHA-256 page hashes
    if u32(f, sig_off, True) != 0xFADE0CC0:
        sys.exit('no code signature at 0x%x' % sig_off)
    cd = None
    for i in range(u32(f, sig_off + 8, True)):
        blob = sig_off + u32(f, sig_off + 12 + 8 * i + 4, True)
        if u32(f, blob, True) == 0xFADE0C02:
            f.seek(blob)
            fields = struct.unpack('>9I4B', f.read(40))
            if fields[10] == 2:  # hashType: SHA-256
                cd = blob
                hash_off, code_slots, page = fields[4], fields[7], 1 << fields[12]
    if cd is None:
        sys.exit('no SHA-256 code directory')
    pages = {}
    for address, old, new in PATCHES:
        if undo:
            old, new = new, old
        off = next((fo + address - a for a, size, fo, _, _ in maps if a <= address < a + size), None)
        found = u32(f, off) if off is not None else None
        if found == new:
            print('0x%x: done already' % address, file=sys.stderr)
            continue
        if found != old:
            sys.exit('0x%x: found %s instead of %08x: not the cache of macOS 13.5 (22G74)?' %
                     (address, 'nothing' if found is None else '%08x' % found, old))
        n = off // page
        if n not in pages:
            f.seek(n * page)
            pages[n] = bytearray(f.read(page))
        struct.pack_into('<I', pages[n], off % page, new)
        yield off, struct.pack('<I', old), struct.pack('<I', new)
    for n, data in pages.items():
        if n >= code_slots:
            sys.exit('page %d has no hash' % n)
        slot = cd + hash_off + 32 * n
        f.seek(n * page)
        before = hashlib.sha256(f.read(page)).digest()
        f.seek(slot)
        if f.read(32) != before:
            sys.exit('the hash of page %d is wrong already' % n)
        yield slot, before, hashlib.sha256(data).digest()


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    options = set(sys.argv[1:]) - set(args)
    if len(args) != 1 or options - {'--undo', '--list'}:
        sys.exit(__doc__)
    with open(args[0], 'rb') as f:
        todo = list(changes(f, '--undo' in options))  # everything is checked before anything is written
    if '--list' in options:
        for off, old, new in todo:
            print('%x %s %s' % (off, old.hex(), new.hex()))
        return
    with open(args[0], 'r+b') as f:
        for off, _, new in todo:
            f.seek(off)
            f.write(new)
        f.flush()
        os.fsync(f.fileno())
    print('%d changes written' % len(todo))


if __name__ == '__main__':
    main()
