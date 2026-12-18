#!/usr/bin/env python3
"""Cut every QNN context binary out of a BoltNN model file or delegate blob.

Works on V30 .ptl payloads, DET_ENC_V81 and the V31/V32 .pte programs (two
HexagonRpcBackend delegates each). A context binary starts with the big-endian
words 00000002 0000000{2,3} 00000000 0000000{0,1} and is preceded by its u32 (LE)
length. In the v3 header (QNN 2.25) three little-endian u64s follow the 16-byte
magic: info_size, backend_offset, backend_size, with backend_offset + backend_size == length.
The v2 header (QNN 2.19, DET_ENC_V81) has no size fields.

  python3 boltnn_extract_ctx.py <model.pte|.ptl|blob.bin> <out_prefix>
  (a .ptl is a zip: its members are searched in turn, e.g. DET_ENC_V81.ptl -> archive/data.pkl)
  -> <out_prefix>_d0.ctx, <out_prefix>_d1.ctx, ...

The resulting .ctx files load with qnn-net-run --retrieve_context (QNN SDK, HTP backend).
"""
import re, struct, sys, zipfile

if zipfile.is_zipfile(sys.argv[1]):
    with zipfile.ZipFile(sys.argv[1]) as z:
        d = b''.join(z.read(i) for i in z.namelist())
else:
    d = open(sys.argv[1], 'rb').read()
n = 0
for m in re.finditer(rb'\x00\x00\x00\x02\x00\x00\x00[\x02\x03]\x00\x00\x00\x00\x00\x00\x00[\x00\x01]', d):
    o = m.start()
    if o < 4:
        continue
    L = struct.unpack_from('<I', d, o - 4)[0]
    if not (0 < L <= len(d) - o):
        continue
    if d[o + 7] == 3:   # v3 header (QNN 2.2x): u64 info_size, backend_offset, backend_size
        info, boff, bsize = struct.unpack_from('<QQQ', d, o + 16)
        if boff + bsize != L:
            continue
    else:               # v2 header (QNN 2.19, DET_ENC_V81): flatbuffer follows directly
        info = boff = bsize = 0
    out = f'{sys.argv[2]}_d{n}.ctx'
    open(out, 'wb').write(d[o:o + L])
    print(f'{out}: offset {o:#x}, {L} bytes (info {info:#x}, backend {boff:#x}+{bsize:#x})')
    n += 1
if not n:
    sys.exit('no QNN context binary found')
