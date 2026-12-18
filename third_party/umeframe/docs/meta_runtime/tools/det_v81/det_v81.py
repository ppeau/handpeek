#!/usr/bin/env python3
"""Meta's hand detector DET_ENC_V81 (Quest 3 / 3S firmware), rebuilt in PyTorch from its QNN context binary.

  ctx = boltnn_extract_ctx.py DET_ENC_V81.ptl det   ->  det_d0.ctx   (QNN 2.19, v2 header, 7,556,016 bytes)
  net = Det('det_d0.ctx')

Input  images [N,4,128,160] float 0-1: the 4 tracking cameras in the order the Quest feeds them, each resized to 160x128,
       in the cameras' raw orientation (UmeTrack's sample images rotated 180 degrees).
Output (per camera c and hand h, h = 0 left, 1 right; slot = c*2+h in Meta's own [1,8] layout):
       hand_xy    [N,4,2,2]  hand position, (x, y) in 0-1 of that camera's input image
       hand_size  [N,4,2]    ReLU head; a box-size-like value [I]
       hand_score [N,4,2]    sigmoid, hand present (Meta's tracker cuts at 0.6: detectionConfidenceThreshold30Hz/60Hz)
       features   [N,150,4,5] (only with features=True) the trunk output, Meta's `_70`

Weights are Meta's int8 values times their per-tensor scale; biases and output scales come from the requant params.
Agrees with the context run in the QNN emulator (check_det_emulator.py) at R2 0.99+."""
import os, sys, struct, numpy as np, torch, torch.nn as nn, torch.nn.functional as F

CTX_BYTES = 7556016
B = -18515024                     # weights live at v*64 + B for a record's data word v
X5 = 0x257bb0                     # base of the region that the params records (class 0x40000005) point into
PHASE = [0, 4, 1, 6, 8, 7, 2, 5, 3]   # stride-2 3x3 taps are stored in this order
S_IN = 0.00391965359              # input scale (Meta's, ~1/255)
S_HEAD_IN = 0.0210332             # scale of the 150->512 1x1 output that feeds the heads
HEAD_ZP = {'c23': 175, 'hA': 126, 'hB': 123}

def _V(v): return v * 64 + B
# name: weight parts [(byte offset, cout)], cin, k, stride, weight scale, params parts [(offset from X5, cout)]
LAYERS = [
    ('c5', [(_V(0x51d34), 32)], 1, 3, 1, 0.0569519, [(0x4d7200, 32)]),
    ('c6', [(_V(0x54c88), 64)], 32, 3, 2, 0.00492016, [(0x4d8100, 64)]),
    ('c7', [(_V(0x51d48), 64)], 64, 3, 1, 0.00741679, [(0x4d7300, 64)]),
    ('c8', [(_V(0x54da8), 128)], 64, 3, 2, 0.00361979, [(0x4d8300, 128)]),
    ('c9', [(_V(0x51f88), 128)], 128, 3, 1, 0.00568984, [(0x4d7500, 128)]),
    ('c10', [(_V(0x55228), 256)], 128, 3, 2, 0.00553054, [(0x4d8700, 256)]),
    ('c11', [(_V(0x52888), 256)], 256, 3, 1, 0.00721183, [(0x4d7900, 256)]),
    ('c13', [(0x17bb0, 256), (_V(0x5d968), 44)], 1024, 3, 2, 0.0100107, [(0x4db300, 256), (0x4dbb00, 44)]),
    ('c14', [(_V(0x56428), 256), (_V(0x59128), 44)], 300, 3, 1, 0.00803505, [(0x4d8f00, 256), (0x4d9700, 44)]),
    ('c15', [(_V(0x5fd68), 256), (X5 + 0x4a9a00, 44)], 300, 3, 2, 0.00881392, [(0x4dbd00, 256), (0x4dc500, 44)]),
    ('c16', [(_V(0x59c68), 256), (_V(0x5c968), 44)], 300, 3, 1, 0.00849774, [(0x4d9900, 256), (0x4da100, 44)]),
    ('c17', [(_V(0x50054), 150)], 300, 3, 1, 0.0171439, [(0x4d6a00, 150)]),
    ('c19', [(_V(0x5d4a8), 256), (_V(0x5d708), 256)], 150, 1, 1, 0.00603087, [(0x4da300, 256), (0x4dab00, 256)]),
    ('c23', [(_V(0x51c74), 4)], 128, 1, 1, 0.00122637, [(0x4d6f00, 4)]),
    ('hA', [(_V(0x51cb4), 2)], 128, 1, 1, 0.000740642, [(0x4d7000, 2)]),
    ('hB', [(_V(0x51cf4), 2)], 128, 1, 1, 0.106493, [(0x4d7100, 2)]),
]
HEADS = ('c23', 'hA', 'hB')

def _f16(w): return float(np.frombuffer(np.uint16(w & 0xffff).tobytes(), np.float16)[0])

