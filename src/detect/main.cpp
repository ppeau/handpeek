// handpeek-detect: live hand tracking on the Steam Frame's colour cameras (their luma), via camtap.
// Prints per camera: hands, model runs and timings, CPU use. Optional snapshots with circles.
//
//   handpeek-detect [--seconds N] [--track-hz N] [--cpus LIST] [--no-idle] [--snap DIR] [--models DIR]
//                   [--detector full|lite] [--landmarks full|lite] [--track-landmarks full|lite] [--min-palm S]
//                   [--antialias] [--record DIR [--record-ms 500] [--record-max 4000]] [--bench]
//                   [--replay-steps N] [--replay FILE.ppm|FILE.pgm...]
//
// MediaPipe's recipe, as UmeFrame runs it: the palm detector (low threshold) proposes hands, the landmark model
// confirms them (presence score) and then follows each hand frame to frame from its own landmarks. The detector
// only runs to find hands that aren't followed yet.
//
// The Frame also runs eye tracking (foveated streaming), the stream decoder and the compositor, all latency
// critical. So this process runs SCHED_IDLE (it only gets CPU nobody else wants), on the cores given by --cpus,
// never on the GPU, and always works on the newest frame (if it falls behind it skips frames, it doesn't queue).
#include <linux/limits.h>
#include <linux/videodev2.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../camtap/camtap_receiver.h"
#include "mp_hands.h"

using namespace handpeek;
using namespace handpeek::camtap;
using Clock = std::chrono::steady_clock;

