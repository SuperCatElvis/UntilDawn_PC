#!/usr/bin/env python3
"""Write the program icon of an existing UntilDawn.exe (its icon resources, unchanged) as an .ico file.
   python source/tools/extract_icon.py UntilDawn.exe out.ico"""
import struct, sys

def resources(path):
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    ns = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
    secs = [struct.unpack_from('<4I', d, pe + 24 + opt + i * 40 + 8) for i in range(ns)]   # vsize, vaddr, rawsize, rawoff
    def off(rva):
        for vs, va, rs, ro in secs:
            if va <= rva < va + max(vs, rs): return ro + rva - va
        sys.exit('bad resource address')
    base = off(struct.unpack_from('<I', d, pe + 24 + 112 + 2 * 8)[0])
    out = {}
    def walk(o, key):
        nn, ni = struct.unpack_from('<2H', d, base + o + 12)
        for i in range(nn + ni):
            name, sub = struct.unpack_from('<2I', d, base + o + 16 + i * 8)
            if sub & 0x80000000: walk(sub & 0x7fffffff, key + (name,))
            else:
                rva, size = struct.unpack_from('<2I', d, base + sub)
                out[key + (name,)] = d[off(rva):off(rva) + size]
    walk(0, ())
    return out

r = resources(sys.argv[1])
groups = sorted(k for k in r if k[0] == 14)          # RT_GROUP_ICON
if not groups: sys.exit('no icon in ' + sys.argv[1])
g = r[groups[0]]; n = struct.unpack_from('<H', g, 4)[0]
head, data, at = g[:6], b'', 6 + 16 * n
for i in range(n):
    e = g[6 + 14 * i: 20 + 14 * i]; ident = struct.unpack_from('<H', e, 12)[0]
    img = next(v for k, v in r.items() if k[0] == 3 and k[1] == ident)   # RT_ICON
    head += e[:8] + struct.pack('<2I', len(img), at); data += img; at += len(img)
open(sys.argv[2], 'wb').write(head + data)
print('%s: %d images, %d bytes' % (sys.argv[2], n, 6 + 16 * n + len(data)))
