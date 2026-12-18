# Writes UmeTrack's hand skeleton (from a UmeTrack_data recording) as JSON in meters, for the C++ backend, plus
# reference answers (skinned landmarks for some poses) so the C++ port can be checked.
#   export_hand_model.py <recording.json> <hand_model.json> [check.json]
import json
import os
import sys

import numpy as np
import torch

UME = os.environ.get("FHT_UMETRACK", "/tmp/UmeTrack")  # UmeTrack's repo
sys.path.insert(0, os.environ.get("FHT_UMESHIM", "/tmp/umeshim"))  # the pytorch3d stand-in
sys.path.insert(0, UME)
from lib.common.hand_skinning import skin_landmarks  # noqa: E402
from lib.models.regressor import _gen_rigid_features  # noqa: E402
from lib.tracker.video_pose_data import load_hand_model_from_dict  # noqa: E402

rec = json.load(open(sys.argv[1]))
hm_mm = rec["hand_model"] if "hand_model" in rec else rec  # a recording, or dataset/generic_hand_model.json
hm = load_hand_model_from_dict(hm_mm)
mm = 0.001
out = {
    "source": "UmeTrack " + os.path.relpath(os.path.abspath(sys.argv[1]), UME).replace(os.sep, "/") + " (CC BY-NC 4.0)",
    "units": "metres; left hand; joint angles in radians",
    "joint_rotation_axes": hm_mm["joint_rotation_axes"],
    "joint_rest_positions": (np.array(hm_mm["joint_rest_positions"]) * mm).tolist(),
    "landmark_rest_positions": (np.array(hm_mm["landmark_rest_positions"]) * mm).tolist(),
    "landmark_rest_bone_indices": hm_mm["landmark_rest_bone_indices"],
    "landmark_rest_bone_weights": hm_mm["landmark_rest_bone_weights"],
    "joint_limits": hm_mm["joint_limits"],
    "wrist_rigid_points": _gen_rigid_features().numpy().tolist(),
}
json.dump(out, open(sys.argv[2], "w"))
print("wrote", sys.argv[2])

if len(sys.argv) > 3 and "hand_model" in rec:
    rng = np.random.default_rng(3)
    cases = []
    ja_all = np.array(rec["joint_angles"])
    wx_all = np.array(rec["wrist_transforms"])
    for k in range(6):
        f = int(rng.integers(0, len(ja_all)))
        ja = ja_all[f, 0] if ja_all.ndim == 3 else ja_all[f]
        wx = (wx_all[f, 0] if wx_all.ndim == 4 else wx_all[f]).copy()
        lm = skin_landmarks(hm, torch.tensor(ja).float(), torch.tensor(wx).float()).numpy() * mm
        wx[:3, 3] *= mm
        cases.append({"joint_angles": ja.tolist(), "wrist": wx.tolist(), "landmarks": lm.tolist()})
    json.dump({"cases": cases}, open(sys.argv[3], "w"))
    print("wrote", sys.argv[3], len(cases), "cases")

if len(sys.argv) > 3 and "hand_model" in rec:
    # Crop cameras for real frames (head-up roll rule from lib_patch), to check make_crop().
    import lib_patch  # noqa: E402
    from lib.common.hand import scaled_hand_model  # noqa: E402
    from lib.tracker.perspective_crop import _get_crop_points_from_hand_pose  # noqa: E402
    from lib.tracker.tracking_result import SingleHandPose  # noqa: E402

    X = np.array(rec["camera_to_world_transforms"])
    crops = []
    for f in (0, 100, 300):
        for h in (0, 1):
            ja = np.array(rec["joint_angles"])[f, h]
            wx = np.array(rec["wrist_transforms"])[f, h]
            pts = _get_crop_points_from_hand_pose(hm, SingleHandPose(joint_angles=ja, wrist_xform=wx), h, 63)
            for k in range(4):
                cam = type("C", (), {})()
                cam.camera_to_world_xf = X[f, k]
                try:
                    cc = lib_patch.crop_head_up(cam, pts, (96, 96), h == 1)
                except ValueError:
                    continue
                c2w = X[f, k].copy()
                c2w[:3, 3] *= mm
                w2e = np.linalg.inv(cc.camera_to_world_xf)
                w2e[:3, 3] *= mm
                crops.append({"head_from_camera": c2w.tolist(), "points": (pts * mm).tolist(), "mirror": h == 1,
                              "world_to_eye": w2e.tolist(), "f": float(cc.f[0])})
    chk = json.load(open(sys.argv[3]))
    chk["crops"] = crops
    json.dump(chk, open(sys.argv[3], "w"))
    print("crop cases", len(crops))
