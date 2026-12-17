// See mp_hands.h. Adapted from UmeFrame (MIT, see NOTICE).
#include "mp_hands.h"

#include <ncnn/net.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>

namespace handpeek::mp {

namespace {

constexpr int kDetSize = 192, kLmSize = 224, kAnchors = 2016;
constexpr float kPi = 3.14159265358979f;

float wrap_angle(float a) {
    a = std::fmod(a + kPi, 2 * kPi);
    if (a < 0) a += 2 * kPi;
    return a - kPi;
}

// Fills an RGB float image (HWC) by sampling the grey image through a 2x3 affine map (output pixel -> image
// pixel), bilinear, zero outside. When the map shrinks the image (a whole 2464 px camera frame into the detector's
// 192 px), each output pixel averages n x n taps over its footprint instead of one: one tap would alias the fine
// detail (fingers of a far hand) into noise.
void warp(const Image& img, const float M[6], int size, float* out, bool antialias) {
    const float scale = std::sqrt(std::fabs(M[0] * M[4] - M[1] * M[3]));
    const int n = antialias ? std::clamp((int)std::ceil(scale / 1.5f), 1, 4) : 1;
    const float inv = 1.0f / (255.0f * n * n);
    auto tap = [&](float x, float y) -> float {
        if (!(x >= 0 && y >= 0 && x <= img.width - 1 && y <= img.height - 1)) return 0;
        const int x0 = (int)x, y0 = (int)y;
        const int x1 = std::min(x0 + 1, img.width - 1), y1 = std::min(y0 + 1, img.height - 1);
        const float fx = x - x0, fy = y - y0;
        const uint8_t* r0 = img.data + (size_t)y0 * img.stride;
        const uint8_t* r1 = img.data + (size_t)y1 * img.stride;
        const float a = r0[x0] + (r0[x1] - r0[x0]) * fx, b = r1[x0] + (r1[x1] - r1[x0]) * fx;
        return a + (b - a) * fy;
    };
    for (int v = 0; v < size; ++v)
        for (int u = 0; u < size; ++u) {
            float sum = 0;
            for (int j = 0; j < n; ++j)
                for (int i = 0; i < n; ++i) {
                    const float su = u + (i + 0.5f) / n - 0.5f, sv = v + (j + 0.5f) / n - 0.5f;
                    sum += tap(M[0] * su + M[1] * sv + M[2], M[3] * su + M[4] * sv + M[5]);
                }
            float* p = out + ((size_t)v * size + u) * 3;
            p[0] = p[1] = p[2] = sum * inv;
        }
}

double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

float box_iou(const Palm& a, const Palm& b) {
    const float ix = std::max(0.f, std::min(a.cx + a.w / 2, b.cx + b.w / 2) - std::max(a.cx - a.w / 2, b.cx - b.w / 2));
    const float iy = std::max(0.f, std::min(a.cy + a.h / 2, b.cy + b.h / 2) - std::max(a.cy - a.h / 2, b.cy - b.h / 2));
    const float inter = ix * iy, uni = a.w * a.h + b.w * b.h - inter;
    return uni > 0 ? inter / uni : 0;
}

// One network: input "in0" (an NHWC float image, as ncnn's w = C, h = W, c = H: the converted network turns it into
// NCHW itself, as the ONNX one does), outputs "out0", "out1", ...
struct Net {
    ncnn::Net net;
    int in = -1;
    std::vector<int> outs;

    bool load(const std::string& files, int threads, std::string& error) {
        if (!std::ifstream(files + ".ncnn.param") || !std::ifstream(files + ".ncnn.bin")) {
            error = files + ".ncnn.param/.bin not found";
            return false;
        }
        ncnn::Option& o = net.opt;
        o.num_threads = std::max(1, threads);
        o.lightmode = true;
        o.use_vulkan_compute = false;
        o.use_fp16_packed = o.use_fp16_storage = o.use_fp16_arithmetic = true;  // ncnn's default on ARM
        o.use_bf16_storage = false;
        if (net.load_param((files + ".ncnn.param").c_str()) != 0 || net.load_model((files + ".ncnn.bin").c_str()) != 0) {
            error = files + ".ncnn.param/.bin didn't load";
            return false;
        }
        const auto& names = net.output_names();
        for (int k = 0;; ++k) {
            const std::string want = "out" + std::to_string(k);
            int found = -1;
            for (size_t i = 0; i < names.size(); ++i)
                if (want == names[i]) found = net.output_indexes()[i];
            if (found < 0) break;
            outs.push_back(found);
        }
        const auto& in_names = net.input_names();
        for (size_t i = 0; i < in_names.size(); ++i)
            if (!std::strcmp(in_names[i], "in0")) in = net.input_indexes()[i];
        if (in < 0 || outs.empty()) {
            error = files + ".ncnn.param: no in0 / out0";
            return false;
        }
        return true;
    }

