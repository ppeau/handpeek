# Static 8-bit quantization (QDQ, per-channel weights) of the UmeTrack ONNX models, calibrated on real crops.
import pickle
import sys

import os

from onnxruntime.quantization import CalibrationDataReader, CalibrationMethod, QuantFormat, QuantType, quantize_static
from onnxruntime.quantization.shape_inference import quant_pre_process

import glob
import struct

import numpy as np

# Usage: quantize.py [onnx_dir] [backbone|backbone_tail] [--from-frame DIR]
#   --from-frame DIR: calibrate on network inputs saved on the Frame (umetrack_calib_dir in handtracking.conf),
#   i.e. the user's own hands and cameras, instead of the sample recordings in $FHT_UME_CALIB (/tmp/ume_calib.pkl).
args = [a for a in sys.argv[1:] if not a.startswith("--")]
D = args[0] if len(args) > 0 else "/tmp/ume_onnx"
MODE = args[1] if len(args) > 1 else "backbone"
CALIB = os.environ.get("FHT_UME_CALIB", "/tmp/ume_calib.pkl")  # crops saved by onnx_run.py (DUMP=)
FROM = sys.argv[sys.argv.index("--from-frame") + 1] if "--from-frame" in sys.argv else None


def load_frame_samples(d):
    """calib_<V>v_<n>.bin files written by fht-trackerd -> {1: [feeds], 2: [feeds]}"""
    out = {1: [], 2: []}
    for path in sorted(glob.glob(f"{d}/calib_*v_*.bin")):
        b = open(path, "rb").read()
        assert b[:4] == b"FHTC", path
        V, n = struct.unpack_from("<II", b, 4)
        o, feed = 12, {}
        for _ in range(n):
            (ln,) = struct.unpack_from("<I", b, o); o += 4
            name = b[o:o + ln].decode(); o += ln
            (nd,) = struct.unpack_from("<I", b, o); o += 4
            dims = struct.unpack_from(f"<{nd}q", b, o); o += 8 * nd
            cnt = int(np.prod(dims))
            feed[name] = np.frombuffer(b, np.float32, cnt, o).reshape(dims).copy(); o += 4 * cnt
        out[V].append(feed)
    return out


if FROM:
    data = load_frame_samples(FROM)
    print("calibration samples from the Frame:", {k: len(v) for k, v in data.items()})
    if not data[2] or not data[1]:
        sample = pickle.load(open(CALIB, "rb"))
        for V in (1, 2):
            if not data[V]:
                print(f"no {V}-view samples from the Frame; using the sample recordings for those")
                data[V] = sample[V]
else:
    data = pickle.load(open(CALIB, "rb"))


class Reader(CalibrationDataReader):
    def __init__(self, feeds):
        self.it = iter(feeds if FROM else feeds[::3])

    def get_next(self):
        return next(self.it, None)


class ScaleReader(Reader):
    def __init__(self, feeds):
        keep = ("images", "xf_view", "xf_canon", "mem_in", "xf_mem")
        super().__init__([{k: v for k, v in f.items() if k in keep} for f in feeds])


for V in (1, 2, "scale"):
    name = f"umetrack_{V}view" if V != "scale" else "umetrack_scale"
    pre = f"{D}/pre_{V}.onnx"
    quant_pre_process(f"{D}/{name}.onnx", pre)
    import onnx
    convs = [n.name for n in onnx.load(pre).graph.node if n.op_type == "Conv"]
    # Only the image backbone's middle (where nearly all the time goes); first conv, the 3D-feature projection,
    # camera fusion, memory and pose regression stay float.
    keep_float = [c for c in convs if "_image_backbone.0/" not in c or "_layers.0/_layers.0.0" in c]
    if MODE == "backbone_tail":
        keep_float += [c for c in convs if "_layers.4" in c]
    reader = ScaleReader(data[2]) if V == "scale" else Reader(data[V])
    quantize_static(pre, f"{D}/{name}_int8.onnx", reader, quant_format=QuantFormat.QDQ,
                    per_channel=True, weight_type=QuantType.QInt8, activation_type=QuantType.QUInt8,
                    op_types_to_quantize=["Conv"], nodes_to_exclude=keep_float,
                    calibrate_method=getattr(CalibrationMethod, os.environ.get("FHT_CALIB_METHOD", "MinMax")),
                    extra_options={"CalibPercentile": float(os.environ.get("FHT_CALIB_PERCENTILE", "99.99"))})
    print("wrote", f"{D}/{name}_int8.onnx")
