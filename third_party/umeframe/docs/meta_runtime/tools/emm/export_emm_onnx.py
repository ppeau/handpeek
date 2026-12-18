"""Export the EMM rebuild to ONNX from your own emm.pte.
usage: python export_emm_onnx.py emm.pte out_dir
Writes emm_v1.onnx (float) and emm_v1_q.onnx (fake-quant, closer to the HTP int8 path).
Inputs: joint_angles [2,2,20] (time, hand, angle; rad), wrist [2,2,4,4] (rigid, mm),
hidden [1,2,256] (zeros on first frame). Outputs: angles [1,6,2,20],
translation [1,6,2,3], rotation [1,6,2,3,3], hidden [1,2,256]."""
import sys, os, torch
from emm_v1 import load_weights, EMM
pte, out = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else '.'
P = load_weights(pte)
ex = (torch.zeros(2, 2, 20), torch.eye(4).repeat(2, 2, 1, 1), torch.zeros(1, 2, 256))
for name, q in (('emm_v1.onnx', False), ('emm_v1_q.onnx', True)):
    m = EMM(P, quant=q).eval()
    torch.onnx.export(m, ex, os.path.join(out, name), opset_version=17, dynamo=False,
                      input_names=['joint_angles', 'wrist', 'hidden'],
                      output_names=['angles', 'translation', 'rotation', 'hidden_out'])
    print('wrote', name)