    // `image`: size x size x 3 floats (rows of 3 x 192 or 3 x 224 floats are 16-byte multiples, so ncnn reads in
    // place). Fills `out` with the first n outputs, flattened.
    bool run(std::vector<float>& image, int size, std::vector<float>* out, size_t n) {
        ncnn::Mat in_mat(3, size, size, image.data());
        ncnn::Extractor ex = net.create_extractor();
        if (ex.input(in, in_mat) != 0) return false;
        for (size_t k = 0; k < n && k < outs.size(); ++k) {
            ncnn::Mat m;
            if (ex.extract(outs[k], m) != 0 || m.empty()) return false;
            if (m.elembits() != 32) {
                ncnn::Mat f;
                ncnn::cast_float16_to_float32(m, f);
                m = f;
            }
            const size_t per = (size_t)m.w * m.h * m.d;
            out[k].resize(per * m.c);
            for (int ch = 0; ch < m.c; ++ch) std::memcpy(out[k].data() + ch * per, m.channel(ch).data, per * sizeof(float));
        }
        return true;
    }
};

}  // namespace

struct HandModels::Impl {
    Net det, lm, lm_track;
    std::vector<float> det_in = std::vector<float>(kDetSize * kDetSize * 3);
    std::vector<float> lm_in = std::vector<float>(kLmSize * kLmSize * 3);
    std::vector<float> det_out[2], lm_out[4];
    std::vector<std::array<float, 2>> anchors;
};

HandModels::HandModels() : impl_(std::make_unique<Impl>()) {}
HandModels::~HandModels() = default;

bool HandModels::load(const std::string& dir, const std::string& detector, const std::string& landmarks,
                      const std::string& track_landmarks, int threads, std::string& error) {
    const std::string det = dir + (detector == "lite" ? "/palm_detection_lite" : "/hand_detector");
    const std::string lm = dir + (landmarks == "lite" ? "/hand_landmark_lite" : "/hand_landmarks_detector");
    if (!impl_->det.load(det, threads, error)) return false;
    if (!impl_->lm.load(lm, threads, error)) return false;
    if (!impl_->lm_track.load(dir + (track_landmarks == "full" ? "/hand_landmarks_detector" : "/hand_landmark_lite"),
                              threads, error))
        return false;
    // SSD anchors: strides 8, 16, 16, 16, 2 anchors per layer, layers of one stride grouped.
    for (auto [stride, per] : {std::pair{8, 2}, std::pair{16, 6}}) {
        const int fm = kDetSize / stride;
        for (int y = 0; y < fm; ++y)
            for (int x = 0; x < fm; ++x)
                for (int k = 0; k < per; ++k) impl_->anchors.push_back({(x + 0.5f) / fm, (y + 0.5f) / fm});
    }
    if ((int)impl_->anchors.size() != kAnchors) {
        error = "anchor count mismatch";
        return false;
    }
    return true;
}

std::vector<Palm> HandModels::detect_palms(const Image& img, float min_score, float rcx, float rcy, float side,
                                           int quarter_turns) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool whole = side <= 0;
    const float s = kDetSize / (whole ? (float)std::max(img.width, img.height) : side);
    const float a = quarter_turns * kPi / 2, c = std::cos(a), sn = std::sin(a);
    const float icx = whole ? img.width / 2.f : rcx, icy = whole ? img.height / 2.f : rcy, half = kDetSize / 2.f;
    // image = centre + R(a) * ((u - half) / s, (v - half) / s)
    const float M[6] = {c / s, -sn / s, icx - (c * half - sn * half) / s, sn / s, c / s, icy - (sn * half + c * half) / s};
    warp(img, M, kDetSize, impl_->det_in.data(), antialias);
    std::vector<Palm> found;
    if (!impl_->det.run(impl_->det_in, kDetSize, impl_->det_out, 2) || impl_->det_out[0].size() < (size_t)kAnchors * 18 ||
        impl_->det_out[1].size() < (size_t)kAnchors)
        return found;
    const float* raw = impl_->det_out[0].data();
    const float* sc = impl_->det_out[1].data();
    const float logit = std::log(min_score / (1 - min_score));
    auto map = [&](float nx, float ny, float& x, float& y) {
        const float u = nx * kDetSize, v = ny * kDetSize;
        x = M[0] * u + M[1] * v + M[2];
        y = M[3] * u + M[4] * v + M[5];
    };
    for (int i = 0; i < kAnchors; ++i) {
        if (sc[i] < logit) continue;
        const float* r = raw + (size_t)i * 18;
        Palm p;
        p.score = 1.f / (1.f + std::exp(-std::clamp(sc[i], -100.f, 100.f)));
        const float ax = impl_->anchors[i][0], ay = impl_->anchors[i][1];
        map(r[0] / kDetSize + ax, r[1] / kDetSize + ay, p.cx, p.cy);
        p.w = r[2] / s;
        p.h = r[3] / s;
        if (quarter_turns % 2) std::swap(p.w, p.h);
        for (int k = 0; k < 7; ++k)
            map(r[4 + 2 * k] / kDetSize + ax, r[5 + 2 * k] / kDetSize + ay, p.keypoints[2 * k], p.keypoints[2 * k + 1]);
        found.push_back(p);
    }
    std::sort(found.begin(), found.end(), [](const Palm& x, const Palm& y) { return x.score > y.score; });
    std::vector<Palm> keep;
    for (const Palm& p : found) {
        bool overlaps = false;
        for (const Palm& k : keep) overlaps |= box_iou(p, k) > 0.3f;
        if (!overlaps) keep.push_back(p);
    }
    last_detect_ms = (float)ms_since(t0);
    return keep;
}