namespace {

float kMinPalm = 0.15f;  // palm score to try a crop: far hands score low (saved captures: 0.15 finds 54% of far hands, 0.25 47%)
constexpr float kMinPresence = 0.5f;   // landmark presence to accept a new hand
constexpr float kKeepPresence = 0.4f;  // ... and to keep following one

struct Hand {
    mp::HandRect rect;      // where to look on the next frame
    mp::Landmarks lm;       // last landmarks
    float cx = 0, cy = 0, radius = 0;  // circle around the hand, image pixels
    float score = 0;  // presence when it was found (full landmark model)
    int misses = 0;
};

// Two circles on one hand (often of different sizes: a fist and the open hand around it).
bool same_hand(const Hand& a, const Hand& b) {
    return std::hypot(a.cx - b.cx, a.cy - b.cy) < 0.7f * std::max(a.radius, b.radius);
}

// One search step: a region (see region_geom) and the quarter turns to apply.
struct Step {
    uint8_t region, turns;
};

struct Camera {
    std::vector<Hand> hands;
    std::vector<Step> plan;
    size_t search_step = 0;
    Clock::time_point next_track{}, next_search{}, last_find{}, last_hand{}, next_snap{}, next_record{};
    int track_runs = 0, det_runs = 0;  // stats for the report period
    double track_ms = 0, det_ms = 0;
};

double cpu_seconds() {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
}

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

std::string default_models() {
    char exe[PATH_MAX] = {};
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    std::string dir = n > 0 ? std::string(exe, n) : std::string(".");
    dir = dir.substr(0, dir.rfind('/'));
    return dir + "/../share/handpeek/models";
}

// "2-6" or "2,3,7" -> affinity mask. Returns false if empty or malformed.
bool parse_cpus(const std::string& s, cpu_set_t& set) {
    CPU_ZERO(&set);
    size_t i = 0;
    int count = 0;
    while (i < s.size()) {
        char* end = nullptr;
        long a = std::strtol(s.c_str() + i, &end, 10), b = a;
        if (end == s.c_str() + i) return false;
        i = end - s.c_str();
        if (i < s.size() && s[i] == '-') {
            b = std::strtol(s.c_str() + i + 1, &end, 10);
            i = end - s.c_str();
        }
        for (long c = a; c <= b && c < CPU_SETSIZE; ++c, ++count) CPU_SET(c, &set);
        if (i < s.size() && s[i] == ',') ++i;
    }
    return count > 0;
}

void circle_from_landmarks(Hand& h) {
    float sx = 0, sy = 0;
    for (int j = 0; j < mp::kLandmarks; ++j) sx += h.lm.px[2 * j], sy += h.lm.px[2 * j + 1];
    h.cx = sx / mp::kLandmarks;
    h.cy = sy / mp::kLandmarks;
    float r = 0;
    for (int j = 0; j < mp::kLandmarks; ++j) r = std::max(r, std::hypot(h.lm.px[2 * j] - h.cx, h.lm.px[2 * j + 1] - h.cy));
    h.radius = r * 1.15f;
}

// Search regions, as a square (centre, side; side 0 = the whole frame, letterboxed) turned by quarter turns before
// detection (the cameras are rolled, so hands come in from the sides). Region ids:
//   0 whole frame (hands up close), 1-9 half-size tiles (3x3, row-major), 10-13 quadrants of 0.6 (TL, BL, TR, BR),
//   14-22 third-size tiles (3x3, row-major; hands far away).
void region_geom(int id, float W, float H, float& cx, float& cy, float& side) {
    const float L = std::max(W, H);
    if (id <= 0) {
        cx = cy = side = 0;
    } else if (id <= 9) {
        cx = ((id - 1) % 3 + 1) * W / 4, cy = ((id - 1) / 3 + 1) * H / 4, side = L / 2;
    } else if (id <= 13) {
        cx = (id <= 11 ? 0.3f : 0.7f) * W, cy = ((id - 10) % 2 ? 0.7f : 0.3f) * H, side = 0.6f * L;
    } else {
        cx = ((id - 14) % 3 + 0.5f) * W / 3, cy = ((id - 14) / 3 + 0.5f) * H / 3, side = L / 3;
    }
}

// Search order per colour camera: the steps that found the most hands, greedily, over 791 frames captured on the
// Frame (hands at 10-70 cm, both hands, desk). Checked on sessions it was not learned from: the first 16 steps
// find 77-79% of the hands an exhaustive search finds, against 71-73% for 20 steps of a plain cycle.
constexpr Step kPlanVideo0[] = {{11, 0}, {0, 3}, {7, 3}, {1, 0}, {0, 1}, {10, 2}, {11, 2}, {0, 0},
                                {2, 3},  {1, 2}, {7, 0}, {4, 1}, {10, 0}, {7, 2}, {5, 3},  {14, 0}};
constexpr Step kPlanVideo3[] = {{13, 1}, {12, 1}, {0, 2}, {9, 1}, {3, 1}, {13, 2}, {0, 0},  {5, 2},
                                {9, 3},  {21, 2}, {3, 2}, {6, 2}, {12, 3}, {8, 2}, {1, 1}, {6, 0}};

// The camera's search sequence: its plan, with one other step (whole frame, half tiles, quadrants, any turn; in
// turn) after every four, so hands held in unusual ways (other seat, other controls) are still found.
std::vector<Step> search_plan(uint32_t node) {
    std::vector<Step> plan;
    if (node == 0) plan.assign(std::begin(kPlanVideo0), std::end(kPlanVideo0));
    if (node == 3) plan.assign(std::begin(kPlanVideo3), std::end(kPlanVideo3));
    std::vector<Step> rest;
    for (int t = 0; t < 4; ++t)
        for (int r = 0; r <= 13; ++r) {
            bool in = false;
            for (const Step& p : plan) in |= p.region == r && p.turns == t;
            if (!in) rest.push_back({(uint8_t)r, (uint8_t)t});
        }
    if (plan.empty()) return rest;
    std::vector<Step> seq;
    for (size_t cycle = 0; cycle * 4 < rest.size(); ++cycle)  // plan, repeated, interleaved with all of `rest`
        for (size_t i = 0; i < plan.size(); ++i) {
            seq.push_back(plan[i]);
            if (i % 4 == 3 && cycle * 4 + i / 4 < rest.size()) seq.push_back(rest[cycle * 4 + i / 4]);
        }
    return seq;
}

// Writes the luma at half size (2x2 averages) as a PGM, for training and replay (--record). Atomic (temp + rename).
bool write_half_pgm(const uint8_t* y, int width, int height, int stride, const std::string& path) {
    const int w = width / 2, h = height / 2;
    std::vector<uint8_t> out((size_t)w * h);
    for (int j = 0; j < h; ++j) {
        const uint8_t* r0 = y + (size_t)(2 * j) * stride;
        const uint8_t* r1 = r0 + stride;
        for (int i = 0; i < w; ++i) out[(size_t)j * w + i] = (uint8_t)((r0[2 * i] + r0[2 * i + 1] + r1[2 * i] + r1[2 * i + 1] + 2) >> 2);
    }
    const std::string tmp = path + ".part";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "P5\n%d %d\n255\n", w, h);
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    if (std::fclose(f) != 0 || !ok) return false;
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// Writes a downscaled (factor 4) colour snapshot with each hand's circle (magenta) and landmarks (green).
void snapshot(const uint8_t* y, const uint8_t* uv, int width, int height, int stride, const std::vector<Hand>& hands,
              const std::string& path) {
    const int s = 4, w = width / s, h = height / s;
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            const int X = i * s, Y = j * s;
            const float L = y[(size_t)Y * stride + X];
            const uint8_t* c = uv + (size_t)(Y / 2) * stride + (X & ~1);
            const float U = c[0] - 128.f, V = c[1] - 128.f;
            uint8_t* o = &rgb[((size_t)j * w + i) * 3];
            o[0] = (uint8_t)std::clamp(L + 1.402f * V, 0.f, 255.f);
            o[1] = (uint8_t)std::clamp(L - 0.344f * U - 0.714f * V, 0.f, 255.f);
            o[2] = (uint8_t)std::clamp(L + 1.772f * U, 0.f, 255.f);
        }
    auto put = [&](int x, int yy, uint8_t r, uint8_t g, uint8_t b) {
        if (x < 0 || yy < 0 || x >= w || yy >= h) return;
        uint8_t* o = &rgb[((size_t)yy * w + x) * 3];
        o[0] = r, o[1] = g, o[2] = b;
    };
    for (const Hand& t : hands) {
        for (int a = 0; a < 720; ++a)
            for (int d = -1; d <= 1; ++d)
                put((int)((t.cx + (t.radius + d * s) * std::cos(a * M_PI / 360)) / s),
                    (int)((t.cy + (t.radius + d * s) * std::sin(a * M_PI / 360)) / s), 255, 0, 255);
        for (int j = 0; j < mp::kLandmarks; ++j)
            for (int d = 0; d < 9; ++d) put((int)(t.lm.px[2 * j] / s) + d % 3 - 1, (int)(t.lm.px[2 * j + 1] / s) + d / 3 - 1, 0, 255, 0);
    }
    if (FILE* o = std::fopen(path.c_str(), "wb")) {
        std::fprintf(o, "P6\n%d %d\n255\n", w, h);
        std::fwrite(rgb.data(), 1, rgb.size(), o);
        std::fclose(o);
    }
}

}  // namespace

