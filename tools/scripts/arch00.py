#!/usr/bin/env python3
"""LithTech Jupiter .Arch00 (LTAR v3) lister / extractor (F.E.A.R. 1 and its expansions).

  arch00.py list    FEAR.Arch00 [pattern]
  arch00.py extract FEAR.Arch00 OUTDIR [pattern ...]     (pattern: fnmatch, case-insensitive, on the full path)

Layout: 48-byte header ("LTAR", version 3, name-table size, folder count, file count, 3 x u32, 16-byte hash),
name table, file entries (u32 name, u64 offset, u64 stored size, u64 size, u32 compressed) and folder entries
(u32 name, u32 first child folder, u32 next sibling, u32 file count). Files are stored folder by folder in
folder-table order.
"""
import fnmatch
import os
import struct
import sys
import zlib


def read_archive(path):
    f = open(path, 'rb')
    h = f.read(48)
    if h[:4] != b'LTAR':
        raise SystemExit(f'{path}: not an LTAR archive')
    ver, names_size, folders, files = struct.unpack_from('<4I', h, 4)
    if ver != 3:
        raise SystemExit(f'{path}: LTAR version {ver} not supported')
    names = f.read(names_size)

    def name(off):
        end = names.index(b'\0', off)
        return names[off:end].decode('latin-1')

    fe = [struct.unpack('<IQQQI', f.read(32)) for _ in range(files)]
    de = [struct.unpack('<4I', f.read(16)) for _ in range(folders)]
    out = []
    idx = 0
    for dname, _child, _next, count in de:
        folder = name(dname).replace('\\', '/').strip('/')
        for _ in range(count):
            n, off, stored, size, comp = fe[idx]
            idx += 1
            full = (folder + '/' if folder else '') + name(n)
            out.append((full, off, stored, size, comp))
    return f, out


def main(argv):
    if len(argv) < 2 or argv[0] not in ('list', 'extract'):
        print(__doc__)
        return 2
    f, entries = read_archive(argv[1])
    if argv[0] == 'list':
        pats = [p.lower() for p in argv[2:]] or ['*']
        for full, off, stored, size, comp in entries:
            if any(fnmatch.fnmatch(full.lower(), p) for p in pats):
                print(f'{size:12d} {"z" if comp else " "} {full}')
        return 0
    outdir = argv[2]
    pats = [p.lower() for p in argv[3:]] or ['*']
    n = 0
    for full, off, stored, size, comp in entries:
        if not any(fnmatch.fnmatch(full.lower(), p) for p in pats):
            continue
        f.seek(off)
        data = f.read(stored)
        if comp:
            data = zlib.decompress(data)
        if len(data) != size:
            raise SystemExit(f'{full}: size {len(data)} != {size}')
        dst = os.path.join(outdir, *full.split('/'))
        os.makedirs(os.path.dirname(dst) or '.', exist_ok=True)
        with open(dst, 'wb') as o:
            o.write(data)
        n += 1
    print(f'extracted {n} files to {outdir}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
