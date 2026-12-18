# Minimal stand-in for pytorch3d.transforms.so3_exp_map (Rodrigues), so UmeTrack's reference code runs without pytorch3d.
import torch
def so3_exp_map(log_rot, eps=1e-4):
    theta2 = (log_rot * log_rot).sum(-1).clamp(min=eps)
    theta = theta2.sqrt()
    k = log_rot / theta[..., None]
    K = torch.zeros(log_rot.shape[:-1] + (3, 3), dtype=log_rot.dtype)
    K[..., 0, 1] = -k[..., 2]; K[..., 0, 2] = k[..., 1]
    K[..., 1, 0] = k[..., 2];  K[..., 1, 2] = -k[..., 0]
    K[..., 2, 0] = -k[..., 1]; K[..., 2, 1] = k[..., 0]
    I = torch.eye(3, dtype=log_rot.dtype).expand_as(K)
    s = theta.sin()[..., None, None]; c = theta.cos()[..., None, None]
    return I + s * K + (1 - c) * (K @ K)
