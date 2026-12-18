# Exports UmeTrack's network (known-skeleton path) to two ONNX files: one for hands seen by 1 camera, one for 2.
# Everything the exporter can't handle (matrix inverses, the SVD wrist fit, the memory bookkeeping) moves out of the
# graph; the caller computes those transforms and keeps the memory. Inputs per hand (batch = number of hands):
#   images      [B, V, 96, 96]  crops, 0-1
#   xf_view     [B, V, 4, 4]    V=1: scaled->cam (z scale f/200); V=2: each view's scaled->canonical
#   xf_canon    [B, 4, 4]       V=2 only: canonical->cam0
#   mem_in      [B, 18, H, W]   memory from last frame (zeros if none)
#   xf_mem      [B, 4, 4]       last frame's cam0 -> this frame's cam0 (identity if no memory)
#   skel_axes, skel_rest [B, 22, 3]  hand skeleton (meters)
# Outputs: joint_angles [B, 20], wrist_pts [B, 7, 3] (wrist rigid points in cam0 of a left hand), sigmas [B, 21],
#          mem_out [B, 18, H, W].
import os
import sys

import torch
import torch.nn as nn

UME = os.environ.get("FHT_UMETRACK", "/tmp/UmeTrack")  # UmeTrack's repo
sys.path.insert(0, os.environ.get("FHT_UMESHIM", "/tmp/umeshim"))  # the pytorch3d stand-in
sys.path.insert(0, UME)
from lib.models import model_utils  # noqa: E402
from lib.models.model_loader import load_pretrained_model  # noqa: E402


class UmeNet(nn.Module):
    def __init__(self, m, views):
        super().__init__()
        self.m = m
        self.views = views

    def forward(self, images, xf_view, xf_canon, mem_in, xf_mem, skel_axes, skel_rest):
        fe = self.m._feature_extractor
        B = images.shape[0]
        V = self.views
        feats = fe._image_backbone(images.reshape(B * V, 1, 96, 96))
        if V == 1:
            img = model_utils.apply_ftl_to_feature_maps(xf_view.reshape(B, 4, 4), feats, fe._ftl_ratio)
        else:
            f = model_utils.apply_ftl_to_feature_maps(xf_view.reshape(B * V, 4, 4), feats, fe._ftl_ratio)
            f = f.reshape(B, V * f.shape[1], f.shape[2], f.shape[3])
            img = model_utils.apply_ftl_to_feature_maps(xf_canon, fe._multi_view_fusion(f), fe._ftl_ratio)
        tm = self.m._temporal
        mem = model_utils.apply_ftl_to_feature_maps(xf_mem, mem_in, tm._temporal_ftl_ratio)
        mem_out, fused = tm.forward_one_step(mem, img)
        # (their encoder computes the batch size with torch.tensor(), which the exporter would freeze)
        skel = self.m._skeleton_enc._layers(torch.cat((skel_axes, skel_rest), dim=-1).reshape(B, -1))
        reg = self.m._regressor_k
        out = torch.flatten(reg._pose_regression_layers(torch.cat([fused, skel], dim=1)), 1)
        r = reg._output_index_ranges
        ja = out[:, r["joint_angles"][0]:r["joint_angles"][1]]
        wp = out[:, r["wrist_xfs"][0]:r["wrist_xfs"][1]].reshape(B, -1, 3)
        sg = torch.clamp(nn.functional.softplus(out[:, r["landmark_uncertainty_sigmas"][0]:r["landmark_uncertainty_sigmas"][1]]), min=1e-5)
        return ja, wp, sg, mem_out


class UmeNetScale(nn.Module):
    """Two views, no skeleton input: UmeTrack's "unknown skeleton" head, which also predicts the hand's size
    (scale relative to the generic hand). Used for a few seconds to size the user's hand."""

    def __init__(self, m):
        super().__init__()
        self.base = UmeNet(m, 2)

    def forward(self, images, xf_view, xf_canon, mem_in, xf_mem):
        m = self.base.m
        fe = m._feature_extractor
        B = images.shape[0]
        feats = fe._image_backbone(images.reshape(B * 2, 1, 96, 96))
        f = model_utils.apply_ftl_to_feature_maps(xf_view.reshape(B * 2, 4, 4), feats, fe._ftl_ratio)
        f = f.reshape(B, 2 * f.shape[1], f.shape[2], f.shape[3])
        img = model_utils.apply_ftl_to_feature_maps(xf_canon, fe._multi_view_fusion(f), fe._ftl_ratio)
        tm = m._temporal
        mem = model_utils.apply_ftl_to_feature_maps(xf_mem, mem_in, tm._temporal_ftl_ratio)
        _, fused = tm.forward_one_step(mem, img)
        reg = m._regressor_u
        out = torch.flatten(reg._pose_regression_layers(fused), 1)
        r = reg._output_index_ranges
        return torch.exp(out[:, r["skel_scales"][0]:r["skel_scales"][1]].reshape(-1))


