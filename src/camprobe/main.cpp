// handpeek-camprobe — phase 2 investigation.
//
// Asks SteamVR's standard camera API (IVRTrackedCamera) what the headset
// exposes, then streams for a few seconds and reports:
//   - camera count, frame layout, stream format, per-camera calibration
//   - frame size per frame type (distorted / undistorted / max undistorted)
//   - real frame rate (distinct frame sequences per second) and fetch cost
//   - one image per frame type saved as PPM in the output directory
//
// Usage: handpeek-camprobe [--seconds N] [--out DIR]

#include <openvr.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
constexpr uint32_t kMaxCams = 16;

const char* frameTypeName(vr::EVRTrackedCameraFrameType t) {
    switch (t) {
        case vr::VRTrackedCameraFrameType_Distorted: return "distorted";
        case vr::VRTrackedCameraFrameType_Undistorted: return "undistorted";
        case vr::VRTrackedCameraFrameType_MaximumUndistorted: return "maxundistorted";
        default: return "?";
    }
}

int32_t intProp(vr::IVRSystem* s, vr::ETrackedDeviceProperty p, vr::ETrackedPropertyError* e) {
    return s->GetInt32TrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, p, e);
}

void printCalibration(vr::IVRSystem* sys, int32_t numCams) {
    const auto hmd = vr::k_unTrackedDeviceIndex_Hmd;
    vr::ETrackedPropertyError err;
    const uint32_t n = numCams > 0 ? static_cast<uint32_t>(numCams) : kMaxCams;

    vr::HmdMatrix34_t xf[kMaxCams] = {};
    uint32_t bytes = sys->GetArrayTrackedDeviceProperty(hmd, vr::Prop_CameraToHeadTransforms_Matrix34_Array,
                                                        vr::k_unHmdMatrix34PropertyTag, xf, sizeof(xf), &err);
    const uint32_t nXf = err == vr::TrackedProp_Success ? bytes / sizeof(vr::HmdMatrix34_t) : 0;
    std::printf("[cam] camera->head transforms: %u (%s)\n", nXf, sys->GetPropErrorNameFromEnum(err));
    for (uint32_t i = 0; i < nXf && i < n; ++i) {
        const auto& m = xf[i].m;
        std::printf("      cam%u pos(m)=(% .4f % .4f % .4f) fwd=(% .3f % .3f % .3f)\n", i, m[0][3], m[1][3], m[2][3],
                    -m[0][2], -m[1][2], -m[2][2]);
    }

    int32_t fn[kMaxCams] = {};
    bytes = sys->GetArrayTrackedDeviceProperty(hmd, vr::Prop_CameraDistortionFunction_Int32_Array,
                                               vr::k_unInt32PropertyTag, fn, sizeof(fn), &err);
    const uint32_t nFn = err == vr::TrackedProp_Success ? bytes / sizeof(int32_t) : 0;
    std::printf("[cam] distortion functions: %u (%s)", nFn, sys->GetPropErrorNameFromEnum(err));
    for (uint32_t i = 0; i < nFn; ++i) std::printf(" %d", fn[i]);
    std::printf("   (0=none 1=ftheta 2=extended ftheta)\n");

    double co[kMaxCams][vr::k_unMaxDistortionFunctionParameters] = {};
    bytes = sys->GetArrayTrackedDeviceProperty(hmd, vr::Prop_CameraDistortionCoefficients_Float_Array,
                                               vr::k_unDoublePropertyTag, co, sizeof(co), &err);
    const uint32_t nCo = err == vr::TrackedProp_Success ? bytes / sizeof(co[0]) : 0;
    std::printf("[cam] distortion coefficients: %u (%s)\n", nCo, sys->GetPropErrorNameFromEnum(err));
    for (uint32_t i = 0; i < nCo; ++i) {
        std::printf("      cam%u", i);
        for (double c : co[i]) std::printf(" % .6g", c);
        std::printf("\n");
    }
}

