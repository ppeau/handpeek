// handpeek-probe — phase 0 feasibility test.
//
// Shows a soft-edged coloured circle as a SteamVR overlay, fixed below and in
// front of the headset (roughly where your hands rest on a keyboard/HOTAS).
// Purpose: check that an overlay created by this process is visible
//   1. over the SteamVR dashboard / home, and
//   2. over a running game (Star Citizen streamed to the Steam Frame).
// It also prints what the runtime reports about the headset and cameras.
//
// Usage: handpeek-probe [--distance M] [--drop M] [--size M] [--seconds N]

#include <openvr.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

struct Options {
    float distance = 0.45f; // metres in front of the eyes
    float drop = 0.30f;     // metres below the eyes
    float size = 0.25f;     // overlay width in metres
    int seconds = 0;        // 0 = run until Ctrl+C / SteamVR quits
    bool quad = false;      // 4 opaque quadrants: green, magenta, blue, black
    int chromaMode = -1;    // >=0: set steamvr/chromaKeyMode while running
    int chromaColor = -1;   // >=0: set steamvr/chromaKeyColor while running
};

Options parseArgs(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        auto next = [&](float& v) {
            if (i + 1 < argc) v = std::strtof(argv[++i], nullptr);
        };
        if (!std::strcmp(argv[i], "--distance")) next(o.distance);
        else if (!std::strcmp(argv[i], "--drop")) next(o.drop);
        else if (!std::strcmp(argv[i], "--size")) next(o.size);
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) o.seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--quad")) o.quad = true;
        else if (!std::strcmp(argv[i], "--chroma-mode") && i + 1 < argc) o.chromaMode = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--chroma-color") && i + 1 < argc) o.chromaColor = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::printf("usage: handpeek-probe [--distance M] [--drop M] [--size M] [--seconds N]\n");
            std::exit(0);
        }
    }
    return o;
}

std::string deviceString(vr::IVRSystem* sys, vr::TrackedDeviceIndex_t dev, vr::ETrackedDeviceProperty prop) {
    char buf[vr::k_unMaxPropertyStringSize] = {};
    vr::ETrackedPropertyError err = vr::TrackedProp_Success;
    sys->GetStringTrackedDeviceProperty(dev, prop, buf, sizeof(buf), &err);
    return err == vr::TrackedProp_Success ? std::string(buf) : std::string("<n/a>");
}

// RGBA8 disc: translucent cyan fill, bright magenta ring, soft outer edge.
std::vector<uint8_t> makeCircle(int n) {
    std::vector<uint8_t> px(static_cast<size_t>(n) * n * 4, 0);
    const float c = (n - 1) * 0.5f;
    const float r = n * 0.5f - 2.0f;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float d = std::hypot(x - c, y - c);
            uint8_t* p = &px[(static_cast<size_t>(y) * n + x) * 4];
            const float edge = std::clamp((r - d) / 6.0f, 0.0f, 1.0f); // soft edge
            if (edge <= 0.0f) continue;
            const bool ring = d > r - 10.0f;
            p[0] = ring ? 255 : 0;
            p[1] = ring ? 0 : 200;
            p[2] = 255;
            p[3] = static_cast<uint8_t>((ring ? 255.0f : 110.0f) * edge);
        }
    }
    return px;
}

// Opaque disc split in 4 pure-colour quadrants (chroma key experiment):
// top-left green, top-right magenta, bottom-left blue, bottom-right black.
std::vector<uint8_t> makeQuad(int n) {
    std::vector<uint8_t> px(static_cast<size_t>(n) * n * 4, 0);
    const float c = (n - 1) * 0.5f;
    const float r = n * 0.5f - 1.0f;
    static const uint8_t col[4][3] = {{0, 255, 0}, {255, 0, 255}, {0, 0, 255}, {0, 0, 0}};
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            if (std::hypot(x - c, y - c) > r) continue;
            const int q = (y < n / 2 ? 0 : 2) + (x < n / 2 ? 0 : 1);
            uint8_t* p = &px[(static_cast<size_t>(y) * n + x) * 4];
            p[0] = col[q][0];
            p[1] = col[q][1];
            p[2] = col[q][2];
            p[3] = 255;
        }
    }
    return px;
}

struct IntSetting {
    const char* key;
    int32_t old = 0;
    bool changed = false;
};

void setSteamVrInt(IntSetting& s, int value) {
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    s.old = vr::VRSettings()->GetInt32("steamvr", s.key, &e);
    std::printf("[probe] steamvr/%s was %d (err %d), setting %d\n", s.key, s.old, e, value);
    vr::VRSettings()->SetInt32("steamvr", s.key, value, &e);
    s.changed = e == vr::VRSettingsError_None;
    if (!s.changed) std::printf("[probe] could not set steamvr/%s (err %d)\n", s.key, e);
}

