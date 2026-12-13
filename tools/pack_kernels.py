#!/usr/bin/env python3
# pack_kernels.py <kernels dir> <out tg_kernels.bin> : packs tg_sm<XX>.cubin and tg_compute_<XX>.ptx into one file.
# Format: "TGK1", u32 count, count x {u32 kind (0 cubin, 1 ptx), u32 arch, u32 size, u32 offset}, then the images.
import os, re, struct, sys
src, out = sys.argv[1], sys.argv[2]
items = []
for f in sorted(os.listdir(src)):
    m = re.match(r'tg_sm(\d+)\.cubin$', f) or re.match(r'tg_compute_(\d+)\.ptx$', f)
    if not m:
        continue
    items.append((0 if f.endswith('.cubin') else 1, int(m.group(1)), open(os.path.join(src, f), 'rb').read()))
items.sort(key=lambda x: (x[0], x[1]))
off = 8 + 16 * len(items)
hdr, body = b'TGK1' + struct.pack('<I', len(items)), b''
for kind, arch, data in items:
    hdr += struct.pack('<IIII', kind, arch, len(data), off + len(body))
    body += data
open(out, 'wb').write(hdr + body)
print('%d images, %d bytes -> %s' % (len(items), len(hdr) + len(body), out))
for kind, arch, data in items:
    print('  %s %d %d' % ('cubin sm' if kind == 0 else 'ptx compute', arch, len(data)))
