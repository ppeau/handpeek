#!/usr/bin/env python3
"""Meta's microgesture model MGV32MG (Quest firmware), rebuilt in PyTorch from its BoltNN/QNN context.

  ptl_inspect.py MGV32MG.ptl inspected/MGV32MG        (-> boltnn/core___loweredModule__.bin, buffers/decoder_*.npy)
  net = MG32('inspected/MGV32MG')

The model is a temporal conv net over the last 165 frames of one hand:
  mv_fea [N,128,165]  the DPE's mv_img_features per frame (dpe_v32 export: --mg-features)
  ja_fea [N,12,165]   the first 12 joint angles per frame (radians, hand-model order: thumb CMC_FE, CMC_AA, MCP_FE, IP_FE,
                      index MCP_AA, MCP_FE, PIP_FE, DIP_FE, middle MCP_AA, MCP_FE, PIP_FE, DIP_FE)
  oldest frame first. Inputs are quantized together (uint8, scale 0.036568, zero point 176: about -6.4 .. 2.9).
Core: concat(mv, ja) -> 10 residual blocks of two kernel-3 dilated convs (dilations 1,2,4,8,16,1,2,4,1,2; valid padding,
the first block adds a 1x1 projection), all int8 with Meta's own scales -> 64 features of the last frame -> Linear(64, 11).
Outputs: logits [N,11]; gesture_probs = softmax(logits[:, :10]) over MicrogestureType
  0 NoGesture, 1 SwipeTip, 2 SwipeKnuckle, 3 SwipeForward, 4 SwipeBackward, 5 ThumbTap, 6 PinchStart, 7 PinchEnd,
  9 MiddlePinchStart, 10 MiddlePinchEnd (the model's gesture graphemes); state = logits[:, 10] (state grapheme 3, raw).
Agrees with the context run in the QNN emulator at R2 0.998 (check_mg.py)."""
import os, sys, struct, numpy as np, torch, torch.nn as nn, torch.nn.functional as F

GESTURES = ['NoGesture', 'SwipeTip', 'SwipeKnuckle', 'SwipeForward', 'SwipeBackward', 'ThumbTap', 'PinchStart', 'PinchEnd',
            'MiddlePinchStart', 'MiddlePinchEnd']
DILATIONS = (1, 2, 4, 8, 16, 1, 2, 4, 1, 2)
FRAMES = 165
_F32 = lambda x: struct.unpack('<f', struct.pack('<I', int(x)))[0]
def _f16(w): return float(np.frombuffer(np.uint16(w & 0xffff).tobytes(), np.float16)[0])

def extract_ctx(blob):
    """The QNN context inside the BoltNN blob: a u32 length, then the big-endian header 00000002 00000003 ..."""
    d = open(blob, 'rb').read(); i = d.index(bytes.fromhex('000000020000000300000000'))
    return d[i:i + struct.unpack('<I', d[i - 4:i])[0]]

