#!/usr/bin/env python3
"""Reference implementation of nimble::apply_ftl_to_feature_maps.

Reconstructed from the aarch64 kernel in libtrackingengines.so
(function at 0x1765ad8, inner transform at 0x176f7ec, Quest 3 build q3_53145330022100520).

    apply_ftl_to_feature_maps(Tensor xfs, Tensor feature_maps, float ftl_ratio) -> Tensor

  xfs           [N, 4, 4] float32, row-major rigid transforms (one per batch item)
  feature_maps  [N, C, H, W] float32, contiguous
  ftl_ratio     float in [0, 1]

Behavior (verified from disassembly):
  * ratio == 0           -> returns feature_maps unchanged (aliased, no copy)
  * ftlC = round(C * ratio)  (fcvtas: round half away from zero); must be divisible by 3
  * out = copy of feature_maps
  * per batch item n, the first ftlC channels (ftlC*H*W floats) are viewed as a 3 x K matrix,
    K = (ftlC/3)*H*W, row i = the contiguous block of channels [i*ftlC/3, (i+1)*ftlC/3)
  * those points are mapped by the full 3x4 rigid part:  X' = R @ X + t   (translation included)
  * channels ftlC..C-1 are passed through; there is NO spatial resampling.
"""
import numpy as np

def _round_half_away(x: float) -> int:
    return int(np.sign(x) * np.floor(abs(x) + 0.5))

def apply_ftl_to_feature_maps(xfs: np.ndarray, feature_maps: np.ndarray, ftl_ratio: float) -> np.ndarray:
    assert 0.0 <= ftl_ratio <= 1.0, "ftlRatio >= 0.0f && ftlRatio <= 1.0f"
    if ftl_ratio == 0.0:
        return feature_maps
    N, C, H, W = feature_maps.shape
    ftlC = _round_half_away(C * ftl_ratio)
    assert ftlC % 3 == 0, "ftlC % 3 == 0"
    out = np.array(feature_maps, dtype=np.float32, copy=True)
    K = (ftlC // 3) * H * W
    for n in range(N):
        X = out[n, :ftlC].reshape(3, K)            # 3 contiguous blocks -> x, y, z
        R, t = xfs[n, :3, :3], xfs[n, :3, 3:4]
        out[n, :ftlC] = (R @ X + t).reshape(ftlC, H, W)
    return out

try:  # optional torch version for use inside a rebuilt DPE
    import torch
    def apply_ftl_torch(xfs: "torch.Tensor", fm: "torch.Tensor", ftl_ratio: float) -> "torch.Tensor":
        if ftl_ratio == 0.0:
            return fm
        N, C, H, W = fm.shape
        ftlC = int(np.sign(C * ftl_ratio) * np.floor(abs(C * ftl_ratio) + 0.5))
        assert ftlC % 3 == 0
        X = fm[:, :ftlC].reshape(N, 3, -1)
        Y = torch.bmm(xfs[:, :3, :3], X) + xfs[:, :3, 3:4]
        return torch.cat([Y.reshape(N, ftlC, H, W), fm[:, ftlC:]], 1)
except ImportError:
    pass

if __name__ == "__main__":
    # self-test: DPE shapes (60 ch, 4x4, ratio 0.5 -> 30 channels = 10 xyz triplets)
    rng = np.random.default_rng(0)
    fm = rng.standard_normal((4, 60, 4, 4)).astype(np.float32)
    a = np.deg2rad(30); R = np.array([[np.cos(a), -np.sin(a), 0], [np.sin(a), np.cos(a), 0], [0, 0, 1]], np.float32)
    xf = np.tile(np.eye(4, dtype=np.float32), (4, 1, 1)); xf[:, :3, :3] = R; xf[:, :3, 3] = [0.1, 0.2, 0.3]
    out = apply_ftl_to_feature_maps(xf, fm, 0.5)
    assert np.allclose(out[:, 30:], fm[:, 30:])                       # untouched channels
    p = fm[0, :30].reshape(3, -1)[:, 0]; q = out[0, :30].reshape(3, -1)[:, 0]
    assert np.allclose(q, R @ p + [0.1, 0.2, 0.3], atol=1e-5)         # rigid map of a triplet
    assert apply_ftl_to_feature_maps(xf, fm, 0.0) is fm
    print("ftl_reference self-test OK; ftlC =", 30, "K =", 10 * 16)
