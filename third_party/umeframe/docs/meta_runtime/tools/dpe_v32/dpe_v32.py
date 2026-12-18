#!/usr/bin/env python3
"""Meta's DPEV32MG hand pose network (Quest firmware), rebuilt in PyTorch from its ExecuTorch program.

  boltnn_extract_ctx.py DPEV32MG.pte v32   ->  v32_d0.ctx (image encoder), v32_d1.ctx (fusion + heads)
  net = DPE32('DPEV32MG.pte', 'v32_d0.ctx', 'v32_d1.ctx', views=2)   # params=None: head biases from the context

Encoder (delegate 0): 29 int8 convs decoded exactly (weights, per-channel multipliers, biases, activation chain).
Heads (delegate 1): int8 weights decoded exactly; each conv's bias is beta*m*2^-9*stored + alpha*m*2^-9*sum(q) - gamma
with beta = 256*s_out, alpha = s_out*zp_in, gamma = s_out*zp_out read from the context's tensor descriptors (computed_params).
No emulator fit is needed. CPU glue between the delegates (FTL, skeleton encoder, view affine) comes from the .pte.
Same I/O as the backend's fwdpe_*.onnx."""
import os, sys, struct, numpy as np, torch, torch.nn as nn, torch.nn.functional as F
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from boltnn_encoder import weights
from boltnn_decode import f16
from ftl_reference import apply_ftl_torch as ftl

_F32 = lambda x: struct.unpack('<f', struct.pack('<I', int(x)))[0]

