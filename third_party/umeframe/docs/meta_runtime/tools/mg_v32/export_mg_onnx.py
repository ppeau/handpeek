#!/usr/bin/env python3
"""Export Meta's microgesture model MGV32MG (mg_v32.py) to ONNX.

  export_mg_onnx.py inspected/MGV32MG <out_dir>   -> mg_v32.onnx (uint8 QDQ at Meta's scales), mg_v32_float.onnx

I/O (batch N is dynamic; frames oldest first):
  mv_fea [N,128,165]  DPE mv_img_features per frame      ja_fea [N,12,165]  first 12 joint angles per frame (rad)
  logits [N,11]   gesture_probs [N,10] (softmax; order in mg_v32.GESTURES)   state [N,1] (raw logit)
Run once per hand per tracking frame on the last 165 frames. The files hold Meta's weights: keep them private."""
import os, sys, torch
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mg_v32 import MG32, FRAMES

def main(inspected, out):
    os.makedirs(out, exist_ok=True)
    io = dict(input_names=['mv_fea', 'ja_fea'], output_names=['logits', 'gesture_probs', 'state'])
    for quant, name in ((True, 'mg_v32.onnx'), (False, 'mg_v32_float.onnx')):
        net = MG32(inspected, quant=quant).eval(); p = os.path.join(out, name)
        torch.onnx.export(net, (torch.zeros(1, 128, FRAMES), torch.zeros(1, 12, FRAMES)), p, opset_version=17, dynamo=False,
                          dynamic_axes={k: {0: 'N'} for k in io['input_names'] + io['output_names']}, **io)
        print('wrote', p)

if __name__ == '__main__':
    if len(sys.argv) != 3: sys.exit(__doc__)
    with torch.no_grad(): main(sys.argv[1], sys.argv[2])
