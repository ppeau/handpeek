#!/usr/bin/env python3
"""Decode the DPEV30MG image encoder (BoltNN / QNN-HTP blob) to float + int8.

  python3 boltnn_encoder.py <_image_encoder___loweredModule__.bin> <out encoder.npz>

What it does
  1. Walks the HTP graph records and collects, per conv group id, the const tensors:
     type 9 (or 5 for the stem) = int8 weights (+ per-tensor scale s_w), type 7 = parameter block.
     Data offsets are in 64-byte units: file_off = v*64 + B; B is found by aligning the parameter offsets with the
     parameter blocks located by boltnn_decode.param_groups().
  2. Unpacks weights:  1x1: [cout/32][cin/4][32 cout][4 cin];  3x3: [cout/32][cin/32][tap][8][32 cout][4 cin],
     tap = kh*3 + (2-kw) (kw stored reversed); stride-2 3x3 convs store taps by input phase
     (0,0)(0,2)(2,0)(2,2)(0,1)(2,1)(1,0)(1,2)(1,1); the stem (1 input channel) is a 1x1 over 9 taps (12 stored, 16 alloc).
  3. Pairs each conv with its activation scales (requant identity s_in*s_w/s_out = m*2^-9 holds for all 29 convs,
     max error 4e-4) and unfolds the biases:  b = stored - zp_out/(m*2^-9)  (all conv inputs have zp 0).
Validated end-to-end in tools/dpe_v30.py on UmeTrack sample crops (joint angles within 9 deg of ground truth).
"""
import sys, struct, numpy as np
sys.path.insert(0, __import__('os').path.dirname(__file__))
from boltnn_decode import param_groups, f16

# Forward order: (name, cin, cout, k, stride, s_in, s_out, zp_out, relu).  Activation scales/zero points come from the
# blob's activation tensor records; the chain was solved with the requant identity.
LAYERS = [('stem',1,32,3,1,1/255,0.009831132,0,1),
 ('s1b1c1',32,32,3,1,0.009831132,0.02097724,0,1),('s1b1c2',32,32,3,1,0.02097724,0.0283515,153,0),
 ('s1b2c1',32,32,3,1,0.01543203,0.01512441,0,1),('s1b2c2',32,32,3,1,0.01512441,0.05597518,127,0),
 ('s2b1c1',32,64,3,2,0.03767401,0.02029627,0,1),('s2b1c2',64,64,3,1,0.02029627,0.02915203,167,0),('s2b1ds',32,64,1,2,0.03767401,0.009168428,168,0),
 ('s2b2c1',64,64,3,1,0.0171334,0.01688878,0,1),('s2b2c2',64,64,3,1,0.01688878,0.03845471,119,0),
 ('s2b3c1',64,64,3,1,0.01576072,0.01581049,0,1),('s2b3c2',64,64,3,1,0.01581049,0.08069843,84,0),
 ('s3b1c1',64,128,3,2,0.07661868,0.07544556,0,1),('s3b1c2',128,128,3,1,0.07544556,0.02606285,162,0),('s3b1ds',64,128,1,2,0.07661868,0.01473217,190,0),
 ('s3b2c1',128,128,3,1,0.01222422,0.03840103,0,1),('s3b2c2',128,128,3,1,0.03840103,0.01917191,138,0),
 ('s3b3c1',128,128,3,1,0.01499027,0.02233613,0,1),('s3b3c2',128,128,3,1,0.02233613,0.03709359,186,0),
 ('s3b4c1',128,128,3,1,0.01830704,0.04046481,0,1),('s3b4c2',128,128,3,1,0.04046481,0.06596036,89,0),
 ('s3b5c1',128,128,3,1,0.0539032,0.0486542,0,1),('s3b5c2',128,128,3,1,0.0486542,0.2404272,154,0),
 ('s4b1c1',128,256,3,2,0.1484551,0.06219311,0,1),('s4b1c2',256,256,3,1,0.06219311,0.008306974,172,0),('s4b1ds',128,256,1,2,0.1484551,0.005075369,140,0),
 ('s4b2c1',256,256,3,1,0.005516788,0.04555948,0,1),('s4b2c2',256,256,3,1,0.04555948,0.005004779,158,0),
 ('proj',256,60,3,1,0.002618794,0.008666601,143,0)]
ADD = [('s1b1',0.01543203),('s1b2',0.03767401),('s2b1',0.0171334),('s2b2',0.01576072),('s2b3',0.07661868),('s3b1',0.01222422),
       ('s3b2',0.01499027),('s3b3',0.01830704),('s3b4',0.0539032),('s3b5',0.1484551),('s4b1',0.005516788),('s4b2',0.002618794)]
