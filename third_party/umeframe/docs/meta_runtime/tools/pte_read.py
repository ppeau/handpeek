#!/usr/bin/env python3
"""Minimal reader for ExecuTorch .pte programs (flatbuffer schema program.fbs), so the build tools don't need
the executorch package (which has no Windows wheels).

Reads only what the tools use: constant buffers (inline or from the constant segment), the first plan's values
(tensor sizes + data buffer index) and delegates, and the delegate data (inline or from a segment).
Mirrors executorch.exir._serialize._program.deserialize_pte_binary for those fields.

  prog = read_pte(open(path, 'rb').read())
  prog.constant_buffer[i]                 bytes
  prog.execution_plan[0].values[i].val    Tensor(sizes, data_buffer_idx) or None (other value kinds)
  prog.execution_plan[0].delegates[i]     .id, .processed.index (into prog.backend_delegate_data)
  prog.backend_delegate_data[i].data      bytes
"""
import struct
from types import SimpleNamespace as NS

TENSOR = 5  # KernelTypes union tag for Tensor


class _FB:
    def __init__(s, b): s.b = b
    def u8(s, o): return s.b[o]
    def u32(s, o): return struct.unpack_from('<I', s.b, o)[0]
    def i32(s, o): return struct.unpack_from('<i', s.b, o)[0]
    def u64(s, o): return struct.unpack_from('<Q', s.b, o)[0]
    def u16(s, o): return struct.unpack_from('<H', s.b, o)[0]

    def field(s, t, f):
        vt = t - s.i32(t); vl = s.u16(vt)
        if 4 + 2 * f >= vl: return None
        fo = s.u16(vt + 4 + 2 * f)
        return t + fo if fo else None

    def ref(s, t, f):
        p = s.field(t, f)
        return None if p is None else p + s.u32(p)

    def scalar(s, t, f, fmt, default=0):
        p = s.field(t, f)
        return default if p is None else struct.unpack_from('<' + fmt, s.b, p)[0]

    def tables(s, t, f):
        v = s.ref(t, f)
        if v is None: return []
        return [v + 4 + 4 * i + s.u32(v + 4 + 4 * i) for i in range(s.u32(v))]

    def vec(s, t, f, fmt, size):
        v = s.ref(t, f)
        if v is None: return []
        n = s.u32(v)
        return list(struct.unpack_from('<%d%s' % (n, fmt), s.b, v + 4)) if n else []

    def bytes_(s, t, f):
        v = s.ref(t, f)
        if v is None: return b''
        return bytes(s.b[v + 4:v + 4 + s.u32(v)])

    def string(s, t, f):
        return s.bytes_(t, f).decode('utf-8', 'replace')


def read_pte(data):
    data = bytes(data)
    if data[4:6] != b'ET':
        raise ValueError('not an ExecuTorch program (file identifier %r)' % data[4:8])
    program_size, seg_base = len(data), 0
    if data[8:12] == b'eh00':  # extended header: segments follow the flatbuffer
        program_size = struct.unpack_from('<Q', data, 16)[0]
        seg_base = struct.unpack_from('<Q', data, 24)[0]
    fb = _FB(data[:program_size])
    root = fb.u32(0)

    plans = []
    for p in fb.tables(root, 1):
        values = []
        for ev in fb.tables(p, 2):
            tag = fb.scalar(ev, 0, 'B')
            val = None
            if tag == TENSOR:
                t = fb.ref(ev, 1)
                val = NS(scalar_type=fb.scalar(t, 0, 'b'), sizes=fb.vec(t, 2, 'i', 4),
                         data_buffer_idx=fb.scalar(t, 5, 'I'))
            values.append(NS(tag=tag, val=val))
        delegates = []
        for d in fb.tables(p, 7):
            r = fb.ref(d, 1)
            delegates.append(NS(id=fb.string(d, 0),
                                processed=NS(location=fb.scalar(r, 0, 'b'), index=fb.scalar(r, 1, 'I'))))
        plans.append(NS(name=fb.string(p, 0), values=values, delegates=delegates))

    constant_buffer = [fb.bytes_(b, 0) for b in fb.tables(root, 2)]
    delegate_data = [NS(data=fb.bytes_(d, 0)) for d in fb.tables(root, 3)]
    segments = []
    for sg in fb.tables(root, 4):
        off, size = fb.scalar(sg, 0, 'Q'), fb.scalar(sg, 1, 'Q')
        if seg_base + off + size > len(data):
            raise ValueError('segment overflows the file')
        segments.append(data[seg_base + off:seg_base + off + size])

    # Delegates stored in segments: append to the inline list, as executorch does.
    for plan in plans:
        for d in plan.delegates:
            if d.processed.location == 1:  # SEGMENT
                seg = d.processed.index
                if seg >= len(segments): raise ValueError('delegate segment index out of range')
                d.processed = NS(location=0, index=len(delegate_data))
                delegate_data.append(NS(data=segments[seg]))
    # Constants in the constant segment replace constant_buffer.
    cs = fb.ref(root, 5)
    if cs is not None:
        offs = fb.vec(cs, 1, 'Q', 8)
        if offs:
            seg = segments[fb.scalar(cs, 0, 'I')]
            constant_buffer = [seg[offs[i]:offs[i + 1] if i + 1 < len(offs) else len(seg)] for i in range(len(offs))]
    return NS(execution_plan=plans, constant_buffer=[NS(storage=b) for b in constant_buffer],
              backend_delegate_data=delegate_data)


if __name__ == '__main__':
    import sys
    pr = read_pte(open(sys.argv[1], 'rb').read())
    for i, p in enumerate(pr.execution_plan):
        print(f'plan {i} {p.name}: {len(p.values)} values, delegates {[d.id for d in p.delegates]}')
    print(f'{len(pr.constant_buffer)} constant buffers, {len(pr.backend_delegate_data)} delegate blobs')