def descriptors(raw):
    """Tensor descriptors in a context: {id: (zero point, scale)} from the (0x8000id, zp, scale) triples."""
    a = np.frombuffer(raw[:len(raw) // 4 * 4], '<u4'); f = a.view('<f4'); D = {}
    for i in np.nonzero((a[:-2] >> 16) == 0x8000)[0]:
        if a[i + 1] < 70000 and 1e-12 < f[i + 2] < 10: D.setdefault(int(a[i] & 0xffff), (int(a[i + 1]), float(f[i + 2])))
    return D

# ---------------------------------------------------------------- delegate 0: image encoder
B0 = -8285456      # d0 data base: weights/params at v*64 + B0
ORDER = [(0x6b, 'stem'), (0x75, 's1b1c1'), (0x7a, 's1b1c2'), (0x80, 's1b2c1'), (0x85, 's1b2c2'), (0x8b, 's2b1c1'), (0x90, 's2b1ds'),
         (0x95, 's2b1c2'), (0x9b, 's2b2c1'), (0xa0, 's2b2c2'), (0xa6, 's2b3c1'), (0xab, 's2b3c2'), (0xb1, 's3b1c1'), (0xb6, 's3b1ds'),
         (0xbb, 's3b1c2'), (0xc1, 's3b2c1'), (0xc6, 's3b2c2'), (0xcc, 's3b3c1'), (0xd1, 's3b3c2'), (0xd7, 's3b4c1'), (0xdc, 's3b4c2'),
         (0xe2, 's3b5c1'), (0xe7, 's3b5c2'), (0xf5, 's4b1c1'), (0xed, 's4b1ds'), (0xfd, 's4b1c2'), (0x106, 's4b2c1'), (0x10e, 's4b2c2'),
         (0x119, 'proj')]
# block: descriptor ids of (input, c1 out, c2 out, downsample out, add out) in the d0 context. The scales and zero
# points themselves are read from your context when the encoder loads (load_d0_scales), so none of Meta's values are here.
D0_IDS = {'s1b1': (0x36, 0x3c, 0x3d, None, 0x3f), 's1b2': (0x3f, 0x41, 0x42, None, 0x43), 's2b1': (0x43, 0x54, 0x58, 0x56, 0x59),
          's2b2': (0x59, 0x5d, 0x5e, None, 0x5f), 's2b3': (0x5f, 0x60, 0x61, None, 0x62), 's3b1': (0x62, 0x70, 0x76, 0x74, 0x79),
          's3b2': (0x79, 0x7a, 0x7e, None, 0x7f), 's3b3': (0x7f, 0x80, 0x81, None, 0x82), 's3b4': (0x82, 0x83, 0x84, None, 0x85),
          's3b5': (0x85, 0x86, 0x87, None, 0x88), 's4b1': (0x88, 0x95, 0x97, 0x94, 0x98), 's4b2': (0x98, 0x9c, 0x9d, None, 0x9e)}
D0_STEM, D0_POOL, D0_PROJ_IN, D0_PROJ_OUT = 0x32, 0x36, 0x03, 0x05
# filled by load_d0_scales(): block -> (s_in, c1_out, c2_out, zp2, ds_out, zp_ds); add output scales; stem/pool/proj
CH = {k: None for k in D0_IDS}; ADD_OUT = {}; STEM = POOL = PROJ = None

def load_d0_scales(raw):
    global STEM, POOL, PROJ
    D = descriptors(raw); s = lambda i: D[i][1]; z = lambda i: D[i][0]
    for blk, (i, c1, c2, ds, ad) in D0_IDS.items():
        CH[blk] = (s(i), s(c1), s(c2), z(c2), s(ds) if ds else None, z(ds) if ds else None); ADD_OUT[blk] = s(ad)
    STEM = (1 / 255.0, s(D0_STEM)); POOL = s(D0_POOL); PROJ = (s(D0_PROJ_IN), s(D0_PROJ_OUT), z(D0_PROJ_OUT))   # proj: 16-bit in/out
S2 = {'s2b1c1', 's3b1c1', 's4b1c1', 's2b1ds', 's3b1ds', 's4b1ds'}

def d0_records(raw):
    """{group: dict(shape [kh,kw,ci,co], s_w, w_v, p_v)} from the d0 const records (0x10000001)."""
    a = np.frombuffer(raw[:len(raw) // 4 * 4], '<u4').astype(np.int64)
    C, shp = {}, {}
    for k in np.nonzero((a[:-20] == 0x10000001) & np.isin(a[3:-17], [6, 8, 10]))[0]:
        r = [int(x) for x in a[k:k + 20]]; g, t = r[1], r[3]
        if (a[k - 1] >> 16) != 0x1303: continue
        d = C.setdefault(g, {})
        if t == 8:
            if r[6] >> 16 == 0x4000: n = {0x40001000: 1, 0x40001010: 2}[r[6]]; d['p_v'] = r[7 + n]
            else: d['p_v'] = r[5]
            continue
        d['s_w'] = _F32(r[6]); sh = None; d['w_v'] = r[8]
        for j, x in enumerate(r[:12]):
            if x in (0x40001111, 0x40001100):
                sh = list(r[j + 1:j + 5]) if x == 0x40001111 else [1, 1] + list(r[j + 1:j + 3]); d['w_v'] = r[j + 5] if x == 0x40001111 else r[j + 3]
        ids = [x & 0xffff for x in r[4:8] if x >> 16 == 0x8000]
        if sh:
            sh[3] &= 0xffff
            for i in ids: shp[i] = sh
        else: sh = next(shp[x] for x in r[4:8] if x in shp)
        d['shape'] = sh
    return C

def fq(x, s, zp, bits=8): return (torch.clamp(torch.round(x / s) + zp, 0, 2 ** bits - 1) - zp) * s

class EncV32(nn.Module):
    """Image encoder: [N,1,96,96] (0-1) -> [N,60,4,4]. P: float weights; Q: Meta's int8 tensors (for the int8 export)."""
    def __init__(self, ctx):
        super().__init__(); raw = open(ctx, 'rb').read(); load_d0_scales(raw); C = d0_records(raw); self.P = {}; self.Q = {}
        io = {'stem': (STEM[0], STEM[1], 0), 'proj': PROJ}
        for blk, (si, c1, c2, z2, dso, zds) in CH.items():
            io[blk + 'c1'] = (si, c1, 0); io[blk + 'c2'] = (c1, c2, z2)
            if dso: io[blk + 'ds'] = (si, dso, zds)
        for g, n in ORDER:
            d = C[g]; kh, kw, ci, co = d['shape']; o = d['w_v'] * 64 + B0; st = 2 if n in S2 else 1
            if n == 'stem':
                q = np.frombuffer(raw[o:o + 512], np.int8).reshape(4, 32, 4).transpose(1, 0, 2).reshape(32, 16)[:, :9].reshape(32, 1, 3, 3).astype(np.int64)
            else: q = weights(raw, o, ci, co, kh, st)
            nb = (co + 31) // 32; po = d['p_v'] * 64 + B0
            p = np.frombuffer(raw[po:po + nb * 256], np.uint32).reshape(nb, 64)
            m = np.array([f16(int(x)) for x in p[:, :32].reshape(-1)])[:co] * 2.0 ** -9; b = p[:, 32:].view(np.int32).reshape(-1)[:co].astype(np.float64)
            si, so, zo = io[n]
            bs = 256.0 if n == 'proj' else 1.0   # 16-bit output: bias stored in 1/256 units
            self.P[n] = (torch.tensor(q * (m * so / si)[:, None, None, None], dtype=torch.float32), torch.tensor(so * (bs * m * b - zo), dtype=torch.float32), st, so, zo)
            self.Q[n] = dict(q=q.astype(np.int8), m=m * 2 ** 9, b=b.astype(np.int32), s_in=si, s_out=so, zp_out=zo, stride=st, k=kh)
        self.quant = False
    def conv(self, n, x, pad, relu):
        w, b, st, so, zo = self.P[n]; y = F.conv2d(x, w, b, stride=st, padding=pad)
        if relu: y = F.relu(y)
        return fq(y, so, zo) if self.quant else y
    def forward(self, img):
        x = fq(img, 1 / 255., 0) if self.quant else img
        x = F.max_pool2d(self.conv('stem', x, 1, True), 2)
        if self.quant: x = fq(x, POOL, 0)
        for blk in CH:
            y = self.conv(blk + 'c2', self.conv(blk + 'c1', x, 1, True), 1, False)
            r = self.conv(blk + 'ds', x, 0, False) if blk + 'ds' in self.P else x
            x = F.relu(y + r)
            if self.quant: x = fq(x, ADD_OUT[blk], 0)
        if not self.quant: return self.conv('proj', x, 0, False)
        return fq(F.conv2d(fq(x, PROJ[0], 0, 16), self.P['proj'][0], self.P['proj'][1]), PROJ[1], PROJ[2], 16)

# ---------------------------------------------------------------- delegate 1: fusion + heads
B1 = -12511112
G = dict(vis=0x197, f0=0x19c, f1=0x1a8, f2=0x1b0, t6=0x1dd, t7=0x1ee, t8=0x1f8, p9=0x22c, p10=0x237, p11=0x24a, p12=0x24f, p13=0x257,
         s1=0x215, s2=0x227, s3=0x23d, e14=0x1c6, e15=0x1d7, mv=0x1cb)

def d1_records(raw):
    a = np.frombuffer(raw[:len(raw) // 4 * 4], '<u4').astype(np.int64)
    C, shp = {}, {}
    for k in np.nonzero(a[:-20] == 0x10000004)[0]:
        if (a[k - 1] >> 16) != 0x1303: continue
        r = [int(x) for x in a[k:k + 20]]; g, t = r[1], r[3]
        if t not in (5, 7, 9, 13): continue
        d = C.setdefault(g, {})
        if t == 7:
            if r[6] >> 16 == 0x4000: n = {0x40001000: 1, 0x40001010: 2}[r[6]]; d.setdefault('p_v', r[7 + n])
            else: d.setdefault('p_v', r[5])
            continue
        d['s_w'] = _F32(r[6]); sh = None; d['w_v'] = r[8]
        for j, v in enumerate(r[:12]):
            if v in (0x40001111, 0x40001100):
                sh = list(r[j + 1:j + 5]) if v == 0x40001111 else [1, 1] + list(r[j + 1:j + 3]); d['w_v'] = r[j + 5] if v == 0x40001111 else r[j + 3]
        ids = [v & 0xffff for v in r[4:8] if v >> 16 == 0x8000]
        if sh:
            for i in ids: shp[i] = sh
        else: sh = next((shp[v] for v in r[4:8] if v in shp), None)
        d['shape_raw'] = sh
        if sh: d['shape'] = sh[:3] + [sh[3] & 0xffff]
    return C

def load_head(ctx):
    """{group: dict(w float weights, kb m*2^-9*stored bias, q int8 weights, k m*2^-9, b_raw)}"""
    raw = open(ctx, 'rb').read(); out = {}
    for g, d in d1_records(raw).items():
        if not d.get('shape') or d.get('p_v') is None: continue
        kh, kw, ci, co = d['shape']; cip = d['shape_raw'][2]; o = d['w_v'] * 64 + B1; nb = (co + 31) // 32
        if kh == 1:
            if cip % 32 == 0:   # d1 1x1 layout: [cin/32][cout/32][8 rows][32 cout][4 cin]
                cg = cip // 32
                q = np.frombuffer(raw[o:o + nb * cg * 8 * 128], np.int8).reshape(cg, nb, 8, 32, 4).transpose(1, 3, 0, 2, 4).reshape(nb * 32, cg * 32)[:co, :, None, None]
            else:
                rows = (cip + 3) // 4
                q = np.frombuffer(raw[o:o + nb * rows * 128], np.int8).reshape(nb, rows, 32, 4).transpose(0, 2, 1, 3).reshape(nb * 32, rows * 4)[:co, :, None, None]
        else:
            cg = (cip + 31) // 32
            a = np.frombuffer(raw[o:o + nb * cg * kh * kw * 8 * 128], np.int8).reshape(nb, cg, kh * kw, 8, 32, 4)
            q = a.transpose(0, 4, 1, 3, 5, 2).reshape(nb * 32, cg * 32, kh, kw)[:co, :, :, ::-1]
        po = d['p_v'] * 64 + B1; p = np.frombuffer(raw[po:po + nb * 256], np.uint32).reshape(nb, 64)
        m = np.array([f16(int(x)) for x in p[:, :32].reshape(-1)])[:co]; b = p[:, 32:].view(np.int32).reshape(-1)[:co].astype(np.float64)
        sw = d['s_w'] * m / m.max()
        out[g] = dict(w=(q * sw[:, None, None, None]).astype(np.float32), kb=m * 2 ** -9 * b, q=q.astype(np.float32), k=m * 2 ** -9, b_raw=b)
    return out

# conv -> descriptor ids (output, input) in the d1 context; input None = zero point 0 (a ReLU/add output). All head
# outputs are 16-bit, so the stored bias is in 1/256 units: beta = 256*s_out, alpha = s_out*zp_in, gamma = s_out*zp_out.
HEAD_IO = dict(f0=(0x7e, 0x40), f1=(0x81, 0x7e), f2=(0x82, 0x81), t6=(0x9c, 0x6f), t7=(0xa3, 0x9c), t8=(0x71, 0xa3),
               p9=(0xb7, 0x71), p10=(0xc3, 0xb7), p11=(0xc8, None), p12=(0xc9, 0xc8), p13=(0xce, None),
               s1=(0xc7, 0x71), s2=(0xcb, 0xc7), s3=(0xd2, None), e14=(0x98, 0x6f), e15=(0x9e, 0x98), mv=(0x88, 0x6f))

def computed_params(ctx):
    """Head state dict (lb, a, g per conv) from the d1 context's tensor descriptors: no emulator fit."""
    D = descriptors(open(ctx, 'rb').read()); sd = {}
    for k in G:
        if k not in HEAD_IO:   # vis: not used by the pose network
            sd['lb.' + k], sd['a.' + k], sd['g.' + k] = torch.tensor(-12.0), torch.tensor(0.0), torch.tensor(0.0); continue
        o, i = HEAD_IO[k]; zo, so = D[o]; zi = D[i][0] if i is not None else 0
        sd['lb.' + k] = torch.tensor(float(np.log(256 * so))); sd['a.' + k] = torch.tensor(float(so * zi)); sd['g.' + k] = torch.tensor(float(so * zo))
    return sd

class Head(nn.Module):
    """Delegate 1 with fitted bias scalars (lb = log beta, a = alpha, g = gamma per conv)."""
    def __init__(self, ctx):
        super().__init__(); H = load_head(ctx); self.W, self.KB, self.KQ = {}, {}, {}
        for k, g in G.items():
            self.W[k] = torch.tensor(H[g]['w']); self.KB[k] = torch.tensor(H[g]['kb'], dtype=torch.float32)
            self.KQ[k] = torch.tensor(H[g]['k'] * H[g]['q'].sum(axis=(1, 2, 3)), dtype=torch.float32)
        self.lb = nn.ParameterDict({k: nn.Parameter(torch.tensor(-12.0)) for k in G})
        self.g = nn.ParameterDict({k: nn.Parameter(torch.tensor(0.0)) for k in G})
        self.a = nn.ParameterDict({k: nn.Parameter(torch.tensor(0.0)) for k in G})
    def cv(self, k, x, pad=0, relu=False):
        w = self.W[k]
        if w.shape[1] > x.shape[1]: x = F.pad(x, (0, 0, 0, 0, 0, w.shape[1] - x.shape[1]))
        y = F.conv2d(x, w, torch.exp(self.lb[k]) * self.KB[k] + self.a[k] * self.KQ[k] - self.g[k], padding=pad)
        return F.relu(y) if relu else y

# ---------------------------------------------------------------- CPU glue (.pte constants) and the whole network
def pte_consts(pte):
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    from pte_read import read_pte  # no executorch needed
    prog = read_pte(open(pte, 'rb').read())
    vals = prog.execution_plan[0].values; cb = prog.constant_buffer
    c = lambda i: torch.tensor(np.frombuffer(bytes(cb[vals[i].val.data_buffer_idx].storage), np.float32).reshape(list(vals[i].val.sizes)).copy())
    return dict(W=c(0), b=c(1), bn_w=c(2), bn_b=c(3), bn_m=c(6), bn_v=c(7))

class DPE32(nn.Module):
    """forward(images [B,V,96,96] 0-1, xf_view [B,V,4,4], xf_canon [B,4,4], mem_in [B,18,4,4], xf_mem [B,4,4], skel_axes, skel_rest [B,22,3])
    -> joint_angles [B,20], wrist_pts [B,7,3], sigmas [B,21], mem_out [B,18,4,4], hand_existence [B]  (scale_head: -> log scale [B])
    mg_features: + mv_img_features [B,128] (input of the microgesture model, mg_v32/)"""
    def __init__(self, pte, ctx0, ctx1, params=None, views=2, scale_head=False, mg_features=False):
        super().__init__(); self.enc = EncV32(ctx0); self.h = Head(ctx1); self.V = views; self.scale_head = scale_head
        self.mg_features = mg_features   # also return mv_img_features [B,128], the microgesture model's per-frame input
        self.h.load_state_dict(torch.load(params) if params else computed_params(ctx1)); self.k = pte_consts(pte)
        # sqrt(var + eps) worked out here, correctly rounded: left to the ONNX export, torch folds it on the CPU and on some
        # PCs gets the last bit of one value different, so the built files' bytes (not their results) differed per PC.
        v = self.k['bn_v'].numpy().astype(np.float32)
        self.bn_den = torch.from_numpy(np.sqrt((v + np.float32(1e-5)).astype(np.float64)).astype(np.float32))
        for p in self.h.parameters(): p.requires_grad_(False)
    def skel(self, axes, rest):
        k = self.k; x = torch.cat([axes, rest], -1).reshape(axes.shape[0], 132) @ k['W'].T + k['b']
        x = x.reshape(-1, 4, 4, 4); x = (x - k['bn_m'][:, None, None]) / self.bn_den[:, None, None] * k['bn_w'][:, None, None] + k['bn_b'][:, None, None]
        return F.relu(x)
    def forward(self, images, xf_view, xf_canon, mem_in, xf_mem, skel_axes=None, skel_rest=None):
        h = self.h; B = images.shape[0]; V = self.V
        pv = self.enc(images.reshape(B * V, 1, 96, 96))
        if V == 1: img = ftl(xf_view.reshape(B, 4, 4), pv, 0.5)
        else:
            f = ftl(xf_view.reshape(B * V, 4, 4), pv, 0.5).reshape(B, V * 60, 4, 4)
            img = ftl(xf_canon, h.cv('f2', h.cv('f1', h.cv('f0', f, relu=True), relu=True)), 0.5)
        mem = ftl(xf_mem, mem_in, 0.5)
        t = h.cv('t8', h.cv('t7', h.cv('t6', torch.cat([mem, img], 1), relu=True), relu=True))
        mem_out, temporal = t[:, :18], t[:, 18:]
        if self.scale_head:
            a = F.relu(h.cv('s2', h.cv('s1', temporal, 1, True), 1) + temporal)
            return F.adaptive_avg_pool2d(h.cv('s3', a), 1).flatten(1)[:, 0]
        x = torch.cat([temporal, self.skel(skel_axes, skel_rest)], 1)
        a = F.relu(h.cv('p10', h.cv('p9', x, 1, True), 1) + x); a = F.relu(h.cv('p12', h.cv('p11', a, 1, True), 1) + a)
        pf = F.adaptive_avg_pool2d(h.cv('p13', a), 1).flatten(1)
        sg = torch.clamp(F.softplus(pf[:, 41:62]), min=1e-5)
        he = torch.sigmoid(F.adaptive_avg_pool2d(h.cv('e15', h.cv('e14', img, 0, True)), 1).reshape(-1))
        out = (pf[:, :20], pf[:, 20:41].reshape(B, 7, 3), sg, mem_out, he)
        return out + (h.cv('mv', img).flatten(1),) if self.mg_features else out
