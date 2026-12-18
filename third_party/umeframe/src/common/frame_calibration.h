// Loads the Frame's factory camera calibration (/persist/xrservice.json, written by Valve's "vicalib") and puts every
// tracking camera in the head frame. See docs/FRAME_HARDWARE.md, "Camera calibration".
//
// File layout (rig_json_version 3), what we use:
//   cameras[i].sourceCamera            "slam_right" | "slam_left" | "upper_left" | "upper_right"
//   cameras[i].width / height
//   cameras[i].intrinsics[]            {"cameraModel": "kb", fx fy cx cy k1..k4} (also "kb_spline", unused for now)
//   cameras[i].extrinsics              plus_x / plus_z / position (mm): camera i in the frame of cameras[0]
//   cad.cameras[i]                     nominal CAD pose of camera i (mm); cad.cameras[0] = where cameras[0] sits
//   cad.__head                         head axes in the CAD frame
// Head placement: head_from_cam = head_from_cad * cad_from_cal * cal_from_cam. cad_from_cal and the head axes come
// from the headset's device config (~/.config/openvr/config/cv/<serial>/config.json, "cv.cad_from_cal" and "head",
// meters) when available, else from the CAD block of the same file.
#pragma once
#include <string>
#include <vector>

#include "common/camera_model.h"
#include "fht/math.h"

namespace fht {

struct FrameCamera {
    std::string name;     // sourceCamera
    std::string serial;
    int width = 0, height = 0;
    KB4 kb4;
    Pose head_from_camera;  // camera frame (x right, y down, z forward) -> head frame (OpenXR: x right, y up, -z fwd)
    Pose cal_from_camera;   // camera -> calibration reference (cameras[0])
};

struct FrameCalibration {
    std::string device_serial;
    std::string head_source;  // "device config <path>" or "CAD block"
    std::vector<FrameCamera> cameras;
    const FrameCamera* find(const std::string& name) const {
        for (auto& c : cameras)
            if (c.name == name) return &c;
        return nullptr;
    }
};

// `device_config`: path of the headset's cv config.json, or "" to look it up from the serial in the calibration.
bool load_frame_calibration(const std::string& xrservice_json, const std::string& device_config, FrameCalibration& out,
                            std::string& error);

// Builds a pose from Valve's axis description: plus_x and plus_z of the child frame in the parent frame, position.
Pose pose_from_axes(Vec3 plus_x, Vec3 plus_z, Vec3 position);

}  // namespace fht
