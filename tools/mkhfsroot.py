#!/usr/bin/env python3
"""Build a small, read-only-style HFS+ root image from a directory, without mounting.

  mkhfsroot.py DIR OUT.img [--size 8M] [--name BCM2711Root] [--journal] [--meta META.json]

For bring-up and tests: directories, regular files and symlinks with ASCII names;
no hard links or xattrs. Everything is owned by root, unless
--meta names a JSON file {path: [mode, uid, gid]} (tools/apfs/extract.py writes it). --journal: a journal that the
kernel initializes at the first mount (Apple's fsck needs one on a mounted root).
Check the result with: fsck.hfsplus -n OUT.img
"""
import argparse, json, os, shutil, struct, sys, time

BLOCK = 4096
NODE = 16384
JOURNAL = 8 << 20
EPOCH = 2082844800		# 1904 -> 1970


def u16(v): return struct.pack('>H', v)
def u32(v): return struct.pack('>I', v)
def u64(v): return struct.pack('>Q', v)


def utf16(name):
    return name.encode('utf-16-be')


def fork(size, extents, clump=BLOCK):
    """HFSPlusForkData: extents = [(start, count)], up to 8."""
    total = sum(c for _, c in extents)
    ext = b''.join(u32(s) + u32(c) for s, c in extents)
    ext += bytes(8 * (8 - len(extents)))
    return u64(size) + u32(clump) + u32(total) + ext


def cat_key(parent, name):
    n = utf16(name)
    body = u32(parent) + u16(len(name)) + n
    return u16(len(body)) + body


def sort_key(parent, name):
    # FastUnicodeCompare folds case; ASCII lower-casing is enough for test roots.
    return (parent, name.lower())


def perms(mode, uid=0, gid=0):
    return u32(uid) + u32(gid) + bytes([0, 0]) + u16(mode) + u32(0)


def folder_rec(cnid, valence, now, meta=(0o755, 0, 0)):
    return (u16(1) + u16(0) + u32(valence) + u32(cnid) + u32(now) * 4 + u32(0) +
            perms(0o40000 | meta[0], *meta[1:]) + bytes(16) + bytes(16) + u32(0) + u32(0))


def file_rec(cnid, size, extents, now, meta, link=False):
    return (u16(2) + u16(2) + u32(0) + u32(cnid) + u32(now) * 4 + u32(0) +
            perms((0o120000 if link else 0o100000) | meta[0], *meta[1:]) + (b'slnkrhap' if link else bytes(8)) + bytes(8) + bytes(16) + u32(0) + u32(0) +
            fork(size, extents) + fork(0, []))


def thread_rec(kind, parent, name):
    return u16(kind) + u16(0) + u32(parent) + u16(len(name)) + utf16(name)