def decode(ctx):
    """{layer: dict(q int8 [co,ci,k,k], m multiplier [co], b int32 bias [co], s_w, s_in, s_out, zp_out, stride, k)}"""
    raw = open(ctx, 'rb').read()
    if len(raw) != CTX_BYTES:
        sys.exit(f'{ctx}: {len(raw)} bytes, expected {CTX_BYTES} (DET_ENC_V81 context from boltnn_extract_ctx.py)')
    def w3x3(o, ci, co, stride):
        nb, cg = (co + 31) // 32, (ci + 31) // 32
        a = np.frombuffer(raw[o:o + nb * cg * 9 * 8 * 128], np.int8).reshape(nb, cg, 9, 8, 32, 4)
        q = a.transpose(0, 4, 1, 3, 5, 2).reshape(nb * 32, cg * 32, 9)[:co, :ci]
        if stride == 2: q = q[:, :, PHASE]
        return q.reshape(co, ci, 3, 3)[:, :, :, ::-1]
    def w1x1(o, ci, co):
        nb, rows = (co + 31) // 32, ((152 if ci == 150 else ci) + 3) // 4
        a = np.frombuffer(raw[o:o + nb * rows * 128], np.int8).reshape(nb, rows, 32, 4)
        return a.transpose(0, 2, 1, 3).reshape(nb * 32, rows * 4)[:co, :ci, None, None]
    def params(off, co):
        nb = (co + 31) // 32; o = X5 + off
        p = np.frombuffer(raw[o:o + nb * 256], np.uint32).reshape(nb, 64)
        return (np.array([_f16(int(x)) for x in p[:, :32].reshape(-1)])[:co],
                p[:, 32:].view(np.int32).reshape(-1)[:co].astype(np.float64))
    L, s_in = {}, S_IN
    for n, wp, ci, k, st, sw, pp in LAYERS:
        qs = []
        for o, co in wp:
            if n == 'c5':   # stem: [tap][32 cout][4 cin], only cin 0 is used
                a = np.frombuffer(raw[o:o + 9 * 128], np.int8).reshape(9, 32, 4)[:, :, 0]
                qs.append(a.T.reshape(32, 1, 3, 3)[:, :, :, ::-1])
            else:
                qs.append(w3x3(o, ci, co, st) if k == 3 else w1x1(o, ci, co))
        m = np.concatenate([params(o, co)[0] for o, co in pp]); b = np.concatenate([params(o, co)[1] for o, co in pp])
        si = S_HEAD_IN if n in HEADS else s_in
        so = si * sw * 512 / m.max()                       # per-tensor requant: s_out = s_in * s_w * 2^9 / m
        L[n] = dict(q=np.concatenate(qs, 0).astype(np.int8), m=m, b=b, s_w=sw, s_in=si, s_out=so,
                    zp_out=HEAD_ZP.get(n, 0), stride=st, k=k)
        if n not in ('c19',) + HEADS: s_in = so
    return L

class Det(nn.Module):
    """quant=True adds fake quantization at Meta's activation scales (uint8), as the int8 ONNX export uses."""
    def __init__(self, ctx, quant=False, features=False):
        super().__init__(); self.L = decode(ctx); self.quant = quant; self.features = features
        for n, l in self.L.items():
            self.register_buffer(n + '_w', torch.tensor(l['q'].astype(np.float32) * l['s_w']))
            self.register_buffer(n + '_b', torch.tensor((l['s_in'] * l['s_w'] * l['b'] - l['s_out'] * l['zp_out']).astype(np.float32)))
    def fq(self, x, s, zp):
        return torch.fake_quantize_per_tensor_affine(x, float(s), int(zp), 0, 255) if self.quant else x
    def cv(self, n, x, relu=True):
        l = self.L[n]
        y = F.conv2d(x, getattr(self, n + '_w'), getattr(self, n + '_b'), stride=l['stride'], padding=l['k'] // 2)
        return self.fq(F.relu(y) if relu else y, l['s_out'], l['zp_out'])
    def forward(self, images):
        N = images.shape[0]
        x = self.fq(images.reshape(N * 4, 1, 128, 160), S_IN, 0)
        for n in ('c5', 'c6', 'c7', 'c8', 'c9', 'c10', 'c11'): x = self.cv(n, x)
        x = x.reshape(N, 1024, 16, 20)                          # the 4 cameras stacked, camera-major
        for n in ('c13', 'c14', 'c15', 'c16'): x = self.cv(n, x)
        f = self.cv('c17', x)
        h = self.cv('c19', f).reshape(N * 4, 128, 4, 5)         # split back per camera
        xy = self.cv('c23', h, relu=False).mean((2, 3)).reshape(N, 4, 2, 2)
        size = F.relu(self.cv('hA', h, relu=False).mean((2, 3))).reshape(N, 4, 2)
        score = torch.sigmoid(self.cv('hB', h, relu=False).mean((2, 3))).reshape(N, 4, 2)
        return (xy, size, score, f) if self.features else (xy, size, score)

def prep(images, rotate=True):
    """4 gray uint8 camera images (any size) -> [1,4,128,160] float input. rotate: turn each by 180 degrees
    (UmeTrack's sample recordings; check the Frame's own orientation on real data)."""
    import cv2
    out = []
    for im in images:
        im = np.ascontiguousarray(im[::-1, ::-1] if rotate else im)
        out.append(cv2.resize(im, (160, 128), interpolation=cv2.INTER_AREA))
    return torch.tensor(np.stack(out)[None].astype(np.float32) / 255.)
