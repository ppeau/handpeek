// Replays a frame recording (record_det_dir, any record_det_scale) through the tracking backend, as
// fht-trackerd would run it, and writes where each hand was tracked in each camera in the recorder's hands.txt format.
// Used to tune the hand search on recordings instead of live sessions in the headset.
//   ume_replay --rec DIR --out FILE --config handtracking.conf --calib xrservice.json [--device-config F]
//                       [--fps 15] [--first N] [--count N] [--set key=value]...
// Frames are scaled back to the cameras' full size (bilinear) and fed at --fps in real time: the backends pace their
// searches with the wall clock and search in background threads, so faster than real time would change the result.
// No head poses were recorded: the backend runs head-relative (head_valid = false).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "backends/backend.h"
#include "common/config.h"
#include "common/frame_calibration.h"

using namespace fht;

namespace {

bool read_pgm(const std::string& path, int& w, int& h, std::vector<uint8_t>& px) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string magic;
    int maxv = 0;
    f >> magic >> w >> h >> maxv;
    f.get();
    if (magic != "P5" || w <= 0 || h <= 0) return false;
    px.resize(static_cast<size_t>(w) * h);
    f.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()));
    return static_cast<bool>(f);
}

void upscale(const std::vector<uint8_t>& src, int sw, int sh, std::vector<uint8_t>& dst, int dw, int dh) {
    dst.resize(static_cast<size_t>(dw) * dh);
    const float kx = static_cast<float>(sw) / dw, ky = static_cast<float>(sh) / dh;
    for (int y = 0; y < dh; ++y) {
        float fy = (y + 0.5f) * ky - 0.5f;
        int y0 = std::max(0, std::min(sh - 1, static_cast<int>(std::floor(fy))));
        int y1 = std::min(sh - 1, y0 + 1);
        float wy = std::max(0.f, std::min(1.f, fy - y0));
        for (int x = 0; x < dw; ++x) {
            float fx = (x + 0.5f) * kx - 0.5f;
            int x0 = std::max(0, std::min(sw - 1, static_cast<int>(std::floor(fx))));
            int x1 = std::min(sw - 1, x0 + 1);
            float wx = std::max(0.f, std::min(1.f, fx - x0));
            float a = src[y0 * sw + x0] * (1 - wx) + src[y0 * sw + x1] * wx;
            float b = src[y1 * sw + x0] * (1 - wx) + src[y1 * sw + x1] * wx;
            dst[static_cast<size_t>(y) * dw + x] = static_cast<uint8_t>(a * (1 - wy) + b * wy + 0.5f);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string rec, out, conf, calib_path = "/persist/xrservice.json", dev_cfg;
    double fps = 15;
    int first = 0, count = 1 << 30;
    std::vector<std::pair<std::string, std::string>> sets;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string a = argv[i], v = argv[i + 1];
        if (a == "--rec") rec = v;
        else if (a == "--out") out = v;
        else if (a == "--config") conf = v;
        else if (a == "--calib") calib_path = v;
        else if (a == "--device-config") dev_cfg = v;
        else if (a == "--fps") fps = std::stod(v);
        else if (a == "--first") first = std::stoi(v);
        else if (a == "--count") count = std::stoi(v);
        else if (a == "--set") {
            auto eq = v.find('=');
            if (eq != std::string::npos) sets.push_back({v.substr(0, eq), v.substr(eq + 1)});
        } else {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    if (rec.empty() || out.empty()) {
        std::fprintf(stderr, "usage: %s --rec DIR --out FILE [--config F] [--calib F] [--device-config F] [--fps N] "
                             "[--first N] [--count N] [--set key=value]...\n", argv[0]);
        return 2;
    }
    Config cfg;
    if (!conf.empty() && !cfg.load(conf)) std::fprintf(stderr, "no config at %s, using defaults\n", conf.c_str());
    for (auto& kv : sets) cfg.set(kv.first, kv.second);
    cfg.set("record_det_dir", "");

    FrameCalibration calib;
    std::string e;
    if (!load_frame_calibration(calib_path, dev_cfg, calib, e)) {
        std::fprintf(stderr, "calibration: %s\n", e.c_str());
        return 1;
    }
    const std::vector<std::string> roles = {"slam_right", "slam_left", "upper_left"};
    CameraRig rig;
    for (auto& name : roles) {
        CameraCalibration c;
        c.name = name;
        const FrameCamera* fc = calib.find(name);
        if (!fc) {
            std::fprintf(stderr, "no calibration for %s\n", name.c_str());
            return 1;
        }
        c.calibrated = true;
        c.kb4 = fc->kb4;
        c.head_from_camera = fc->head_from_camera;
        c.width = fc->width;
        c.height = fc->height;
        rig.cameras.push_back(c);
    }

    std::string note;
    std::string backend_name = resolve_backend(cfg.get_string("backend", "auto"), cfg, note);
    std::unique_ptr<Backend> backend = make_backend(backend_name);
    if (!backend || !backend->init(rig, cfg, e)) {
        std::fprintf(stderr, "backend %s didn't start: %s\n", backend_name.c_str(), e.c_str());
        return 1;
    }
    std::fprintf(stderr, "replay: backend %s (%s)\n", backend_name.c_str(), note.c_str());

    FILE* o = std::fopen(out.c_str(), "w");
    if (!o) return 1;
    std::fprintf(o, "# set camera side tracked u v visible\n");
    using Clock = std::chrono::steady_clock;
    const auto period = std::chrono::nanoseconds(static_cast<int64_t>(1e9 / fps));
    auto next = Clock::now();
    std::vector<std::vector<uint8_t>> full(roles.size());
    std::vector<uint8_t> small;
    int done = 0;
    for (int s = first; done < count; ++s) {
        BackendInput in;
        bool any = false;
        for (size_t k = 0; k < roles.size(); ++k) {
            char name[96];
            std::snprintf(name, sizeof(name), "/set_%04d_%s.pgm", s, roles[k].c_str());
            int w = 0, h = 0;
            if (!read_pgm(rec + name, w, h, small)) continue;
            const CameraCalibration& c = rig.cameras[k];
            if (w == c.width && h == c.height) full[k] = small;
            else upscale(small, w, h, full[k], c.width, c.height);
            CameraFrame f;
            f.camera_index = static_cast<int>(k);
            f.timestamp_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(next.time_since_epoch()).count();
            f.width = c.width;
            f.height = c.height;
            f.stride = c.width;
            f.data = full[k].data();
            in.frames.push_back(f);
            any = true;
        }
        if (!any) break;
        std::this_thread::sleep_until(next);
        next += period;
        BackendOutput res = backend->process(in);
        for (const auto& f : in.frames) {
            const CameraCalibration& c = rig.cameras[f.camera_index];
            for (int side = 0; side < 2; ++side) {
                const HandState& h = res.hands[side];
                double u = 0, v = 0;
                bool vis = false;
                if (h.tracked) {
                    Vec3 mid = lerp(h.pos(Joint::Wrist), h.pos(Joint::MiddleProximal), 0.5f);
                    Vec3 pc = transform(inverse(c.head_from_camera), mid);
                    if (pc.z > 0.05f && c.kb4.project(pc, u, v)) {
                        u /= c.width;
                        v /= c.height;
                        vis = u > 0 && u < 1 && v > 0 && v < 1;
                    }
                }
                std::fprintf(o, "%d %s %d %d %.4f %.4f %d\n", s, c.name.c_str(), side, h.tracked ? 1 : 0, u, v,
                             vis ? 1 : 0);
            }
        }
        ++done;
        if (Clock::now() > next + period) next = Clock::now();  // fell behind: don't burst to catch up
    }
    std::fclose(o);
    std::fprintf(stderr, "replay: %d sets\n", done);
    return 0;
}
