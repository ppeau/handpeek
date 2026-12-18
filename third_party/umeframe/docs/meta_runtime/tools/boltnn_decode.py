#!/usr/bin/env python3
"""Decode BoltNN / QNN-HTP blobs (from tools/ptl_inspect.py: inspected/<MODEL>/boltnn/*.bin).

  python3 boltnn_decode.py layers  <blob.bin>            # layer list from the blob's debug table
  python3 boltnn_decode.py params  <blob.bin>            # per-layer parameter groups (fp16 multiplier, int32 biases)
  python3 boltnn_decode.py fusion  <fusion.bin> <out.npz> # full decode of DPEV30MG's MV-fusion (3x conv1x1) to float

Format notes (verified on DPEV30MG fusion):
  * int8 conv weights: per 32-output-channel block, rows of 128 bytes = 32 cout x 4 cin (cout-major in the row),
    rows ordered by cin/4; padding channels are zero. Symmetric per-tensor int8, zero point 0.
  * per layer parameters: for each 32-channel block, 32 x uint32 multiplier word then 32 x int32 bias.
    Multiplier word: low 16 bits = float16 m, with  s_in * s_w / s_out = m * 2^-9  (all layers seen use 2^-9).
  * int32 bias has the zero points folded in:  stored = b - zp_in * sum(w)  +  zp_out / (m * 2^-9)   [zp_out part: I]
  * float weights = q * s_w ; float bias = b * s_in * s_w.
"""
import re, sys, struct
import numpy as np

def f16(word): return float(np.frombuffer(np.uint16(word & 0xffff).tobytes(), np.float16)[0])

def layers(raw):
    strs = [(m.start(), m.group().decode()) for m in re.finditer(rb'[ -~]{4,}', raw)]
    names = [(o, s) for o, s in strs if re.match(r'^[A-Za-z0-9]+Node_#\d+$|^\d+_[A-Za-z]+$', s)]
    out = []
    for o, s in strs:
        if '->' in s:
            nm = next((n for p, n in names if p > o), None)
            out.append((nm, s))
    return out

def param_groups(raw):
    a = np.frombuffer(raw[:len(raw) // 4 * 4], np.int32); i = 0; grp = []
    while i < len(a) - 64:
        if a[i] != 0 and np.all(a[i:i + 32] == a[i]) and (i == 0 or a[i - 1] != a[i]):
            v = int(a[i]) & 0xffffffff
            if grp and grp[-1]['word'] == v and i - grp[-1]['last'] == 64:
                grp[-1]['blocks'] += 1; grp[-1]['last'] = i
            else:
                grp.append(dict(off=i * 4, word=v, last=i, blocks=1))
            i += 64
        else:
            i += 1
    for g in grp:
        v = np.frombuffer(raw[g['off']:g['off'] + g['blocks'] * 256], np.int32).reshape(-1, 64)
        g['bias'] = v[:, 32:].reshape(-1).astype(np.int64); g['m'] = f16(g['word'])
    return grp

def conv1x1_weights(raw, off, cout, cin):
    nb, rows = (cout + 31) // 32, (cin + 3) // 4
    a = np.frombuffer(raw[off:off + nb * rows * 128], np.int8).reshape(nb, rows, 32, 4)
    full = a.transpose(0, 2, 1, 3).reshape(nb * 32, rows * 4)
    assert np.all(full[cout:] == 0) and np.all(full[:, cin:] == 0), 'padding not zero: wrong offset/shape'
    return full[:cout, :cin].astype(np.int64)

def fusion(path, out):
    raw = open(path, 'rb').read()
    F = lambda o: struct.unpack_from('<f', raw, o)[0]
    # weights (file order: 120->90, 90->60, 60->60) and graph-record scales (zp, scale)
    w2, w3, w4 = conv1x1_weights(raw, 0x4d2c, 90, 120), conv1x1_weights(raw, 0x7a2c, 60, 90), conv1x1_weights(raw, 0x912c, 60, 60)
    s_in, zp_in = F(0x2c60), 143                 # 1_Quantize (also in the debug table)
    s_w = {2: F(0x2980), 3: F(0x27f4), 4: F(0x28bc)}
    s_a = {2: F(0x2e30), 3: F(0x2e84), 4: F(0x2ed4)}; zp_out4 = 110
    g = param_groups(raw)                         # file order: layer #3, #4, #2
    pg = {3: g[0], 4: g[1], 2: g[2]}
    chk = {}
    for L, si in ((2, s_in), (3, s_a[2]), (4, s_a[3])):
        chk[L] = si * s_w[L] / s_a[L] / (pg[L]['m'] * 2 ** -9) - 1
    b2 = pg[2]['bias'][:90] + zp_in * w2.sum(1)
    b3 = pg[3]['bias'][:60]
    b4 = pg[4]['bias'][:60] - zp_out4 / (pg[4]['m'] * 2 ** -9)
    res = dict(
        conv0_w=(w2 * s_w[2]).astype(np.float32).reshape(90, 120, 1, 1), conv0_b=(b2 * s_in * s_w[2]).astype(np.float32),
        conv1_w=(w3 * s_w[3]).astype(np.float32).reshape(60, 90, 1, 1), conv1_b=(b3 * s_a[2] * s_w[3]).astype(np.float32),
        conv2_w=(w4 * s_w[4]).astype(np.float32).reshape(60, 60, 1, 1), conv2_b=(b4 * s_a[3] * s_w[4]).astype(np.float32),
        q_conv0_w=w2.astype(np.int8), q_conv1_w=w3.astype(np.int8), q_conv2_w=w4.astype(np.int8),
        q_bias_stored=np.concatenate([pg[2]['bias'][:90], pg[3]['bias'][:60], pg[4]['bias'][:60]]).astype(np.int32),
        act_scales=np.array([s_in, s_a[2], s_a[3], s_a[4]], np.float32), act_zps=np.array([zp_in, 0, 0, zp_out4], np.int32),
        w_scales=np.array([s_w[2], s_w[3], s_w[4]], np.float32), multipliers=np.array([pg[2]['m'], pg[3]['m'], pg[4]['m']], np.float32))
    np.savez(out, **res)
    print('fusion: conv1x1 120->90 (ReLU) -> 90->60 (ReLU) -> 60->60, 4x4 maps')
    print('requant check (s_in*s_w/s_out vs fp16 m * 2^-9), relative error:', {k: f'{v:+.1e}' for k, v in chk.items()})
    print('bias spread before/after zero-point unfold (layer 120->90):', int(pg[2]['bias'][:90].std()), '->', int(b2.std()))
    last = w3[:, 88:]  # cin 88..89 valid, 90..91 padding must be zero (checked in conv1x1_weights)
    print('float weight ranges:', [(float(res[k].min()), float(res[k].max())) for k in ('conv0_w', 'conv1_w', 'conv2_w')])
    print('wrote', out)

if __name__ == '__main__':
    cmd, path = sys.argv[1], sys.argv[2]
    raw = open(path, 'rb').read()
    if cmd == 'layers':
        for nm, s in layers(raw): print(f'{nm:22s} {s}')
    elif cmd == 'params':
        for k, g in enumerate(param_groups(raw)):
            print(f"G{k + 1:02d} @{g['off']:#x} ch={g['blocks'] * 32:4d} m=fp16 {g['m']:.6g} bias[min,max]=[{g['bias'].min()},{g['bias'].max()}]")
    elif cmd == 'fusion':
        fusion(path, sys.argv[3])
