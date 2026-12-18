"""Meta ExternalMotionModel (emm.pte) decoder and PyTorch rebuild.

emm.pte is an ExecuTorch program found only in some Quest 3 builds
(odm partition, e.g. 51943020052200520 "experimental"). It predicts the next
6 hand poses from the last two, for latency extrapolation and for bridging
short tracking losses (extrapolateWithEMM / useVelBasedEmmReplacement).

Bring your own firmware: this script reads the weights from your emm.pte at
runtime. No Meta weights are included here.

Pipeline (plan "forward"):
  inputs   joint_angles [2(time),2(hand),20], wrist [2,2,4,4], hidden [1,2,256]
  encode   per hand: d_angles = ja[1]-ja[0]; D = inv(W0) @ W1
           feat(32) = [d_angles(20), D[:3,3](3), D[:3,:3] row-major(9)]
           x = (feat - mean) / std
  network  GRUCell(32 -> 256) (PyTorch r,z,n gate order), batch = hand
           Linear(256 -> 174) = 6 steps x 29
  recover  y = out*out_std + out_mean, per step k:
           angles_k = ja[1] + cumsum(d_angles)
           D_k = [rot6d -> Gram-Schmidt rows | d_trans],  W_k = W_{k-1} @ D_k
  outputs  angles [1,6,2,20], translation [1,6,2,3], rotation [1,6,2,3,3], hidden

Requires: numpy, torch, executorch (only to read the .pte container).
"""
import struct
import numpy as np
import torch
import torch.nn as nn


# ---------------------------------------------------------------- container
def read_pte(path):
    """Return (htp_payload_bytes, consts dict) from emm.pte."""
    import os, sys
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    from pte_read import read_pte  # no executorch needed
    prog = read_pte(open(path, 'rb').read())
    ep = prog.execution_plan[0]
    bufs = [np.frombuffer(bytes(b.storage), np.float32) for b in prog.constant_buffer]
    # constant tensors by size: mean/std [32], out_mean/out_std [29] (in that order)
    v32 = [b for b in bufs if b.size == 32]
    v29 = [b for b in bufs if b.size == 29]
    assert len(v32) == 2 and len(v29) == 2, 'unexpected constants'
    consts = dict(mean=v32[0], std=v32[1], out_mean=v29[0], out_std=v29[1])
    dl = ep.delegates[0]
    assert dl.id == 'HexagonBackend', dl.id
    inner = bytes(prog.backend_delegate_data[dl.processed.index].data)
    q = read_pte(inner)
    dl2 = q.execution_plan[0].delegates[0]
    assert dl2.id == 'HTPBackend', dl2.id
    return bytes(q.backend_delegate_data[dl2.processed.index].data), consts


# ------------------------------------------------------ HTP payload parsing
class FB:
    def __init__(s, b): s.b = b
    def u32(s, o): return struct.unpack_from('<I', s.b, o)[0]
    def i32(s, o): return struct.unpack_from('<i', s.b, o)[0]
    def u16(s, o): return struct.unpack_from('<H', s.b, o)[0]
    def field(s, t, f):
        vt = t - s.i32(t); vl = s.u16(vt)
        if 4 + 2 * f >= vl: return None
        fo = s.u16(vt + 4 + 2 * f)
        return t + fo if fo else None
    def ref(s, t, f):
        p = s.field(t, f)
        return None if p is None else p + s.u32(p)
    def vec_u32(s, v): return [s.u32(v + 4 + 4 * i) for i in range(s.u32(v))]
    def tables(s, v): return [v + 4 + 4 * i + s.u32(v + 4 + 4 * i) for i in range(s.u32(v))]
    def f32(s, t, f):
        p = s.field(t, f)
        return None if p is None else struct.unpack_from('<f', s.b, p)[0]


def parse_payload(pl):
    fb = FB(pl)
    root = fb.u32(0)
    tensors = []
    for t in fb.tables(fb.ref(root, 5)):
        dims = fb.vec_u32(fb.ref(t, 1))
        scale = fb.f32(t, 3)
        data = fb.ref(t, 4)
        tensors.append(dict(dims=dims, scale=scale, data=data))
    nodes = []
    for n in fb.tables(fb.ref(root, 4)):
        ins = fb.vec_u32(fb.ref(n, 3)); outs = fb.vec_u32(fb.ref(n, 4))
        prm = fb.ref(n, 2)
        nodes.append(dict(ins=ins, outs=outs, scale=fb.f32(prm, 0) if prm else None))
    return fb, tensors, nodes


