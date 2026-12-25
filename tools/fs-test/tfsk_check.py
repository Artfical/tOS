#!/usr/bin/env python3
"""Looks at a tFS image without the driver's code: every block and inode in use belongs to one file and is marked, nothing else is, and the free counts agree.

    tfsk_check.py IMG             exit status 0 = in order
    tfsk_check.py IMG --faults    after a disk with errors: space may be lost, but nothing may be used twice or point outside
    tfsk_check.py IMG --share N   damages it on purpose: N blocks of files become other files' blocks (what two programs writing at once did before 0.9.182)
"""
import struct, sys

B = 4096
f = open(sys.argv[1], 'r+b')


def block(n):
    f.seek(n * B)
    return f.read(B)


sb = block(1)
magic, version, total, free, ninodes, finodes, ibmp, bbmp, table, root = struct.unpack_from('<IIQQIIIIII', sb)
assert magic == 0x54465301, 'not a tFS'
first = table + 65536 // 16
errors, owner, inodes, direct = [], {}, {1, 2, 3}, []


def inode(i):
    b = block(table + (i - 1) // 16)[(i - 1) % 16 * 256:][:256]      # they are counted from 1
    mode, uid, gid, links, size, at, mt, ct, flags, pad, blocks = struct.unpack_from('<HHHHIIIIHHI', b)
    return mode, links, size, struct.unpack_from('<12I', b, 32), b[32:92], struct.unpack_from('<II', b, 92)


def take(b, who):
    if not b:
        return
    if b < first or b >= total:
        errors.append('%s: block %d is not in the data' % (who, b))
    elif b in owner:
        errors.append('block %d belongs to %s and to %s' % (b, owner[b], who))
    owner[b] = who


def blocks_of(i, who):
    mode, links, size, d, inline, (ind, dbl) = inode(i)
    out = {}
    if size > 60:
        for k, b in enumerate(d):
            take(b, who)
            if b and not mode >> 12 & 2:
                direct.append((i, k, b))
            out[k] = b
    if ind:
        take(ind, who + ' (table)')
        for k, b in enumerate(struct.unpack('<1024I', block(ind))):
            take(b, who); out[12 + k] = b
    if dbl:
        take(dbl, who + ' (table)')
        for j, t in enumerate(struct.unpack('<1024I', block(dbl))):
            if t:
                take(t, who + ' (table)')
                for k, b in enumerate(struct.unpack('<1024I', block(t))):
                    take(b, who); out[1036 + j * 1024 + k] = b
    return mode, size, out


def folder(i, path):
    mode, size, bl = blocks_of(i, path or '/')
    data = b''.join(block(bl[k]) for k in range((size + B - 1) // B))[:size]
    for o in range(0, size - 263, 264):
        ino, elen, nlen, typ = struct.unpack_from('<IHHB', data, o)
        name = data[o + 9:o + 9 + nlen]
        if not ino or name in (b'.', b'..'):
            continue
        who = path + '/' + name.decode('latin1')
        if ino in inodes:
            errors.append('%s: inode %d is used twice' % (who, ino)); continue
        inodes.add(ino)
        m = inode(ino)
        if m[1] < 1:                              # (volumes of version 1 have one too many)
            errors.append('%s: %d links' % (who, m[1]))
        if m[0] >> 12 & 2:
            folder(ino, who)
        else:
            blocks_of(ino, who)


folder(root, '')
if '--share' in sys.argv:
    n = int(sys.argv[-1])
    small = [d for d in direct if d[1] < 12]
    for a, b in zip(small[:n], small[-n:]):
        if a[0] != b[0]:
            f.seek((table + (b[0] - 1) // 16) * B + (b[0] - 1) % 16 * 256 + 32 + 4 * b[1]); f.write(struct.pack('<I', a[2]))
    print('shared', n); sys.exit(0)

used = set(range(first)) | set(owner)
bits = b''.join(block(bbmp + i) for i in range((total + B * 8 - 1) // (B * 8)))
for b in range(total):
    m = bits[b >> 3] >> (b & 7) & 1
    if m and b not in used: errors.append('block %d is marked, nobody has it' % b)
    if not m and b in used: errors.append('block %d (%s) is not marked' % (b, owner.get(b)))
im = block(ibmp)
for i in range(1, 32769):
    m = im[(i - 1) >> 3] >> ((i - 1) & 7) & 1
    if m != (i in inodes): errors.append('inode %d: marked %d, in use %d' % (i, m, i in inodes))
if free != total - len(used): errors.append('free blocks: %d said, %d are' % (free, total - len(used)))
if finodes != 32768 - len(inodes): errors.append('free inodes: %d said, %d are' % (finodes, 32768 - len(inodes)))
if '--faults' in sys.argv: errors = [e for e in errors if 'belongs to' in e or 'not in the data' in e or 'is not marked' in e or 'used twice' in e or 'marked 0' in e]
print('version %d, %d blocks and %d inodes in use, %d errors' % (version, len(owner), len(inodes), len(errors)))
for e in errors[:8]: print('  ' + e)
sys.exit(bool(errors))
