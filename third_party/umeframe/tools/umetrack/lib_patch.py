import os
import sys
import numpy as np
UME = os.environ.get("FHT_UMETRACK", "/tmp/UmeTrack")  # UmeTrack's repo
sys.path.insert(0, os.environ.get("FHT_UMESHIM", "/tmp/umeshim"))  # the pytorch3d stand-in
sys.path.insert(0, UME)
import lib.common.crop as crop
import lib.tracker.perspective_crop as pc
from lib.common import affine, camera

UP = np.array([0.0, 1.0, 0.0])


def crop_head_up(camera_orig, pts_world, new_image_size, mirror_img_x, camera_angle=0, focal_multiplier=0.95):
    w2e = np.linalg.inv(camera_orig.camera_to_world_xf)
    center = (pts_world.min(axis=0) + pts_world.max(axis=0)) / 2.0
    look = affine.make_look_at_matrix(w2e, center, 0.0)
    e2w = np.linalg.inv(look)
    R = e2w[:3, :3]
    u = R.T @ UP
    th = np.arctan2(u[0], -u[1])
    c, s = np.cos(th), np.sin(th)
    Rz = np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])
    e2w[:3, :3] = R @ Rz
    nw = np.linalg.inv(e2w)
    if mirror_img_x:
        m = np.eye(4)
        m[0, 0] = -1
        nw = m @ nw
    f, cc = crop.gen_intrinsics_from_bounding_pts(affine.transform3(nw, pts_world), new_image_size[0], new_image_size[1])
    return camera.PinholePlaneCameraModel(width=new_image_size[0], height=new_image_size[1], f=focal_multiplier * f, c=cc,
                                          distort_coeffs=[], camera_to_world_xf=np.linalg.inv(nw))


if "--theirs" not in sys.argv:
    pc.gen_crop_parameters_from_points = crop_head_up