def find_head(pl):
    """Head conv (256->174, padded to 192) lives inside the HTP subgraph blob.
    Params: 6 blocks x [32 x (f16 m, u16 0x40) | 32 x int32 bias];
    weights int8 [6][64][32][4] immediately before."""
    a = np.frombuffer(pl[:len(pl) // 4 * 4], np.uint32)
    hi = (a >> 16) == 0x40
    for i in range(0, len(a) - 384, 1):
        if hi[i:i + 32].all() and hi[i + 64:i + 96].all() and not hi[i + 32:i + 64].any():
            po = i * 4
            wo = po - 6 * 64 * 32 * 4
            if wo > 0: return wo, po
    raise RuntimeError('head params not found')


def load_weights(pte):
    pl, C = read_pte(pte)
    fb, T, N = parse_payload(pl)
    gru = [n for n in N if len(n['ins']) == 6][0]
    ix, ih, iwi, ibi, iwh, ibh = gru['ins']
    qx = [n for n in N if n['outs'] == [ix]][0]['scale']
    qh = [n for n in N if n['outs'] == [ih]][0]['scale']
    def w(t, k):
        d = t['data']
        return (np.frombuffer(pl[d + 4:d + 4 + 768 * k], np.uint8)
                .reshape(24, k // 4, 32, 4).transpose(0, 2, 1, 3)
                .reshape(768, k).astype(np.int64) - 128)
    def b(t):
        d = t['data']; return np.frombuffer(pl[d + 4:d + 4 + 3072], np.int32).astype(np.int64)
    Wi, Wh = w(T[iwi], 32), w(T[iwh], 256)
    bi, bh = b(T[ibi]), b(T[ibh])
    # input zero points: biases have -zp*sum(w) folded in; zp is where the
    # unfolded bias is smallest (x: 169, h: 128 on the known build)
    zpx = min(range(256), key=lambda z: np.median(np.abs(bi + z * Wi.sum(1))))
    zph = 128
    P = dict(zpx=zpx, s_x=qx, s_h=qh)
    P['W_ih'] = Wi * T[iwi]['scale']
    P['W_hh'] = Wh * T[iwh]['scale']
    P['b_ih'] = (bi + zpx * Wi.sum(1)) * T[ibi]['scale']
    P['b_hh'] = (bh + zph * Wh.sum(1)) * T[ibh]['scale']
    h_out = gru['outs'][0]
    head_out = [n for n in N if n['ins'] == [h_out]][0]['outs'][0]
    s_hp, s_o = T[h_out]['scale'], T[head_out]['scale']
    wo, po = find_head(pl)
    W = (np.frombuffer(pl[wo:po], np.int8).reshape(6, 64, 32, 4)
         .transpose(0, 2, 1, 3).reshape(192, 256).astype(np.int64))
    Pm = np.frombuffer(pl[po:po + 1536], np.uint8).reshape(6, 256)
    m = np.concatenate([np.frombuffer(Pm[k, :128].tobytes(), np.float16)[0::2] for k in range(6)]).astype(np.float64)
    bb = np.concatenate([np.frombuffer(Pm[k, 128:].tobytes(), np.int32) for k in range(6)]).astype(np.int64)
    acc = m / 512 * (bb + 128 * W.sum(1))
    zpo = int(round(np.mean(acc[:174])))  # 121 on the known build (output bias ~ 0-mean)
    P['W_o'] = (W * (s_o * m / 512 / s_hp)[:, None])[:174]
    P['b_o'] = (s_o * (acc - zpo))[:174]
    P.update(s_hp=s_hp, s_o=s_o, zpo=zpo)
    P.update(C)
    return P


# --------------------------------------------------------------- the model
def fq(x, s, zp, lo=0, hi=255):
    return (torch.clamp(torch.round(x / s) + zp, lo, hi) - zp) * s


class EMM(nn.Module):
    """forward(ja [2,2,20], wrist [2,2,4,4], hidden [1,2,256]) ->
       (angles [1,6,2,20], translation [1,6,2,3], rotation [1,6,2,3,3], hidden)"""
    def __init__(s, P, quant=False):
        super().__init__()
        s.quant = quant
        s.q = dict(s_x=P['s_x'], zpx=P['zpx'], s_h=P['s_h'], s_hp=P['s_hp'], s_o=P['s_o'], zpo=P['zpo'])
        f = lambda k: torch.tensor(np.asarray(P[k]), dtype=torch.float32)
        s.gru = nn.GRUCell(32, 256)
        with torch.no_grad():
            s.gru.weight_ih.copy_(f('W_ih')); s.gru.weight_hh.copy_(f('W_hh'))
            s.gru.bias_ih.copy_(f('b_ih')); s.gru.bias_hh.copy_(f('b_hh'))
        s.head = nn.Linear(256, 174)
        with torch.no_grad():
            s.head.weight.copy_(f('W_o')); s.head.bias.copy_(f('b_o'))
        for k in ('mean', 'std', 'out_mean', 'out_std'):
            s.register_buffer(k, f(k))

    def encode(s, ja, wr):
        da = ja[1] - ja[0]                          # [2,20]
        # D = inv(W0) @ W1, with W rigid: inv(W) = [R^T | -R^T t]
        R0t = wr[0][:, :3, :3].transpose(1, 2)
        Rd = R0t @ wr[1][:, :3, :3]
        td = (R0t @ (wr[1][:, :3, 3] - wr[0][:, :3, 3])[..., None])[..., 0]
        feat = torch.cat([da, td, Rd.reshape(-1, 9)], -1)
        return (feat - s.mean) / s.std             # [2,32]

    def net(s, x, h):
        q = s.q
        if s.quant:
            x = fq(x, q['s_x'], q['zpx']); h = fq(h, q['s_h'], 128)
        h2 = s.gru(x, h)
        if s.quant: h2 = fq(h2, q['s_hp'], 128)
        y = s.head(h2)
        if s.quant: y = fq(y, q['s_o'], q['zpo'])
        return y, h2

    @classmethod
    def rot6d(s, r):  # r [...,6] = first two rows
        a, b = r[..., :3], r[..., 3:]
        b1 = a / (a.norm(dim=-1, keepdim=True) + 1e-8)
        b2 = b - (b1 * b).sum(-1, keepdim=True) * b1
        b2 = b2 / (b2.norm(dim=-1, keepdim=True) + 1e-8)
        return torch.stack([b1, b2, s.cross(b1, b2)], -2)

    @staticmethod
    def cross(a, b):
        return torch.stack([a[..., 1] * b[..., 2] - a[..., 2] * b[..., 1],
                            a[..., 2] * b[..., 0] - a[..., 0] * b[..., 2],
                            a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]], -1)

    def recover(s, y, ja, wr):  # y [2,174]
        y = y.view(2, 6, 29) * s.out_std + s.out_mean
        ang = ja[1][:, None] + torch.cumsum(y[..., :20], 1)       # [2,6,20]
        R = s.rot6d(y[..., 23:29])                                 # [2,6,3,3]
        t = y[..., 20:23]
        Ws, Wc = [], wr[1]
        for k in range(6):
            Rk = Wc[:, :3, :3] @ R[:, k]
            tk = Wc[:, :3, 3] + (Wc[:, :3, :3] @ t[:, k, :, None])[..., 0]
            Wc = torch.cat([torch.cat([Rk, tk[..., None]], -1), wr[1][:, 3:4]], -2)
            Ws.append(Wc)
        Wp = torch.stack(Ws, 1)                                    # [2,6,4,4]
        P = lambda z: z.transpose(0, 1)[None]                      # -> [1,6,2,...]
        return P(ang), P(Wp[..., :3, 3]), P(Wp[..., :3, :3])

    def forward(s, ja, wrist, hidden):
        x = s.encode(ja, wrist)
        y, h2 = s.net(x, hidden[0])
        a, t, R = s.recover(y, ja, wrist)
        return a, t, R, h2[None]
