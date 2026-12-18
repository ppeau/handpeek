// fht_calib_show: prints the tracking cameras from the Frame's factory calibration, placed on the head.
//   fht_calib_show [/persist/xrservice.json] [device config.json]
// Sanity checks: each camera's position (head frame, meters; x right, y up, z back), where its optical axis points,
// and the round trip pixel -> ray -> pixel through the lens model.
#include <cmath>
#include <cstdio>
#include <string>

#include "common/frame_calibration.h"

using namespace fht;

int main(int argc, char** argv) {
    std::string path = argc > 1 ? argv[1] : "/persist/xrservice.json";
    std::string cfg = argc > 2 ? argv[2] : "";
    FrameCalibration cal;
    std::string err;
    if (!load_frame_calibration(path, cfg, cal, err)) {
        std::fprintf(stderr, "fht_calib_show: %s\n", err.c_str());
        return 1;
    }
    std::printf("device %s, head placement from %s\n", cal.device_serial.c_str(), cal.head_source.c_str());
    for (auto& c : cal.cameras) {
        Vec3 p = c.head_from_camera.position;
        Vec3 axis = rotate(c.head_from_camera.orientation, {0, 0, 1});
        // Round trip inside the lens' image circle (corners of the sensor lie outside it and are black).
        double worst = 0;
        double rd_max = c.kb4.distort(85.0 * 3.14159265 / 180.0);
        for (int y = 0; y < c.height; y += c.height / 16)
            for (int x = 0; x < c.width; x += c.width / 16) {
                double mx = (x - c.kb4.cx) / c.kb4.fx, my = (y - c.kb4.cy) / c.kb4.fy;
                if (std::sqrt(mx * mx + my * my) > rd_max) continue;
                Vec3 r = c.kb4.unproject(x, y);
                double u, v;
                if (c.kb4.project(r, u, v)) worst = std::fmax(worst, std::hypot(u - x, v - y));
            }
        std::printf("%-12s %4dx%-4d serial %-14s fx %.1f fy %.1f cx %.1f cy %.1f k %.5f %.5f %.5f %.5f\n",
                    c.name.c_str(), c.width, c.height, c.serial.c_str(), c.kb4.fx, c.kb4.fy, c.kb4.cx, c.kb4.cy,
                    c.kb4.k[0], c.kb4.k[1], c.kb4.k[2], c.kb4.k[3]);
        std::printf("             at (%+.3f %+.3f %+.3f) m, looking (%+.2f %+.2f %+.2f), lens round trip (within 85 deg) %.6f px\n",
                    p.x, p.y, p.z, axis.x, axis.y, axis.z, worst);
    }
    return 0;
}
