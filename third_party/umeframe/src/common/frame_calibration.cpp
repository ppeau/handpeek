#include "common/frame_calibration.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

#include "common/json.h"

namespace fht {

Pose pose_from_axes(Vec3 plus_x, Vec3 plus_z, Vec3 position) {
    Vec3 x = normalize(plus_x, {1, 0, 0});
    Vec3 z = plus_z - x * dot(x, plus_z);  // re-orthogonalize (stored with ~1e-7 error)
    z = normalize(z, {0, 0, 1});
    Vec3 y = cross(z, x);
    return {position, quat_from_basis(x, y, z)};
}

namespace {

Vec3 vec(const json::Value& v, double scale = 1.0) {
    return {static_cast<float>(v[0].number() * scale), static_cast<float>(v[1].number() * scale),
            static_cast<float>(v[2].number() * scale)};
}

bool axes_pose(const json::Value& e, double scale, Pose& out) {
    if (!e["plus_x"].is_array() || !e["plus_z"].is_array() || !e["position"].is_array()) return false;
    out = pose_from_axes(vec(e["plus_x"]), vec(e["plus_z"]), vec(e["position"], scale));
    return true;
}

}  // namespace

bool load_frame_calibration(const std::string& path, const std::string& device_config, FrameCalibration& out,
                            std::string& error) {
    out = FrameCalibration{};
    json::Value root;
    if (!json::parse_file(path, root, error)) return false;
    const json::Value& cams = root["cameras"];
    if (!cams.is_array() || cams.size() == 0) {
        error = path + ": no \"cameras\" array";
        return false;
    }
    out.device_serial = root["metadata"]["device_serial"].string();

    // Where the calibration reference frame (cameras[0]) and the head sit in the CAD frame.
    Pose cad_from_cal, cad_from_head;
    bool have_cfg = false;
    std::string cfg_path = device_config;
    if (cfg_path.empty() && !out.device_serial.empty()) {
        std::string lower = out.device_serial;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
        const char* home = std::getenv("HOME");
        cfg_path = std::string(home ? home : "") + "/.config/openvr/config/cv/" + lower + "/config.json";
    }
    if (!cfg_path.empty()) {
        json::Value cfg;
        std::string e;
        if (json::parse_file(cfg_path, cfg, e) && axes_pose(cfg["cv"]["cad_from_cal"], 1.0, cad_from_cal) &&
            axes_pose(cfg["head"], 1.0, cad_from_head)) {
            have_cfg = true;
            out.head_source = "device config " + cfg_path;
        }
    }
    if (!have_cfg) {
        const json::Value& cad = root["cad"];
        if (!axes_pose(cad["cameras"][0], 0.001, cad_from_cal) || !axes_pose(cad["__head"], 0.001, cad_from_head)) {
            error = path + ": no device config and no CAD block, can't place the cameras on the head";
            return false;
        }
        out.head_source = "CAD block";
    }
    Pose head_from_cal = inverse(cad_from_head) * cad_from_cal;

    for (size_t i = 0; i < cams.size(); ++i) {
        const json::Value& c = cams[i];
        FrameCamera fc;
        fc.name = c["sourceCamera"].string("cam" + std::to_string(i));
        fc.serial = c["serial"].string();
        fc.width = static_cast<int>(c["width"].number());
        fc.height = static_cast<int>(c["height"].number());
        for (size_t k = 0; k < c["intrinsics"].size(); ++k) {
            const json::Value& in = c["intrinsics"][k];
            if (in["cameraModel"].string() != "kb") continue;
            fc.kb4.fx = in["fx"].number();
            fc.kb4.fy = in["fy"].number();
            fc.kb4.cx = in["cx"].number();
            fc.kb4.cy = in["cy"].number();
            fc.kb4.k[0] = in["k1"].number();
            fc.kb4.k[1] = in["k2"].number();
            fc.kb4.k[2] = in["k3"].number();
            fc.kb4.k[3] = in["k4"].number();
            break;
        }
        if (!fc.kb4.valid()) {
            error = path + ": camera " + fc.name + " has no \"kb\" intrinsics";
            return false;
        }
        if (!axes_pose(c["extrinsics"], 0.001, fc.cal_from_camera)) {
            error = path + ": camera " + fc.name + " has no extrinsics";
            return false;
        }
        fc.head_from_camera = head_from_cal * fc.cal_from_camera;
        out.cameras.push_back(fc);
    }
    return true;
}

}  // namespace fht
