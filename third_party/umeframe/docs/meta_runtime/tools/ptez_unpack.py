#!/usr/bin/env python3
"""Unpack Meta's .ptez model files (DPEV31MG/DPEV32MG, SKB/STP *_Day0) into plain ExecuTorch .pte.

Container: b'etz0', u32 header size (24), u64 uncompressed size, then the codec name ('deflate', NUL-padded),
then a zlib stream at offset 64.  The payload starts with the ExecuTorch flatbuffer magic 'ET12'.

  python3 ptez_unpack.py <in.ptez> <out.pte>
"""
import struct, sys, zlib

def unpack(path):
    d = open(path, 'rb').read()
    magic, hsize, usize = struct.unpack_from('<4sIQ', d, 0)
    assert magic == b'etz0', magic
    codec = d[16:64].split(b'\0')[0].decode()
    assert codec == 'deflate', codec
    out = zlib.decompress(d[64:])
    assert len(out) == usize and out[4:8] == b'ET12', (len(out), usize, out[:8])
    return out

if __name__ == '__main__':
    open(sys.argv[2], 'wb').write(unpack(sys.argv[1])); print('ok', sys.argv[2])
