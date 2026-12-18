// fht_camtest: measures what SteamVR's tracked-camera API (IVRTrackedCamera) gives us on the Frame.
// Prints camera properties and intrinsics, measures the real frame rate per frame type, saves one PNG of each.
// Read-only use of the public API; run on the Frame while SteamVR is running:
//   fht_camtest [seconds-per-type]      (default 5)
// Output: ~/fht_camtest_<time>/ (report.txt + PNGs)
#include <openvr.h>

#include "common/png_writer.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kMaxCameras = 4;  // vr::k_unMaxCameras lives only in openvr_driver.h

FILE* g_report = nullptr;
void out(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::fputs(buf, stdout);
    if (g_report) std::fputs(buf, g_report);
}

const char* type_name(vr::EVRTrackedCameraFrameType t) {
    switch (t) {
        case vr::VRTrackedCameraFrameType_Distorted: return "Distorted";
        case vr::VRTrackedCameraFrameType_Undistorted: return "Undistorted";
        case vr::VRTrackedCameraFrameType_MaximumUndistorted: return "MaximumUndistorted";
        default: return "?";
    }
}

}  // namespace

int main(int argc, char** argv) {
    int seconds = argc > 1 ? std::atoi(argv[1]) : 5;

    char stamp[64];
    std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&now));
    const char* home = std::getenv("HOME");
    std::string dir = std::string(home ? home : ".") + "/fht_camtest_" + stamp;
    mkdir(dir.c_str(), 0755);
    g_report = std::fopen((dir + "/report.txt").c_str(), "w");

    vr::EVRInitError ie = vr::VRInitError_None;
    vr::IVRSystem* sys = vr::VR_Init(&ie, vr::VRApplication_Background);
    if (!sys) {
        out("Couldn't connect to SteamVR: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(ie));
        return 1;
    }
    vr::IVRTrackedCamera* cam = vr::VRTrackedCamera();
    const vr::TrackedDeviceIndex_t hmd = vr::k_unTrackedDeviceIndex_Hmd;
    bool has = false;
    if (!cam || cam->HasCamera(hmd, &has) != vr::VRTrackedCameraError_None || !has) {
        out("SteamVR reports no tracked camera on the headset.\n");
        vr::VR_Shutdown();
        return 1;
    }

    // ---- Properties
    vr::ETrackedPropertyError pe;
    int ncam = sys->GetInt32TrackedDeviceProperty(hmd, vr::Prop_NumCameras_Int32, &pe);
    out("Prop_NumCameras: %d (err %d)\n", ncam, pe);
    out("Prop_CameraFrameLayout: 0x%x\n", sys->GetInt32TrackedDeviceProperty(hmd, vr::Prop_CameraFrameLayout_Int32, &pe));
    out("Prop_CameraStreamFormat: %d\n", sys->GetInt32TrackedDeviceProperty(hmd, vr::Prop_CameraStreamFormat_Int32, &pe));
    vr::HmdMatrix34_t xf[kMaxCameras] = {};
    uint32_t nb = sys->GetArrayTrackedDeviceProperty(hmd, vr::Prop_CameraToHeadTransforms_Matrix34_Array,
                                                     vr::k_unHmdMatrix34PropertyTag, xf, sizeof(xf), &pe);
    for (uint32_t c = 0; c < nb / sizeof(vr::HmdMatrix34_t); ++c)
        out("Camera %u to head: t=(%.4f %.4f %.4f) row0=(%.3f %.3f %.3f) row1=(%.3f %.3f %.3f) row2=(%.3f %.3f %.3f)\n", c,
            xf[c].m[0][3], xf[c].m[1][3], xf[c].m[2][3], xf[c].m[0][0], xf[c].m[0][1], xf[c].m[0][2], xf[c].m[1][0],
            xf[c].m[1][1], xf[c].m[1][2], xf[c].m[2][0], xf[c].m[2][1], xf[c].m[2][2]);
    int32_t dfun[kMaxCameras] = {};
    nb = sys->GetArrayTrackedDeviceProperty(hmd, vr::Prop_CameraDistortionFunction_Int32_Array, vr::k_unInt32PropertyTag,
                                            dfun, sizeof(dfun), &pe);
    for (uint32_t c = 0; c < nb / sizeof(int32_t); ++c) out("Camera %u distortion function: %d\n", c, dfun[c]);
    double dco[kMaxCameras * vr::k_unMaxDistortionFunctionParameters] = {};
    nb = sys->GetArrayTrackedDeviceProperty(hmd, vr::Prop_CameraDistortionCoefficients_Float_Array,
                                            vr::k_unFloatPropertyTag, dco, sizeof(dco), &pe);
    out("Distortion coefficients: %u bytes\n", nb);
    for (uint32_t c = 0; c < (uint32_t)ncam && c < kMaxCameras; ++c) {
        out("  camera %u:", c);
        for (uint32_t k = 0; k < vr::k_unMaxDistortionFunctionParameters; ++k)
            out(" %.6g", dco[c * vr::k_unMaxDistortionFunctionParameters + k]);
        out("\n");
    }

    const vr::EVRTrackedCameraFrameType types[] = {vr::VRTrackedCameraFrameType_Distorted,
                                                   vr::VRTrackedCameraFrameType_Undistorted,
                                                   vr::VRTrackedCameraFrameType_MaximumUndistorted};
    for (auto t : types) {
        uint32_t w = 0, h = 0, size = 0;
        auto e = cam->GetCameraFrameSize(hmd, t, &w, &h, &size);
        out("\n[%s] frame size %ux%u, buffer %u bytes (%s)\n", type_name(t), w, h, size, cam->GetCameraErrorNameFromEnum(e));
        for (int c = 0; c < ncam && c < 4; ++c) {
            vr::HmdVector2_t f{}, ctr{};
            if (cam->GetCameraIntrinsics(hmd, c, t, &f, &ctr) == vr::VRTrackedCameraError_None)
                out("  camera %d intrinsics: fx=%.2f fy=%.2f cx=%.2f cy=%.2f\n", c, f.v[0], f.v[1], ctr.v[0], ctr.v[1]);
        }
    }

    // ---- Streaming: frame rate per type
    vr::TrackedCameraHandle_t handle = INVALID_TRACKED_CAMERA_HANDLE;
    auto e = cam->AcquireVideoStreamingService(hmd, &handle);
    if (e != vr::VRTrackedCameraError_None) {
        out("\nAcquireVideoStreamingService failed: %s\n", cam->GetCameraErrorNameFromEnum(e));
        vr::VR_Shutdown();
        return 1;
    }
    out("\nStreaming acquired. Measuring %d s per frame type...\n", seconds);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // let the stream start

    for (auto t : types) {
        uint32_t w = 0, h = 0, size = 0;
        if (cam->GetCameraFrameSize(hmd, t, &w, &h, &size) != vr::VRTrackedCameraError_None || !size) continue;
        std::vector<uint8_t> buf(size);
        vr::CameraVideoStreamFrameHeader_t hdr{};
        uint32_t last_seq = 0, frames = 0, polls = 0, errors = 0;
        uint64_t first_exp = 0, last_exp = 0;
        bool saved = false;
        auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(seconds)) {
            ++polls;
            e = cam->GetVideoStreamFrameBuffer(handle, t, nullptr, 0, &hdr, sizeof(hdr));
            if (e == vr::VRTrackedCameraError_None && hdr.nFrameSequence != last_seq) {
                if (last_seq) ++frames;
                last_seq = hdr.nFrameSequence;
                if (!first_exp) first_exp = hdr.ulFrameExposureTime;
                last_exp = hdr.ulFrameExposureTime;
                if (!saved && frames > 5 &&
                    cam->GetVideoStreamFrameBuffer(handle, t, buf.data(), size, &hdr, sizeof(hdr)) ==
                        vr::VRTrackedCameraError_None) {
                    saved = true;
                    uint32_t bpp = hdr.nBytesPerPixel, fw = hdr.nWidth, fh = hdr.nHeight;
                    std::vector<uint8_t> rgb((size_t)fw * fh * 3);
                    for (size_t i = 0; i < (size_t)fw * fh && (i + 1) * bpp <= buf.size(); ++i)
                        for (int k = 0; k < 3; ++k) rgb[i * 3 + k] = buf[i * bpp + (bpp >= 3 ? k : 0)];
                    std::string png = dir + "/" + type_name(t) + ".png";
                    fht::png::write_png(png, rgb.data(), fw, fh, 3);
                    out("  saved %s (%ux%u, %u bytes/pixel)\n", png.c_str(), fw, fh, bpp);
                }
            } else if (e != vr::VRTrackedCameraError_None && e != vr::VRTrackedCameraError_NoFrameAvailable) {
                ++errors;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        out("[%s] %u new frames in %.1f s = %.1f fps  (polls %u, errors %u, last error %s)\n", type_name(t), frames, secs,
            frames / secs, polls, errors, cam->GetCameraErrorNameFromEnum(e));
        if (last_exp > first_exp && frames)
            out("  exposure clock: %llu ticks over %u frames\n", (unsigned long long)(last_exp - first_exp), frames);
    }

    cam->ReleaseVideoStreamingService(handle);
    vr::VR_Shutdown();
    out("\nDone. Results in %s\n", dir.c_str());
    if (g_report) std::fclose(g_report);
    return 0;
}