int main(int argc, char** argv) {
    int seconds = 30;
    bool bench = false, idle = true;
    double track_hz = 30;
    std::string snap_dir, models = default_models(), cpus = "2-6", det_model = "full", lm_model = "full", track_model = "lite";
    std::vector<std::string> replay;
    std::string record_dir;
    int record_ms = 500, record_max = 4000, recorded = 0;
    FILE* record_log = nullptr;
    int replay_steps = 16;
    bool antialias = false;  // --antialias: helps nothing on the saved (already shrunk) captures; to try live
    for (int i = 1; i < argc; ++i) {
        auto next = [&] { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--seconds")) seconds = std::atoi(next());
        else if (!std::strcmp(argv[i], "--track-hz")) track_hz = std::atof(next());
        else if (!std::strcmp(argv[i], "--cpus")) cpus = next();
        else if (!std::strcmp(argv[i], "--no-idle")) idle = false;
        else if (!std::strcmp(argv[i], "--snap")) snap_dir = next();
        else if (!std::strcmp(argv[i], "--record")) record_dir = next();
        else if (!std::strcmp(argv[i], "--record-ms")) record_ms = std::atoi(next());
        else if (!std::strcmp(argv[i], "--record-max")) record_max = std::atoi(next());
        else if (!std::strcmp(argv[i], "--models")) models = next();
        else if (!std::strcmp(argv[i], "--bench")) bench = true;
        else if (!std::strcmp(argv[i], "--detector")) det_model = next();
        else if (!std::strcmp(argv[i], "--landmarks")) lm_model = next();
        else if (!std::strcmp(argv[i], "--track-landmarks")) track_model = next();
        else if (!std::strcmp(argv[i], "--antialias")) antialias = true;
        else if (!std::strcmp(argv[i], "--min-palm")) kMinPalm = (float)std::atof(next());
        else if (!std::strcmp(argv[i], "--replay-steps")) replay_steps = std::atoi(next());
        else if (!std::strcmp(argv[i], "--replay")) {  // --replay FILE.ppm... (rest of the arguments)
            while (i + 1 < argc) replay.push_back(argv[++i]);
        }
    }
    if (!snap_dir.empty()) mkdir(snap_dir.c_str(), 0755);

    // Stay out of the way of eye tracking, the stream decoder and the compositor.
    cpu_set_t set;
    if (!cpus.empty() && cpus != "all") {
        if (!parse_cpus(cpus, set) || sched_setaffinity(0, sizeof(set), &set) != 0)
            std::printf("[detect] can't use cpus %s: %s\n", cpus.c_str(), std::strerror(errno));
    }
    if (idle) {
        sched_param sp{};
        if (sched_setscheduler(0, SCHED_IDLE, &sp) != 0) std::printf("[detect] SCHED_IDLE refused: %s\n", std::strerror(errno));
    }

    mp::HandModels net;
    std::string err;
    net.antialias = antialias;
    if (!net.load(models, det_model, lm_model, track_model, 1, err)) {
        std::printf("[detect] models: %s\n", err.c_str());
        return 1;
    }
    std::printf("[detect] ncnn, MediaPipe detector %s, landmarks %s (follow: %s), 1 thread, cpus %s, %s, tracking %.0f Hz per camera\n",
                det_model.c_str(), lm_model.c_str(), track_model.c_str(), cpus.c_str(), idle ? "SCHED_IDLE" : "normal priority", track_hz);

    if (bench) {  // model speed on a synthetic image, no camera needed
        std::vector<uint8_t> img(2464 * 2464, 100);
        mp::Image im{img.data(), 2464, 2464, 2464};
        for (int i = 0; i < 5; ++i) net.detect_palms(im, 0.5f);
        double c0 = cpu_seconds();
        auto t = Clock::now();
        for (int i = 0; i < 40; ++i) net.detect_palms(im, 0.5f);
        std::printf("[bench] palm detector: %.1f ms (wall), %.1f ms CPU\n", ms_since(t) / 40, (cpu_seconds() - c0) * 25);
        mp::HandRect r{1200, 1200, 600, 0};
        for (int i = 0; i < 5; ++i) net.landmarks(im, r);
        c0 = cpu_seconds();
        t = Clock::now();
        for (int i = 0; i < 40; ++i) net.landmarks(im, r);
        std::printf("[bench] landmarks (confirm): %.1f ms (wall), %.1f ms CPU\n", ms_since(t) / 40, (cpu_seconds() - c0) * 25);
        c0 = cpu_seconds();
        t = Clock::now();
        for (int i = 0; i < 40; ++i) net.landmarks(im, r, true);
        std::printf("[bench] landmarks (follow): %.1f ms (wall), %.1f ms CPU\n", ms_since(t) / 40, (cpu_seconds() - c0) * 25);
        return 0;
    }

    if (!replay.empty()) {  // offline check on saved camera images (PPM): full search, then 2 follow-up frames
        std::vector<std::string> files(replay.begin(), replay.end());
        int total = 0, with_hands = 0;
        for (const std::string& path : files) {
            FILE* f = std::fopen(path.c_str(), "rb");
            if (!f) continue;
            int w = 0, h = 0, maxv = 0;
            char magic[3] = {};
            if (std::fscanf(f, "%2s %d %d %d", magic, &w, &h, &maxv) != 4 || (std::strcmp(magic, "P6") && std::strcmp(magic, "P5")) ||
                w <= 0 || h <= 0) {
                std::fclose(f);
                continue;
            }
            std::fgetc(f);
            const bool is_grey = magic[1] == '5';  // P5: a --record frame (grey); P6: a --snap one (colour)
            std::vector<uint8_t> rgb((size_t)w * h * 3), grey((size_t)w * h), uv((size_t)w * ((h + 1) / 2), 128);
            const size_t got = std::fread(is_grey ? grey.data() : rgb.data(), 1, is_grey ? grey.size() : rgb.size(), f);
            std::fclose(f);
            if (got != (is_grey ? grey.size() : rgb.size())) continue;
            if (is_grey)
                for (size_t i = 0; i < grey.size(); ++i) rgb[3 * i] = rgb[3 * i + 1] = rgb[3 * i + 2] = grey[i];
            for (size_t i = 0; i < grey.size(); ++i)
                grey[i] = (uint8_t)((77 * rgb[3 * i] + 150 * rgb[3 * i + 1] + 29 * rgb[3 * i + 2]) >> 8);
            for (int yy = 0; yy + 1 < h; yy += 2)  // chroma for the snapshot (BT.601, like the camera)
                for (int xx = 0; xx + 1 < w; xx += 2) {
                    const uint8_t* p = &rgb[((size_t)yy * w + xx) * 3];
                    const float Y = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
                    uv[(size_t)(yy / 2) * w + xx] = (uint8_t)std::clamp((p[2] - Y) * 0.564f + 128, 0.f, 255.f);
                    uv[(size_t)(yy / 2) * w + xx + 1] = (uint8_t)std::clamp((p[0] - Y) * 0.713f + 128, 0.f, 255.f);
                }
            mp::Image img{grey.data(), w, h, w};
            std::vector<Hand> hands;
            const size_t slash = path.rfind('/'), vpos = path.find("video", slash == std::string::npos ? 0 : slash);
            const std::vector<Step> plan = search_plan(vpos == std::string::npos ? 99 : (uint32_t)std::atoi(path.c_str() + vpos + 5));
            for (int k = 0; k < replay_steps && hands.size() < 2; ++k) {
                const Step st = plan[k % plan.size()];
                float rcx, rcy, rside;
                region_geom(st.region, (float)w, (float)h, rcx, rcy, rside);
                for (const mp::Palm& p : net.detect_palms(img, kMinPalm, rcx, rcy, rside, st.turns)) {
                    if (hands.size() >= 2) break;
                    bool known = false;
                    for (const Hand& o : hands) known |= std::hypot(p.cx - o.cx, p.cy - o.cy) < o.radius;
                    if (known) continue;
                    mp::Landmarks lm = net.landmarks(img, mp::rect_from_palm(p));
                    if (!lm.valid || lm.presence < kMinPresence) continue;
                    Hand nh;
                    nh.lm = lm;
                    nh.score = lm.presence;
                    nh.rect = mp::rect_from_landmarks(lm);
                    circle_from_landmarks(nh);
                    bool dup = false;
                    for (const Hand& o : hands) dup |= same_hand(o, nh);
                    if (!dup) hands.push_back(nh);
                }
            }
            for (int it = 0; it < 2; ++it)  // follow-up passes, as on live frames: refines the landmarks
                for (Hand& hh : hands) {
                    mp::Landmarks lm = net.landmarks(img, hh.rect, true);
                    if (lm.valid && lm.presence >= kKeepPresence) {
                        hh.lm = lm;
                        hh.rect = mp::rect_from_landmarks(lm);
                        circle_from_landmarks(hh);
                    }
                }
            ++total;
            with_hands += !hands.empty();
            std::printf("%s: %zu hand(s)", path.c_str(), hands.size());
            for (const Hand& hh : hands) std::printf(" (%.0f,%.0f r%.0f p%.2f)", hh.cx, hh.cy, hh.radius, hh.lm.presence);
            std::printf("\n");
            if (!snap_dir.empty()) {
                // Snapshot works at a quarter of the size: scale the image up by 4 is wasteful; draw at full size.
                std::string out = snap_dir + "/" + path.substr(path.rfind('/') + 1);
                std::vector<Hand> scaled = hands;
                std::vector<uint8_t> y4((size_t)w * 4 * h * 4), uv4((size_t)w * 4 * h * 2);
                for (int yy = 0; yy < h * 4; ++yy)
                    for (int xx = 0; xx < w * 4; ++xx) y4[(size_t)yy * w * 4 + xx] = grey[(size_t)(yy / 4) * w + xx / 4];
                for (int yy = 0; yy < h * 2; ++yy)
                    for (int xx = 0; xx < w * 4; ++xx)
                        uv4[(size_t)yy * w * 4 + xx] = uv[(size_t)(yy / 4) * w + ((xx / 4) & ~1) + (xx & 1)];
                for (Hand& sh : scaled) {
                    sh.cx *= 4, sh.cy *= 4, sh.radius *= 4;
                    for (float& v : sh.lm.px) v *= 4;
                }
                snapshot(y4.data(), uv4.data(), w * 4, h * 4, w * 4, scaled, out);
            }
        }
        std::printf("[replay] %d images, %d with at least one hand\n", total, with_hands);
        return 0;
    }

    Receiver rx;
    if (!rx.listen()) {
        std::printf("[detect] can't listen on %s: %s\n", rx.path(), std::strerror(errno));
        return 1;
    }
    std::printf("[detect] waiting for XRService on %s\n", rx.path());

    std::map<uint32_t, Camera> cams;
    const auto track_period = std::chrono::microseconds((int64_t)(1e6 / track_hz));
    const auto t_end = Clock::now() + std::chrono::seconds(seconds);
    auto next_report = Clock::now() + std::chrono::seconds(1);
    double cpu0 = cpu_seconds();
    auto wall0 = Clock::now();
    int skipped = 0;

    while (Clock::now() < t_end) {
        // Drain everything waiting and keep only each camera's newest frame.
        std::map<uint32_t, const MappedBuffer*> newest;
        int got = 0;
        auto keep = [&](const MappedBuffer& m, const FrameMsg&) {
            const BufferMsg& b = m.info;
            if (b.pixelformat != V4L2_PIX_FMT_NV12 || b.width < 1000) return;  // colour cameras only
            if (newest.count(b.node)) ++skipped;
            newest[b.node] = &m;
            ++got;
        };
        if (rx.pump(200, keep))
            while (rx.pump(0, keep)) {
            }

        for (auto& [node, mb] : newest) {
            const BufferMsg& b = mb->info;
            Camera& cam = cams[node];
            const auto now = Clock::now();
            const int stride = (int)luma_stride(b);
            const uint8_t* yp = mb->plane[0] + b.data_offset[0];
            mp::Image img{yp, (int)b.width, (int)b.height, stride};
            const float W = (float)b.width, H = (float)b.height;
            auto& hands = cam.hands;

            // 1) follow each hand from its own landmarks
            if (now >= cam.next_track) {
                cam.next_track = now + track_period;
                for (Hand& h : hands) {
                    auto t = Clock::now();
                    mp::Landmarks lm = net.landmarks(img, h.rect, true);
                    cam.track_ms += ms_since(t);
                    ++cam.track_runs;
                    if (lm.valid && lm.presence >= kKeepPresence) {
                        h.lm = lm;
                        h.rect = mp::rect_from_landmarks(lm);
                        h.misses = 0;
                        circle_from_landmarks(h);
                    } else {
                        ++h.misses;
                    }
                }
                hands.erase(std::remove_if(hands.begin(), hands.end(), [](const Hand& h) { return h.misses >= 2; }),
                            hands.end());
                for (size_t i = 0; i < hands.size(); ++i)  // two followers on one hand: keep one
                    for (size_t j = i + 1; j < hands.size(); ++j)
                        if (same_hand(hands[i], hands[j])) {
                            hands.erase(hands.begin() + j);
                            --j;
                        }
                if (!hands.empty()) cam.last_hand = now;
            }

            // 2) look for hands not followed yet. Pace (UmeFrame's): nonstop-ish with no hand, every 250 ms for
            // 3 s after a find (the other hand is usually coming too), every 1 s with one hand, idle after 5 s
            // without any hand. With two, every 2 s: a better hand found then takes the place of the weaker one
            // (some desk objects pass for a hand, at presence 0.5-0.85, and would otherwise hold a place).
            if (now >= cam.next_search) {
                int ms;
                if (hands.size() >= 2) ms = 2000;
                else if (!hands.empty()) ms = (now - cam.last_find < std::chrono::seconds(3)) ? 250 : 1000;
                else ms = (now - cam.last_hand < std::chrono::seconds(5)) ? 100 : 200;
                cam.next_search = now + std::chrono::milliseconds(ms);

                if (cam.plan.empty()) cam.plan = search_plan(node);
                const Step st = cam.plan[cam.search_step++ % cam.plan.size()];
                float rcx, rcy, rside;
                region_geom(st.region, W, H, rcx, rcy, rside);
                auto t = Clock::now();
                auto palms = net.detect_palms(img, kMinPalm, rcx, rcy, rside, st.turns);
                int tried = 0;
                for (const mp::Palm& p : palms) {
                    if (tried >= 2) break;
                    bool known = false;
                    for (const Hand& h : hands) known |= std::hypot(p.cx - h.cx, p.cy - h.cy) < h.radius;
                    if (known) continue;
                    ++tried;
                    Hand h;
                    mp::Landmarks lm = net.landmarks(img, mp::rect_from_palm(p));
                    if (!lm.valid || lm.presence < kMinPresence) continue;
                    h.lm = lm;
                    h.score = lm.presence;
                    h.rect = mp::rect_from_landmarks(lm);
                    circle_from_landmarks(h);
                    bool dup = false;
                    for (const Hand& o : hands) dup |= same_hand(o, h);
                    if (dup) continue;
                    if (hands.size() >= 2) {
                        auto weak = std::min_element(hands.begin(), hands.end(),
                                                     [](const Hand& a, const Hand& b) { return a.score < b.score; });
                        if (h.score < weak->score + 0.05f) continue;
                        *weak = h;
                    } else {
                        hands.push_back(h);
                    }
                    cam.last_find = cam.last_hand = now;
                }
                cam.det_ms += ms_since(t);
                ++cam.det_runs;
            }

            // Training/validation frames: each colour camera every record_ms, half size, plus what was found on it
            // (record.log, in --replay's output format, coordinates in the saved image).
            if (!record_dir.empty() && recorded < record_max && now >= cam.next_record) {
                cam.next_record = now + std::chrono::milliseconds(record_ms);
                if (!record_log) record_log = std::fopen((record_dir + "/record.log").c_str(), "a");
                char name[96];
                std::snprintf(name, sizeof(name), "video%u_%lld.pgm", node,
                              (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch()).count());
                if (write_half_pgm(yp, b.width, b.height, stride, record_dir + "/" + name)) {
                    ++recorded;
                    if (record_log) {
                        std::fprintf(record_log, "%s: %zu hand(s)", name, hands.size());
                        for (const Hand& h : hands)
                            std::fprintf(record_log, " (%.0f,%.0f r%.0f p%.2f)", h.cx / 2, h.cy / 2, h.radius / 2, h.lm.presence);
                        std::fprintf(record_log, "\n");
                        std::fflush(record_log);
                    }
                    if (recorded == record_max) std::printf("[detect] recorded %d frames, recording stops\n", recorded);
                }
            }

            if (!snap_dir.empty() && now >= cam.next_snap) {
                cam.next_snap = now + std::chrono::seconds(1);
                static int n = 0;
                snapshot(yp, yp + (size_t)stride * b.height, b.width, b.height, stride, hands,
                         snap_dir + "/video" + std::to_string(node) + "_" + std::to_string(n++) + ".ppm");
            }
        }

        const auto now = Clock::now();
        if (now >= next_report) {
            next_report = now + std::chrono::seconds(1);
            const double cpu = cpu_seconds(), wall = std::chrono::duration<double>(now - wall0).count();
            std::printf("[detect] cpu %4.1f%% of one core, skipped %2d |", (cpu - cpu0) / wall * 100, skipped);
            cpu0 = cpu;
            wall0 = now;
            skipped = 0;
            if (cams.empty()) std::printf(" no colour frames%s", rx.connected() ? "" : " (XRService not connected)");
            for (auto& [node, c] : cams) {
                std::printf(" video%u: lm %2d x %4.1f ms, search %d x %4.1f ms, hands", node, c.track_runs,
                            c.track_runs ? c.track_ms / c.track_runs : 0.0, c.det_runs,
                            c.det_runs ? c.det_ms / c.det_runs : 0.0);
                for (const Hand& h : c.hands) std::printf(" (%4.0f,%4.0f r%3.0f p%.2f)", h.cx, h.cy, h.radius, h.lm.presence);
                if (c.hands.empty()) std::printf(" -");
                std::printf(" |");
                c.track_runs = c.det_runs = 0;
                c.track_ms = c.det_ms = 0;
            }
            std::printf("\n");
            std::fflush(stdout);
        }
    }
    return 0;
}
