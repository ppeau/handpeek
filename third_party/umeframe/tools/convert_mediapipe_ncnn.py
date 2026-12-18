#!/usr/bin/env python3
# Converts MediaPipe's hand models (third_party/mediapipe/*.onnx, Apache-2.0) to ncnn for mediapipe_engine = ncnn,
# writing <name>.ncnn.param / .bin next to them, then checks them against ONNX Runtime.
#
#   pip install pnnx ncnn onnx onnxruntime numpy
#   tools/convert_mediapipe_ncnn.py [third_party/mediapipe]
#
# pnnx converts everything except MediaPipe's "channel padding" (an ONNX Pad that adds empty channels at the end),
# which it leaves as an unknown "Pad" layer; it's rewritten as ncnn's Padding (7 = channels in front, 8 = behind),
# with the amounts pnnx logged. Weights are stored as 16-bit floats (pnnx's default): half the size, and on the
# Frame ncnn calculates in 16 bits anyway. Checked 2026-12-06 (pnnx and ncnn 20261020): with 32-bit weights the
# outputs match ONNX Runtime within 0.002 px; with 16-bit weights within ~1 px on the detector's 192 px image and
# 0.15 px on the landmark model's 224 px crop. tests/test_models.cpp checks the C++ side the same way.
import os
import re
import shutil
import subprocess
import sys
import tempfile

import numpy as np

MODELS = [('palm_detection_lite', 192, 2), ('hand_detector', 192, 2),
          ('hand_landmark_lite', 224, 4), ('hand_landmarks_detector', 224, 4)]


def patch_pad(param, log):
    pads = {m.group(1): [int(v) for v in m.group(2).split(',')]
            for m in re.finditer(r'ignore Pad (\S+) param pads=\(([-0-9,]+)\)', log)}
    out, n = [], 0
    for line in open(param).read().split('\n'):
        f = line.split()
        if f and f[0] == 'Pad':
            p = pads[f[1]]
            # NCHW: begins then ends. Only channel padding is expected (MediaPipe's channel_padding).
            if len(p) != 8 or any(p[i] for i in (0, 2, 3, 4, 6, 7)):
                sys.exit(f'{param}: {f[1]} pads {p}: not channel-only padding, not handled')
            line = f"{'Padding':<24} {f[1]:<24} 1 1 {f[4]} {f[5]} 0=0 1=0 2=0 3=0 4=0 5=0.000000e+00 7={p[1]} 8={p[5]}"
            n += 1
        out.append(line)
    open(param, 'w').write('\n'.join(out))
    return n


def convert(src_dir, name, size):
    with tempfile.TemporaryDirectory() as tmp:
        shutil.copy(os.path.join(src_dir, name + '.onnx'), tmp)
        r = subprocess.run(['pnnx', name + '.onnx', f'inputshape=[1,{size},{size},3]'], cwd=tmp,
                           capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f'pnnx failed on {name}:\n{r.stdout}\n{r.stderr}')
        param = os.path.join(tmp, name + '.ncnn.param')
        n = patch_pad(param, r.stdout + r.stderr)
        if 'Pad ' in open(param).read().replace('Padding', ''):
            sys.exit(f'{name}: an unknown Pad layer is left')
        for ext in ('.ncnn.param', '.ncnn.bin'):
            shutil.copy(os.path.join(tmp, name + ext), src_dir)
    print(f'{name}: converted ({n} channel paddings rewritten)')


def check(src_dir, name, size, outs):
    import ncnn
    import onnxruntime as ort
    s = ort.InferenceSession(os.path.join(src_dir, name + '.onnx'))
    net = ncnn.Net()
    if net.load_param(os.path.join(src_dir, name + '.ncnn.param')) or net.load_model(os.path.join(src_dir, name + '.ncnn.bin')):
        sys.exit(f'{name}: ncnn files did not load')
    rng = np.random.default_rng(1)
    yy, xx = np.mgrid[0:size, 0:size] / size
    images = [0.5 + 0.4 * np.sin(xx * 9) * np.cos(yy * 7), ((xx - .5) ** 2 + (yy - .55) ** 2 < .04) * 0.9,
              rng.random((size, size))]
    worst = [0.0] * outs
    for im in images:
        x = np.repeat(im.astype(np.float32)[..., None], 3, 2)
        ref = s.run(None, {'input_1': x[None]})
        ex = net.create_extractor()
        ex.input('in0', ncnn.Mat(np.ascontiguousarray(x)))
        for k in range(outs):
            _, m = ex.extract(f'out{k}')
            a, b = np.array(m).reshape(-1), ref[k].reshape(-1)
            if a.size != b.size:
                sys.exit(f'{name}: output {k} has {a.size} values, ONNX {b.size}')
            worst[k] = max(worst[k], float(np.abs(a - b).max() / max(1e-6, np.abs(b).max())))
    print(f'{name}: largest difference from ONNX Runtime, as a share of each output\'s range: ' +
          ', '.join(f'out{k} {w:.2%}' for k, w in enumerate(worst)))
    if max(worst) > 0.05:  # the 3D points (out3) span only ~6 cm: 2.4% there is ~1.4 mm
        sys.exit(f'{name}: too far from ONNX Runtime')


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'third_party', 'mediapipe')
    for name, size, outs in MODELS:
        convert(src, name, size)
        check(src, name, size, outs)


if __name__ == '__main__':
    main()