def fold_batchnorm(model):
    """Merges each BatchNorm2d into the convolution before it, in float64 numpy, and replaces it with Identity.
    The exporter would do the same merge in float32 torch, which rounds differently on Windows and Linux; numpy's
    float64 steps round the same everywhere, so every PC writes the same bytes."""
    import numpy as np
    folded = 0
    for parent in model.modules():
        kids = list(parent.named_children())
        for i, (name, bn) in enumerate(kids):
            if not isinstance(bn, nn.BatchNorm2d):
                continue
            conv = None
            if name.startswith("bn") and isinstance(getattr(parent, "conv" + name[2:], None), nn.Conv2d):
                conv = getattr(parent, "conv" + name[2:])  # a residual block's convN -> bnN
            elif isinstance(parent, nn.Sequential) and i > 0 and isinstance(kids[i - 1][1], nn.Conv2d):
                conv = kids[i - 1][1]  # Sequential(conv, bn, ...)
            if conv is None:
                continue  # e.g. the skeleton encoder's (after a Linear): the exporter keeps those as they are too
            f8 = lambda t: t.detach().double().numpy()
            s = f8(bn.weight) / np.sqrt(f8(bn.running_var) + bn.eps)
            w = f8(conv.weight) * s.reshape(-1, 1, 1, 1)
            b = f8(bn.bias) + ((f8(conv.bias) if conv.bias is not None else 0.0) - f8(bn.running_mean)) * s
            conv.weight = nn.Parameter(torch.from_numpy(w.astype(np.float32)), requires_grad=False)
            conv.bias = nn.Parameter(torch.from_numpy(b.astype(np.float32)), requires_grad=False)
            setattr(parent, name, nn.Identity())
            folded += 1
    return folded


def main(out_dir):
    m = load_pretrained_model(f"{UME}/pretrained_models/pretrained_weights.torch").eval()
    print("batch norms folded into their convolutions:", fold_batchnorm(m))
    H, W = m._feature_extractor.output_feature_sizes
    os.makedirs(out_dir, exist_ok=True)
    for V in (1, 2):
        net = UmeNet(m, V).eval()
        B = 2
        args = (torch.rand(B, V, 96, 96), torch.eye(4).repeat(B, V, 1, 1), torch.eye(4).repeat(B, 1, 1),
                torch.zeros(B, 18, H, W), torch.eye(4).repeat(B, 1, 1), torch.rand(B, 22, 3), torch.rand(B, 22, 3))
        names = ["images", "xf_view", "xf_canon", "mem_in", "xf_mem", "skel_axes", "skel_rest"]
        path = f"{out_dir}/umetrack_{V}view.onnx"
        torch.onnx.export(net, args, path, input_names=names,
                          output_names=["joint_angles", "wrist_pts", "sigmas", "mem_out"],
                          dynamic_axes={n: {0: "hands"} for n in names + ["joint_angles", "wrist_pts", "sigmas", "mem_out"]},
                          opset_version=17, dynamo=False)
        print("wrote", path, f"feature map {H}x{W}")
    net = UmeNetScale(m).eval()
    B = 2
    args = (torch.rand(B, 2, 96, 96), torch.eye(4).repeat(B, 2, 1, 1), torch.eye(4).repeat(B, 1, 1),
            torch.zeros(B, 18, H, W), torch.eye(4).repeat(B, 1, 1))
    names = ["images", "xf_view", "xf_canon", "mem_in", "xf_mem"]
    path = f"{out_dir}/umetrack_scale.onnx"
    torch.onnx.export(net, args, path, input_names=names, output_names=["scale"],
                      dynamic_axes={n: {0: "hands"} for n in names + ["scale"]}, opset_version=17, dynamo=False)
    print("wrote", path)


if __name__ == "__main__":
    with torch.no_grad():
        main(sys.argv[1] if len(sys.argv) > 1 else "/tmp/ume_onnx")