Landmarks HandModels::landmarks(const Image& img, const HandRect& r, bool track) {
    const auto t0 = std::chrono::steady_clock::now();
    Landmarks out;
    const float c = std::cos(r.rotation), s = std::sin(r.rotation), k = r.size / kLmSize, half = kLmSize / 2.f;
    const float M[6] = {c * k, -s * k, r.cx - (c * half - s * half) * k, s * k, c * k, r.cy - (s * half + c * half) * k};
    warp(img, M, kLmSize, impl_->lm_in.data(), antialias);
    auto& o = impl_->lm_out;
    if (!(track ? impl_->lm_track : impl_->lm).run(impl_->lm_in, kLmSize, o, 2) || o[0].size() < 63 || o[1].empty()) return out;
    out.presence = o[1][0];
    for (int j = 0; j < kLandmarks; ++j) {
        const float u = o[0][3 * j], v = o[0][3 * j + 1];
        out.px[2 * j] = M[0] * u + M[1] * v + M[2];
        out.px[2 * j + 1] = M[3] * u + M[4] * v + M[5];
    }
    out.valid = true;
    last_landmark_ms = (float)ms_since(t0);
    return out;
}

HandRect rect_from_palm(const Palm& p) {
    const float x0 = p.keypoints[0], y0 = p.keypoints[1], x2 = p.keypoints[4], y2 = p.keypoints[5];
    HandRect r;
    r.rotation = wrap_angle(kPi / 2 - std::atan2(-(y2 - y0), x2 - x0));
    const float c = std::cos(r.rotation), s = std::sin(r.rotation), shift_y = -0.5f;  // towards the fingers
    r.cx = p.cx - p.h * shift_y * s;
    r.cy = p.cy + p.h * shift_y * c;
    r.size = std::max(p.w, p.h) * 2.6f;
    return r;
}

HandRect rect_from_landmarks(const Landmarks& lm) {
    // Rotation: wrist -> middle-finger base. Box: the landmarks' extent in the turned frame, centre shifted, x2.
    const float x0 = lm.px[0], y0 = lm.px[1], x1 = lm.px[18], y1 = lm.px[19];
    HandRect r;
    r.rotation = wrap_angle(kPi / 2 - std::atan2(-(y1 - y0), x1 - x0));
    const float c = std::cos(r.rotation), s = std::sin(r.rotation);
    float minu = 1e9f, maxu = -1e9f, minv = 1e9f, maxv = -1e9f;
    for (int j = 0; j < kLandmarks; ++j) {
        const float dx = lm.px[2 * j] - x0, dy = lm.px[2 * j + 1] - y0;
        const float u = c * dx + s * dy, v = -s * dx + c * dy;
        minu = std::min(minu, u), maxu = std::max(maxu, u);
        minv = std::min(minv, v), maxv = std::max(maxv, v);
    }
    float mu = (minu + maxu) / 2, mv = (minv + maxv) / 2;
    const float w = maxu - minu, h = maxv - minv;
    mv += h * -0.1f;
    r.cx = x0 + c * mu - s * mv;
    r.cy = y0 + s * mu + c * mv;
    r.size = std::max(w, h) * 2.0f;
    return r;
}

}  // namespace handpeek::mp