S2_GRID = [0, 4, 1, 6, 8, 7, 2, 5, 3]   # stride-2: stored tap index at kh*3+kw

def records(raw, end):
    a = np.frombuffer(raw[:end // 4 * 4], '<u4').astype(np.int64)
    st = [k for k in range(len(a)) if (a[k] >> 8) in (0x1303ee, 0x1303ef)]
    return a, st

def const_tensors(raw):
    """conv group id -> {'s_w', 'w_v', 'p_v'} (data offsets in 64-byte units), in record order"""
    F = lambda x: struct.unpack('<f', struct.pack('<I', int(x)))[0]
    pg = param_groups(raw); end = pg[0]['off']
    a, st = records(raw, end); out = {}
    for i, k in enumerate(st):
        e = st[i + 1] if i + 1 < len(st) else k + 30
        r = [int(x) for x in a[k:e]]
        if r[1] != 0x10000001 or len(r) < 6: continue
        grp, t = r[2], r[4]
        if t in (5, 9):
            fl = [F(x) for x in r[5:] if 0x30000000 < x < 0x3f000000]
            if fl: out.setdefault(grp, {}).update(s_w=fl[0], w_v=r[-1])
        elif t == 7 and grp in out or t == 7:
            out.setdefault(grp, {})['p_v'] = r[-1]
    convs = {g: d for g, d in out.items() if 's_w' in d and 'p_v' in d}
    B = pg[0]['off'] - min(d['p_v'] for d in convs.values()) * 64       # lowest param offset <-> first param group
    return convs, B

def weights(raw, off, cin, cout, k, stride):
    nb = (cout + 31) // 32
    if cin == 1:
        a = np.frombuffer(raw[off:off + nb * 512], np.int8).reshape(nb, 4, 32, 4).transpose(0, 2, 1, 3).reshape(nb * 32, 16)
        assert not a[:, 9:].any(); return a[:cout, :9].reshape(cout, 1, 3, 3).astype(np.int64)
    R = cin // 4
    if k == 1:
        a = np.frombuffer(raw[off:off + nb * R * 128], np.int8).reshape(nb, R, 32, 4).transpose(0, 2, 1, 3).reshape(nb * 32, cin)
        return a[:cout].reshape(cout, cin, 1, 1).astype(np.int64)
    cg = cin // 32
    a = np.frombuffer(raw[off:off + nb * cg * 9 * 8 * 128], np.int8).reshape(nb, cg, 9, 8, 32, 4)
    if stride == 2: a = a[:, :, S2_GRID]
    a = a.transpose(0, 4, 1, 3, 5, 2).reshape(nb * 32, cin, 3, 3)[:, :, :, ::-1]
    assert not a[cout:].any(); return np.ascontiguousarray(a[:cout]).astype(np.int64)

def decode(path, out):
    raw = open(path, 'rb').read()
    convs, B = const_tensors(raw)
    groups = sorted(convs)                         # group ids increase in forward order
    assert len(groups) == len(LAYERS), (len(groups), len(LAYERS))
    res, worst = {}, 0
    for (name, cin, cout, k, s, si, so, zo, relu), g in zip(LAYERS, groups):
        d = convs[g]; woff, poff = d['w_v'] * 64 + B, d['p_v'] * 64 + B
        q = weights(raw, woff, cin, cout, k, s); nb = (cout + 31) // 32
        p = np.frombuffer(raw[poff:poff + nb * 256], np.uint32).reshape(nb, 64)
        mw = p[:, :32].reshape(-1); assert np.all(mw == mw[0]); m = f16(int(mw[0]))
        rel = si * d['s_w'] / so / (m * 2 ** -9) - 1; worst = max(worst, abs(rel))
        assert abs(rel) < 2e-3, (name, rel)
        bst = p[:, 32:].view(np.int32).reshape(-1)[:cout].astype(np.int64)
        b = bst - zo / (m * 2 ** -9)
        res[name + '_w'] = (q * d['s_w']).astype(np.float32); res[name + '_b'] = (b * si * d['s_w']).astype(np.float32)
        res['q_' + name + '_w'] = q.astype(np.int8); res['q_' + name + '_bias_stored'] = bst.astype(np.int32)
        res[name + '_meta'] = np.array([si, d['s_w'], so, zo, m, k, s, relu], np.float64)
    for n, sc in ADD: res[n + '_add_scale'] = np.float32(sc)
    np.savez(out, **res)
    print(f'encoder: {len(LAYERS)} convs decoded, data base B={B}, worst requant mismatch {worst:.1e}; wrote {out}')

if __name__ == '__main__':
    decode(sys.argv[1], sys.argv[2])
