#!/usr/bin/env python3
"""Export Meta's hand detector DET_ENC_V81 (det_v81.py) to ONNX for the Frame tracker.

  export_det_onnx.py <det_d0.ctx> <out_dir>
  -> det_v81.onnx       float
     det_v81_int8.onnx  QuantizeLinear/DequantizeLinear at Meta's activation scales (uint8) with Meta's int8 weights
                        (per tensor, no calibration); closest to the Quest (emulator R2: positions 0.993, score 0.98)

I/O (batch N is dynamic):
  images      [N,4,128,160] float 0-1   4 cameras, 160x128 each, raw orientation (see det_v81.py)
  hand_xy     [N,4,2,2]   per camera, per hand (0 left, 1 right): (x, y) in 0-1 of that camera's input image
  hand_size   [N,4,2]     box-size-like value [I]
  hand_score  [N,4,2]     hand present, 0-1 (Meta's cut-off: 0.6)
The output files hold Meta's weights: keep them private, like the fwdpe_*.onnx files."""
import os, sys, numpy as np, torch
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from det_v81 import Det, LAYERS

NAMES = [l[0] for l in LAYERS]

def int8_weights(path, L):
    """Point each Conv at DequantizeLinear(int8 weight, per-tensor scale) / DequantizeLinear(int32 bias)."""
    import onnx
    from onnx import helper, numpy_helper
    m = onnx.load(path); g = m.graph
    convs = [n for n in g.node if n.op_type == 'Conv']
    assert len(convs) == len(NAMES), (len(convs), len(NAMES))
    new = []
    for n, name in zip(convs, NAMES):
        l = L[name]; sw = np.float32(l['s_w']); sb = np.float32(l['s_in'] * l['s_w'])
        bq = np.round(l['b'] - l['s_out'] * l['zp_out'] / (l['s_in'] * l['s_w'])).astype(np.int32)
        for nm, arr, sc, zp in ((name + '_wq', l['q'], sw, np.int8(0)), (name + '_bq', bq, sb, np.int32(0))):
            g.initializer.extend([numpy_helper.from_array(arr, nm), numpy_helper.from_array(np.array(sc), nm + '_s'),
                                  numpy_helper.from_array(np.array(zp), nm + '_z')])
            new.append(helper.make_node('DequantizeLinear', [nm, nm + '_s', nm + '_z'], [nm + '_dq'], name=nm + '_DQ'))
        n.input[1] = name + '_wq_dq'; n.input[2] = name + '_bq_dq'
    nodes = new + list(g.node); used = {i for n in nodes for i in n.input}
    del g.node[:]; g.node.extend(n for n in nodes if not (n.op_type == 'Constant' and n.output[0] not in used))
    for i in list(g.initializer):
        if i.name not in used: g.initializer.remove(i)
    onnx.checker.check_model(m); onnx.save(m, path)

def main(ctx, out):
    os.makedirs(out, exist_ok=True)
    io = dict(input_names=['images'], output_names=['hand_xy', 'hand_size', 'hand_score'])
    for quant in (False, True):
        net = Det(ctx, quant=quant).eval(); p = os.path.join(out, 'det_v81' + ('_int8' if quant else '') + '.onnx')
        torch.onnx.export(net, (torch.rand(1, 4, 128, 160),), p, opset_version=17, dynamo=False,
                          dynamic_axes={k: {0: 'N'} for k in io['input_names'] + io['output_names']}, **io)
        if quant: int8_weights(p, net.L)
        print('wrote', p)

if __name__ == '__main__':
    if len(sys.argv) != 3: sys.exit(__doc__)
    with torch.no_grad(): main(sys.argv[1], sys.argv[2])