def btree_header_node(node_size, depth, root, nleaf, first, last, total, free,
                      max_key, attrs, key_cmp=0):
    desc = u32(0) + u32(0) + bytes([1, 0]) + u16(3) + u16(0)
    hdr = (u16(depth) + u32(root) + u32(nleaf) + u32(first) + u32(last) + u16(node_size) +
           u16(max_key) + u32(total) + u32(free) + u16(0) + u32(node_size * 1) + bytes([0, key_cmp]) +
           u32(attrs) + bytes(64))
    assert len(hdr) == 106
    user = bytes(128)
    map_off = 14 + 106 + 128
    map_len = node_size - map_off - 8
    bitmap = bytearray(map_len)
    for n in range(total - free):
        bitmap[n // 8] |= 0x80 >> (n % 8)
    node = bytearray(node_size)
    node[:14] = desc
    node[14:14 + 106] = hdr
    node[120:248] = user
    node[map_off:map_off + map_len] = bitmap
    offs = [14, 14 + 106, 14 + 106 + 128, map_off + map_len]
    for i, o in enumerate(offs):
        struct.pack_into('>H', node, node_size - 2 * (i + 1), o)
    return bytes(node)


def tree_node(node_size, records, height=1, flink=0, blink=0):
    """A leaf (height 1) or index node."""
    node = bytearray(node_size)
    node[:14] = u32(flink) + u32(blink) + bytes([0xff if height == 1 else 0, height]) + u16(len(records)) + u16(0)
    off = 14
    offs = []
    for r in records:
        assert off + len(r) + 2 * (len(records) + 1) <= node_size
        node[off:off + len(r)] = r
        offs.append(off)
        off += len(r)
    offs.append(off)
    for i, o in enumerate(offs):
        struct.pack_into('>H', node, node_size - 2 * (i + 1), o)
    return bytes(node)


def btree_nodes(node_size, records):
    """Nodes 1.. of a B-tree with the sorted (key, data) records: (nodes, depth, root, last leaf)."""
    nodes, depth, first = [], 0, 1
    level = [k + d + bytes(len(k + d) & 1) for k, d in records]
    keys = [k for k, _ in records]
    while True:
        depth += 1
        groups, room = [[]], node_size - 14 - 2
        for i, r in enumerate(level):
            if len(r) + 2 > room:
                groups.append([])
                room = node_size - 14 - 2
            groups[-1].append(i)
            room -= len(r) + 2
        for n, g in enumerate(groups):
            nodes.append(tree_node(node_size, [level[i] for i in g], depth,
                                   first + n + 1 if n + 1 < len(groups) else 0, first + n - 1 if n else 0))
        if depth == 1:
            last_leaf = len(groups)
        if len(groups) == 1:
            return nodes, depth, first, last_leaf
        keys = [keys[g[0]] for g in groups]
        level = [k + u32(first + n) for n, k in enumerate(keys)]
        first += len(groups)


def catalog(entries, files, children, root_dir, volname, now):
    """The sorted (key, data) records."""
    recs = [((1, volname), folder_rec(2, children[root_dir], now)), ((2, ''), thread_rec(3, 1, volname))]
    for cnid, parent, name, is_dir, length, mode, path in entries:
        if is_dir:
            body = folder_rec(cnid, children[path], now, mode)
        else:
            body = file_rec(cnid, length, [files[cnid]], now, mode, os.path.islink(path))
        recs.append(((parent, name), body))
        recs.append(((cnid, ''), thread_rec(3 if is_dir else 4, parent, name)))
    recs.sort(key=lambda r: sort_key(*r[0]))
    return [(cat_key(*k), d) for k, d in recs]


def build(root_dir, size, volname, out, journal=False, meta={}):
    """Write the image to the file object out. File data is copied in pieces, the rest of the image stays sparse."""
    now = int(time.time()) + EPOCH
    total_blocks = size // BLOCK
    entries = []		# (cnid, parent, name, is_dir, length|None, mode, path|bytes)
    ids = {root_dir: 2}
    next_id = [16]
    children = {root_dir: 0}

    def walk(d):
        for name in sorted(os.listdir(d)):
            p = os.path.join(d, name)
            assert name.isascii(), p
            name = name.replace(':', '/')		# as the kernel stores it
            owner = meta.get(os.path.relpath(p, root_dir))
            cnid = next_id[0]
            next_id[0] += 1
            parent = ids[d]
            children[d] += 1
            if os.path.islink(p):
                entries.append([cnid, parent, name, False, len(os.readlink(p)), owner or (0o755, 0, 0), p])
            elif os.path.isdir(p):
                ids[p] = cnid
                children[p] = 0
                entries.append([cnid, parent, name, True, None, owner or (0o755, 0, 0), p])
                walk(p)
            else:
                entries.append([cnid, parent, name, False, os.stat(p).st_size, owner or (os.stat(p).st_mode & 0o777, 0, 0), p])
    walk(root_dir)
    if journal:
        for name, length in (('.journal', JOURNAL), ('.journal_info_block', BLOCK)):
            entries.append([next_id[0], 2, name, False, length, (0, 0, 0), b''])
            next_id[0] += 1
            children[root_dir] += 1

    # layout: block 0 header, then allocation file, extents file, catalog file, file data
    bitmap_blocks = (total_blocks // 8 + BLOCK - 1) // BLOCK
    alloc_start = 1
    ext_start = alloc_start + bitmap_blocks
    ext_blocks = NODE // BLOCK
    cat_start = ext_start + ext_blocks
    # size the catalog with placeholder extents, the records do not change size
    count = len(btree_nodes(NODE, catalog(entries, {e[0]: (0, 0) for e in entries}, children, root_dir, volname, now))[0])
    cat_nodes = max(4, count + 1)
    cat_blocks = cat_nodes * NODE // BLOCK
    nxt = cat_start + cat_blocks
    files = {}
    for e in entries:
        if not e[3]:
            n = max(1, (e[4] + BLOCK - 1) // BLOCK)
            files[e[0]] = (nxt, n)
            nxt += n
    used = nxt
    assert used + 1 <= total_blocks, 'image too small'

    recs = catalog(entries, files, children, root_dir, volname, now)
    nodes, depth, root, last_leaf = btree_nodes(NODE, recs)
    assert len(nodes) == count
    max_key = 516
    cat = (btree_header_node(NODE, depth, root, len(recs), 1, last_leaf, cat_nodes, cat_nodes - 1 - count, max_key, 6, 0xcf) +
           b''.join(nodes) + bytes(NODE * (cat_nodes - 1 - count)))
    extfile = btree_header_node(NODE, 0, 0, 0, 0, 0, 1, 0, 10, 4, 0)
    # extents overflow file: one header node, no records
    extfile = btree_header_node(NODE, 0, 0, 0, 0, 0, 1, 0, 10, 4, 0)

    def put(offset, data):
        out.seek(offset)
        out.write(data)

    out.truncate(size)
    # allocation bitmap: everything below `used` plus the last block (alternate header)
    bm = bytearray(bitmap_blocks * BLOCK)
    for b in list(range(used)) + [total_blocks - 1]:
        bm[b // 8] |= 0x80 >> (b % 8)
    put(alloc_start * BLOCK, bm)
    put(ext_start * BLOCK, extfile)
    put(cat_start * BLOCK, cat)
    for e in entries:
        if not e[3]:
            out.seek(files[e[0]][0] * BLOCK)
            if e[6] == b'':
                continue
            if os.path.islink(e[6]):
                out.write(os.readlink(e[6]).encode())
                continue
            with open(e[6], 'rb') as f:
                shutil.copyfileobj(f, out, 1 << 22)

    attributes, version, info_block = 0x100, b'10.0', 0
    if journal:
        (jstart, _), (info_block, _) = files[entries[-2][0]], files[entries[-1][0]]
        # JournalInfoBlock: in this file system, needs init
        put(info_block * BLOCK, u32(1 | 4) + bytes(32) + u64(jstart * BLOCK) + u64(JOURNAL))
        attributes, version = 0x2100, b'HFSJ'

    nfiles = sum(1 for e in entries if not e[3])
    nfolders = sum(1 for e in entries if e[3])
    vh = (b'H+' + u16(4) + u32(attributes) + version + u32(info_block) +
          u32(now) * 4 + u32(nfiles) + u32(nfolders) + u32(BLOCK) + u32(total_blocks) +
          u32(total_blocks - used - 1) + u32(used) + u32(BLOCK) + u32(BLOCK) +
          u32(next_id[0]) + u32(1) + u64(1) + bytes(32) +
          fork(len(bm), [(alloc_start, bitmap_blocks)]) +
          fork(len(extfile), [(ext_start, ext_blocks)], NODE) +
          fork(len(cat), [(cat_start, cat_blocks)], NODE) +
          fork(0, []) + fork(0, []))
    vh += bytes(512 - len(vh))
    put(1024, vh)
    put(size - 1024, vh)


def parse_size(s):
    mult = {'K': 1 << 10, 'M': 1 << 20, 'G': 1 << 30}
    return int(s[:-1]) * mult[s[-1].upper()] if s[-1].upper() in mult else int(s)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('dir')
    ap.add_argument('out')
    ap.add_argument('--size', default='8M')
    ap.add_argument('--name', default='BCM2711Root')
    ap.add_argument('--journal', action='store_true')
    ap.add_argument('--meta')
    a = ap.parse_args()
    meta = json.load(open(a.meta)) if a.meta else {}
    size = parse_size(a.size) // BLOCK * BLOCK
    with open(a.out, 'wb') as f:
        build(a.dir.rstrip('/'), size, a.name, f, a.journal, meta)
    print(f'{a.out}: {size} bytes')