void restoreSteamVrInt(IntSetting& s) {
    if (!s.changed) return;
    vr::EVRSettingsError e = vr::VRSettingsError_None;
    vr::VRSettings()->SetInt32("steamvr", s.key, s.old, &e);
    std::printf("[probe] steamvr/%s restored to %d (err %d)\n", s.key, s.old, e);
}

} // namespace

int main(int argc, char** argv) {
    const Options opt = parseArgs(argc, argv);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    vr::EVRInitError initErr = vr::VRInitError_None;
    vr::IVRSystem* sys = vr::VR_Init(&initErr, vr::VRApplication_Overlay);
    if (initErr != vr::VRInitError_None) {
        std::fprintf(stderr, "VR_Init failed: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(initErr));
        return 1;
    }

    // ---- Diagnostics --------------------------------------------------------
    const auto hmd = vr::k_unTrackedDeviceIndex_Hmd;
    std::printf("[probe] tracking system : %s\n", deviceString(sys, hmd, vr::Prop_TrackingSystemName_String).c_str());
    std::printf("[probe] model           : %s\n", deviceString(sys, hmd, vr::Prop_ModelNumber_String).c_str());
    std::printf("[probe] manufacturer    : %s\n", deviceString(sys, hmd, vr::Prop_ManufacturerName_String).c_str());
    std::printf("[probe] driver version  : %s\n", deviceString(sys, hmd, vr::Prop_DriverVersion_String).c_str());
    std::printf("[probe] runtime         : %s\n", sys->GetRuntimeVersion());
    if (auto* cam = vr::VRTrackedCamera()) {
        bool has = false;
        cam->HasCamera(hmd, &has);
        std::printf("[probe] IVRTrackedCamera: %s\n", has ? "camera reported" : "no camera reported");
    }

    // ---- Overlay ------------------------------------------------------------
    vr::IVROverlay* ov = vr::VROverlay();
    vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid;
    vr::EVROverlayError oe = ov->CreateOverlay("handpeek.probe", "handpeek probe", &h);
    if (oe != vr::VROverlayError_None) {
        std::fprintf(stderr, "CreateOverlay failed: %s\n", ov->GetOverlayErrorNameFromEnum(oe));
        vr::VR_Shutdown();
        return 1;
    }

    constexpr int kTex = 256;
    std::vector<uint8_t> tex = opt.quad ? makeQuad(kTex) : makeCircle(kTex);
    IntSetting ckMode{"chromaKeyMode"}, ckColor{"chromaKeyColor"};
    if (opt.chromaColor >= 0) setSteamVrInt(ckColor, opt.chromaColor);
    if (opt.chromaMode >= 0) setSteamVrInt(ckMode, opt.chromaMode);
    ov->SetOverlayRaw(h, tex.data(), kTex, kTex, 4);
    ov->SetOverlayWidthInMeters(h, opt.size);
    ov->SetOverlaySortOrder(h, 100);

    // Fixed relative to the headset: centred, `drop` below, `distance` ahead,
    // tilted ~35° so it faces the eyes like a patch of desk would.
    // Rx(a) maps the quad normal (0,0,1) to (0,-sin a,cos a): a < 0 tilts it up toward the eyes.
    const float a = -35.0f * 3.14159265f / 180.0f;
    vr::HmdMatrix34_t m = {{
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, std::cos(a), -std::sin(a), -opt.drop},
        {0.0f, std::sin(a), std::cos(a), -opt.distance},
    }};
    ov->SetOverlayTransformTrackedDeviceRelative(h, hmd, &m);
    ov->ShowOverlay(h);

    std::printf("[probe] overlay shown: %.2f m wide, %.2f m ahead, %.2f m below. Ctrl+C to stop.\n",
                opt.size, opt.distance, opt.drop);
    std::fflush(stdout);

    const auto start = std::chrono::steady_clock::now();
    while (!g_stop) {
        vr::VREvent_t ev;
        while (sys->PollNextEvent(&ev, sizeof(ev))) {
            if (ev.eventType == vr::VREvent_Quit) {
                std::printf("[probe] SteamVR is quitting\n");
                g_stop = true;
            }
        }
        if (opt.seconds > 0 &&
            std::chrono::steady_clock::now() - start > std::chrono::seconds(opt.seconds)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    ov->DestroyOverlay(h);
    restoreSteamVrInt(ckMode);
    restoreSteamVrInt(ckColor);
    vr::VR_Shutdown();
    std::printf("[probe] stopped\n");
    return 0;
}
