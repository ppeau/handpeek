# Same as ref_run.py, but the network runs from the ONNX files and everything outside it (crop transforms, memory,
# wrist fit) is done here in numpy, the way the C++ backend will do it. Compares with PyTorch frame by frame.
import os
import sys
import time

import numpy as np
import onnxruntime as ort
import torch

UME = os.environ.get("FHT_UMETRACK", "/tmp/UmeTrack")  # UmeTrack's repo
sys.path.insert(0, os.environ.get("FHT_UMESHIM", "/tmp/umeshim"))  # the pytorch3d stand-in
sys.path.insert(0, UME)
os.chdir(UME)
from lib.common.hand import scaled_hand_model  # noqa: E402
from lib.models.model_loader import load_pretrained_model  # noqa: E402
from lib.models.regressor import _gen_rigid_features  # noqa: E402
from lib.tracker.perspective_crop import landmarks_from_hand_pose  # noqa: E402
from lib.tracker.tracker import HandTracker, HandTrackerOpts, _warp_image  # noqa: E402
from lib.tracker.tracking_result import SingleHandPose  # noqa: E402
from lib.tracker.video_pose_data import SyncedImagePoseStream  # noqa: E402

N = int(sys.argv[1]) if len(sys.argv) > 1 else 150
D = sys.argv[2] if len(sys.argv) > 2 else "/tmp/ume_onnx"
so = ort.SessionOptions()
so.intra_op_num_threads = 1
sess = {v: ort.InferenceSession(f"{D}/umetrack_{v}view.onnx", so) for v in (1, 2)}
RIGID = _gen_rigid_features().numpy()  # [7,3] wrist points of a left hand, in the wrist frame


def procrustes(src, dst):
    a, b = src.mean(0), dst.mean(0)
    u, _, vt = np.linalg.svd((src - a).T @ (dst - b))
    v = vt.T
    d = np.sign(np.linalg.det(v @ u.T))
    R = v @ np.diag([1, 1, d]) @ u.T
    xf = np.eye(4)
    xf[:3, :3] = R
    xf[:3, 3] = b - R @ a
    return xf


def zscale(f):
    s = np.eye(4)
    s[2, 2] = f / 200.0
    return s


DUMPED = {}


class Mem:
    def __init__(self):
        self.feat = {0: None, 1: None}
        self.ext = {0: None, 1: None}


def run_hand(frame, crops, hm_m, hand, mem):
    imgs, Ks, Es = [], [], []
    for cam_idx, cc in crops.items():
        imgs.append(_warp_image(frame.views[cam_idx].camera, cc, frame.views[cam_idx].image).astype(np.float32) / 255)
        Ks.append(cc.uv_to_window_matrix())
        E = np.linalg.inv(cc.camera_to_world_xf)
        E[:3, 3] *= 0.001  # world mm -> m
        Es.append(E)
    V = len(imgs)
    S = [zscale(K[0, 0]) for K in Ks]
    if V == 1:
        xf_view = S[0][None]
        xf_canon = np.eye(4)
    else:
        to_world = [np.linalg.inv(Es[k]) @ S[k] for k in range(2)]
        xf_view = np.stack([np.linalg.inv(S[0]) @ Es[0] @ to_world[k] for k in range(2)])
        xf_canon = S[0]
    cam0 = Es[0]
    if mem.feat[hand] is not None:
        mem_in, xf_mem = mem.feat[hand], cam0 @ np.linalg.inv(mem.ext[hand])
    else:
        mem_in, xf_mem = np.zeros((1, 18, 6, 6), np.float32), np.eye(4)
    feeds = {
        "images": np.stack(imgs)[None].astype(np.float32),
        "xf_view": xf_view[None].astype(np.float32),
        "mem_in": mem_in.astype(np.float32),
        "xf_mem": xf_mem[None].astype(np.float32),
        "skel_axes": hm_m.joint_rotation_axes.numpy()[None].astype(np.float32),
        "skel_rest": hm_m.joint_rest_positions.numpy()[None].astype(np.float32),
    }
    if V == 2:
        feeds["xf_canon"] = xf_canon[None].astype(np.float32)
    names = [i.name for i in sess[V].get_inputs()]
    if os.environ.get("DUMP"):
        DUMPED.setdefault(V, []).append({k: v for k, v in feeds.items() if k in names})
    ja, wp, _, mem_out = sess[V].run(None, {k: v for k, v in feeds.items() if k in names})
    mem.feat[hand], mem.ext[hand] = mem_out, cam0
    wrist_cam0 = procrustes(RIGID, wp[0])
    wrist = np.linalg.inv(cam0) @ wrist_cam0
    if hand == 1:
        wrist[:, 0] *= -1
    wrist[:3, 3] *= 1000  # m -> mm
    return SingleHandPose(joint_angles=np.concatenate([ja[0], [0, 0]]).astype(np.float32), wrist_xform=wrist, hand_confidence=1.0)


model = load_pretrained_model(f"{UME}/pretrained_models/pretrained_weights.torch").eval()
torch.set_num_threads(1)
stream = SyncedImagePoseStream(f"{UME}/UmeTrack_data/raw_data/real/separate_hand/testing/user_19/recording_00.mp4")
ref = HandTracker(model, HandTrackerOpts())
hm = stream._hand_pose_labels.hand_model
hm_m = scaled_hand_model(hm, 0.001)
mem = Mem()
err_gt, err_ref, ms = [], [], []
for i, (frame, gt) in enumerate(stream):
    if i >= N:
        break
    crops = ref.gen_crop_cameras([v.camera for v in frame.views], stream._hand_pose_labels.camera_angles, hm, gt, 1)
    r = ref.track_frame(frame, hm, crops)
    for h in (0, 1):
        if h not in crops:
            mem.feat[h] = None
            continue
        t0 = time.time()
        p = run_hand(frame, crops[h], hm_m, h, mem)
        ms.append((time.time() - t0) * 1000)
        a = landmarks_from_hand_pose(hm, p, h)
        err_gt.append(np.linalg.norm(a - landmarks_from_hand_pose(hm, gt[h], h), axis=-1).mean())
        err_ref.append(np.linalg.norm(a - landmarks_from_hand_pose(hm, r.hand_poses[h], h), axis=-1).mean())
print(f"ONNX vs ground truth: {np.mean(err_gt):.1f} mm   ONNX vs PyTorch: {np.mean(err_ref):.4f} mm (max {np.max(err_ref):.4f})")
print(f"per hand incl. crop warp: {np.mean(ms):.1f} ms")
if os.environ.get("DUMP"):
    import pickle
    pickle.dump(DUMPED, open(os.environ["DUMP"], "wb"))
    print("calibration samples:", {k: len(v) for k, v in DUMPED.items()})
for V in (1, 2):
    f = {i.name: np.random.rand(*[1 if isinstance(d, str) else d for d in i.shape]).astype(np.float32) for i in sess[V].get_inputs()}
    for _ in range(3):
        sess[V].run(None, f)
    t0 = time.time()
    for _ in range(20):
        sess[V].run(None, f)
    print(f"network only, {V} view(s), 1 hand, 1 thread: {(time.time() - t0) / 20 * 1000:.1f} ms")