bool savePpm(const std::string& path, const uint8_t* px, uint32_t w, uint32_t h, uint32_t bpp) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::vector<uint8_t> row(static_cast<size_t>(w) * 3);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* p = px + (static_cast<size_t>(y) * w + x) * bpp;
            row[x * 3 + 0] = p[0];
            row[x * 3 + 1] = bpp >= 3 ? p[1] : p[0];
            row[x * 3 + 2] = bpp >= 3 ? p[2] : p[0];
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    int seconds = 5;
    std::string out = "/tmp";
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
    }

    vr::EVRInitError ie = vr::VRInitError_None;
    vr::IVRSystem* sys = vr::VR_Init(&ie, vr::VRApplication_Background);
    if (ie != vr::VRInitError_None) {
        std::fprintf(stderr, "VR_Init failed: %s\n", vr::VR_GetVRInitErrorAsEnglishDescription(ie));
        return 1;
    }
    vr::IVRTrackedCamera* cam = vr::VRTrackedCamera();
    const auto hmd = vr::k_unTrackedDeviceIndex_Hmd;

    bool has = false;
    vr::EVRTrackedCameraError ce = cam->HasCamera(hmd, &has);
    std::printf("[cam] HasCamera: %s (%s)\n", has ? "yes" : "no", cam->GetCameraErrorNameFromEnum(ce));

    vr::ETrackedPropertyError pe;
    const int32_t numCams = intProp(sys, vr::Prop_NumCameras_Int32, &pe);
    std::printf("[cam] NumCameras: %d (%s)\n", numCams, sys->GetPropErrorNameFromEnum(pe));
    const int32_t layout = intProp(sys, vr::Prop_CameraFrameLayout_Int32, &pe);
    std::printf("[cam] FrameLayout: 0x%x (%s)  [1=mono 2=stereo 0x10=top/bottom 0x20=left/right]\n", layout,
                sys->GetPropErrorNameFromEnum(pe));
    const int32_t fmt = intProp(sys, vr::Prop_CameraStreamFormat_Int32, &pe);
    std::printf("[cam] StreamFormat: %d (%s)\n", fmt, sys->GetPropErrorNameFromEnum(pe));
    printCalibration(sys, numCams);

    const vr::EVRTrackedCameraFrameType types[] = {vr::VRTrackedCameraFrameType_Distorted,
                                                   vr::VRTrackedCameraFrameType_Undistorted,
                                                   vr::VRTrackedCameraFrameType_MaximumUndistorted};
    uint32_t sizes[3] = {};
    for (int t = 0; t < 3; ++t) {
        uint32_t w = 0, h = 0;
        ce = cam->GetCameraFrameSize(hmd, types[t], &w, &h, &sizes[t]);
        std::printf("[cam] frame %-15s %ux%u, %u bytes (%s)\n", frameTypeName(types[t]), w, h, sizes[t],
                    cam->GetCameraErrorNameFromEnum(ce));
        for (int32_t c = 0; c < (numCams > 0 ? numCams : 1); ++c) {
            vr::HmdVector2_t f{}, cc{};
            if (cam->GetCameraIntrinsics(hmd, c, types[t], &f, &cc) == vr::VRTrackedCameraError_None)
                std::printf("      cam%d focal=(%.1f, %.1f) center=(%.1f, %.1f)\n", c, f.v[0], f.v[1], cc.v[0],
                            cc.v[1]);
        }
    }

    vr::TrackedCameraHandle_t handle = INVALID_TRACKED_CAMERA_HANDLE;
    ce = cam->AcquireVideoStreamingService(hmd, &handle);
    std::printf("[cam] AcquireVideoStreamingService: %s\n", cam->GetCameraErrorNameFromEnum(ce));
    if (ce != vr::VRTrackedCameraError_None) {
        vr::VR_Shutdown();
        return 2;
    }

    // Stream: poll the distorted type at ~500 Hz, count distinct sequences.
    std::vector<uint8_t> buf(sizes[0] ? sizes[0] : 1);
    uint32_t lastSeq = UINT32_MAX, frames = 0, polls = 0;
    double fetchMs = 0.0;
    uint64_t firstExposure = 0, lastExposure = 0;
    const auto start = Clock::now();
    vr::EVRTrackedCameraError lastErr = vr::VRTrackedCameraError_None;
    while (Clock::now() - start < std::chrono::seconds(seconds)) {
        vr::CameraVideoStreamFrameHeader_t hdr{};
        ce = cam->GetVideoStreamFrameBuffer(handle, types[0], nullptr, 0, &hdr, sizeof(hdr));
        ++polls;
        if (ce == vr::VRTrackedCameraError_None && hdr.nFrameSequence != lastSeq) {
            const auto t0 = Clock::now();
            ce = cam->GetVideoStreamFrameBuffer(handle, types[0], buf.data(), static_cast<uint32_t>(buf.size()),
                                                &hdr, sizeof(hdr));
            fetchMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            if (ce == vr::VRTrackedCameraError_None) {
                if (frames == 0) firstExposure = hdr.ulFrameExposureTime;
                lastExposure = hdr.ulFrameExposureTime;
                lastSeq = hdr.nFrameSequence;
                ++frames;
            }
        }
        if (ce != vr::VRTrackedCameraError_None) lastErr = ce;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const double el = std::chrono::duration<double>(Clock::now() - start).count();
    std::printf("[cam] streamed %.1fs: %u frames = %.1f fps, avg copy %.2f ms, %u polls, last error: %s\n", el,
                frames, frames / el, frames ? fetchMs / frames : 0.0, polls, cam->GetCameraErrorNameFromEnum(lastErr));
    if (frames > 1) std::printf("[cam] exposure ticks first=%llu last=%llu\n",
                                static_cast<unsigned long long>(firstExposure), static_cast<unsigned long long>(lastExposure));

    // One image per frame type.
    for (int t = 0; t < 3; ++t) {
        if (!sizes[t]) continue;
        std::vector<uint8_t> img(sizes[t]);
        vr::CameraVideoStreamFrameHeader_t hdr{};
        ce = cam->GetVideoStreamFrameBuffer(handle, types[t], img.data(), sizes[t], &hdr, sizeof(hdr));
        if (ce != vr::VRTrackedCameraError_None) {
            std::printf("[cam] snapshot %s: %s\n", frameTypeName(types[t]), cam->GetCameraErrorNameFromEnum(ce));
            continue;
        }
        const std::string path = out + "/handpeek-cam-" + frameTypeName(types[t]) + ".ppm";
        const bool ok = savePpm(path, img.data(), hdr.nWidth, hdr.nHeight, hdr.nBytesPerPixel);
        const auto& p = hdr.trackedDevicePose;
        std::printf("[cam] snapshot %s: %ux%u bpp=%u seq=%u poseValid=%d -> %s%s\n", frameTypeName(types[t]),
                    hdr.nWidth, hdr.nHeight, hdr.nBytesPerPixel, hdr.nFrameSequence, p.bPoseIsValid, path.c_str(),
                    ok ? "" : " (write failed)");
    }

    cam->ReleaseVideoStreamingService(handle);
    vr::VR_Shutdown();
    return 0;
}