class MG32(nn.Module):
    def __init__(self, inspected, quant=True):
        super().__init__()
        raw = extract_ctx(os.path.join(inspected, 'boltnn', 'core___loweredModule__.bin')); self.quant = quant
        a = np.frombuffer(raw[:len(raw) // 4 * 4], '<u4').astype(np.int64)
        R, shapes = {}, {}
        for k in np.nonzero(a == 0x10000003)[0]:
            if (a[k - 1] >> 16) != 0x1303: continue
            r = [int(x) for x in a[k:k + 16]]; g, t = r[1], r[3]
            if t not in (4, 6, 8): continue
            j = 7 if t in (4, 8) else 4               # shape: new (0x8000id, 0xcccc0001, 0x4000xxxx, dims...) or an id
            if r[j] >> 16 == 0x8000:
                n = {0x40001110: 3, 0x40001100: 2, 0x40001010: 2, 0x40001000: 1}[r[j + 2]]
                dims = r[j + 3:j + 3 + n]; shapes[r[j] & 0xffff] = dims; data = r[j + 3 + n]
            elif r[j] in shapes: dims = shapes[r[j]]; data = r[j + 1]
            else: continue
            if t == 6: R.setdefault(g, {})['p_v'] = data
            else: R.setdefault(g, {}).update(s_w=_F32(r[6]), dims=dims, w_v=data)
        conv_g = sorted(g for g in R if 'dims' in R[g])
        assert len(conv_g) == 21, conv_g
        # weights and params share one data region: v*64 + B. Anchor: the first conv's padded input channels are zero.
        first = R[conv_g[0]]; B = None; A32 = np.frombuffer(raw[:len(raw) // 4 * 4], '<u4')
        for cand in range(-(first['w_v'] * 64), len(raw) - first['w_v'] * 64 - 30720, 4):
            po = (first['p_v'] * 64 + cand) // 4
            if po < 0 or po + 64 > len(A32): continue
            p = A32[po:po + 32]
            if not (p[0] & 0xffff and (p >> 16 == p[0] >> 16).all() and (p == p[0]).all()): continue
            o = first['w_v'] * 64 + cand
            q = np.frombuffer(raw[o:o + 30720], np.int8).reshape(2, 5, 3, 8, 32, 4)
            if not q[:, 4, :, 3:].any() and q[:, :4].any(): B = cand; break
        assert B is not None, 'data base not found'
        self.L = []
        for g in conv_g:
            r = R[g]; dims = r['dims']; o = r['w_v'] * 64 + B
            if len(dims) == 3:   # [k, cin_padded, cout]
                k, ci, co = dims; nb, cg = co // 32, ci // 32
                q = np.frombuffer(raw[o:o + nb * cg * 3 * 1024], np.int8).reshape(nb, cg, 3, 8, 32, 4)
                q = q.transpose(0, 4, 1, 3, 5, 2).reshape(co, ci, 3)[:, :, ::-1]
            else:                # 1x1 [cin, cout]
                ci, co = dims; nb = co // 32; rows = ci // 4
                q = np.frombuffer(raw[o:o + co * ci], np.int8).reshape(nb, rows, 32, 4).transpose(0, 2, 1, 3).reshape(co, ci)[:, :, None]
            po = r['p_v'] * 64 + B; p = np.frombuffer(raw[po:po + (co // 32) * 256], '<u4').reshape(-1, 64)
            m = np.array([_f16(int(x)) for x in p[:, :32].reshape(-1)]); b = p[:, 32:].view(np.int32).reshape(-1).astype(np.float64)
            self.L.append(dict(q=q.astype(np.float64), m=m, b=b, s_w=r['s_w']))
        # activation scales: tensor descriptors (zp, scale); the chain s_out = s_in*s_w*512/m picks them out
        D = []
        for k in range(len(a) - 3):
            if a[k] >> 16 == 0x8000 and a[k + 1] < 256:
                s = _F32(a[k + 2])
                if 1e-6 < s < 1 and (a[k + 2] >> 23) & 0xff: D.append((int(a[k + 1]), s))
        near = lambda v: min(D, key=lambda d: abs(d[1] / v - 1))
        self.zp_in, self.s_in = max((d for d in D if d[0] > 100), key=lambda d: d[1])   # input: the widest, zp ~176
        ds = self.L[2]; o = self.s_in * ds['s_w'] * 512 / ds['m'][0]; self.zp_ds, self.s_ds = near(o)
        si = self.s_in; self.chain = []
        order = [(0, 1)] + [(3 + 2 * i, 4 + 2 * i) for i in range(9)]
        for bi, (c1, c2) in enumerate(order):
            o1 = si * self.L[c1]['s_w'] * 512 / self.L[c1]['m'][0]; o2 = o1 * self.L[c2]['s_w'] * 512 / self.L[c2]['m'][0]
            if bi < 9:
                n1, n2 = self.L[order[bi + 1][0]], self.L[order[bi + 1][1]]
                def err(s):   # the next block's conv outputs must both be descriptors
                    p1 = s * n1['s_w'] * 512 / n1['m'][0]; p2 = p1 * n2['s_w'] * 512 / n2['m'][0]
                    return abs(near(p1)[1] / p1 - 1) + abs(near(p2)[1] / p2 - 1)
                add = min((d[1] for d in D if d[0] == 0), key=err)
            else:
                add = 0.054997582
            self.chain.append((c1, c2, si, o1, o2, add)); si = add
        self.out_scale = si
        self.dec_w = torch.tensor(np.load(os.path.join(inspected, 'buffers', 'decoder_weight.npy')), dtype=torch.float32)
        self.dec_b = torch.tensor(np.load(os.path.join(inspected, 'buffers', 'decoder_bias.npy')), dtype=torch.float32)
        for i, l in enumerate(self.L):
            self.register_buffer(f'w{i}', torch.tensor(l['q'] * l['s_w'], dtype=torch.float32))
    def fq(self, x, s, zp):
        if self.quant: return torch.fake_quantize_per_tensor_affine(x, float(s), int(zp), 0, 255)
        return torch.clamp(x, -zp * s, (255 - zp) * s)
    def conv(self, i, x, s_in, s_out, zp_out, d, zp_in=0):
        l = self.L[i]; w = getattr(self, f'w{i}')
        b = torch.tensor(s_in * l['s_w'] * (l['b'] + zp_in * l['q'].sum(axis=(1, 2))) - s_out * zp_out, dtype=torch.float32)
        if w.shape[1] > x.shape[1]: x = F.pad(x, (0, 0, 0, w.shape[1] - x.shape[1]))
        return self.fq(F.conv1d(x, w, b, dilation=d), s_out, zp_out)
    def core(self, mv_fea, ja_fea):
        x = self.fq(torch.cat([mv_fea, ja_fea], 1), self.s_in, self.zp_in)
        for bi, (c1, c2, si, o1, o2, add) in enumerate(self.chain):
            zi = self.zp_in if bi == 0 else 0
            h = self.conv(c2, self.conv(c1, x, si, o1, 0, DILATIONS[bi], zi), o1, o2, 0, DILATIONS[bi])
            r = self.conv(2, x, si, self.s_ds, self.zp_ds, 1, zi) if bi == 0 else x
            x = self.fq(h + r[:, :, -h.shape[2]:], add, 0)
        return x[:, :, -1]
    def forward(self, mv_fea, ja_fea):
        logits = self.core(mv_fea, ja_fea) @ self.dec_w.T + self.dec_b
        return logits, torch.softmax(logits[:, :10], 1), logits[:, 10:]
