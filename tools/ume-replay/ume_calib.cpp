// Prints where the Frame's calibrated cameras sit on the head (UmeFrame's calibration loader).
#include <cstdio>
#include "common/frame_calibration.h"
using namespace fht;
int main(int argc, char** argv) {
    FrameCalibration c;
    std::string e;
    if (argc < 2 || !load_frame_calibration(argv[1], argc > 2 ? argv[2] : "", c, e)) { std::fprintf(stderr, "%s\n", e.c_str()); return 1; }
    for (auto& k : c.cameras) {
        auto p = k.head_from_camera, q = k.cal_from_camera;
        std::printf("%s head %.5f %.5f %.5f q %.6f %.6f %.6f %.6f cal %.5f %.5f %.5f q %.6f %.6f %.6f %.6f\n", k.name.c_str(),
                    p.position.x, p.position.y, p.position.z, p.orientation.w, p.orientation.x, p.orientation.y, p.orientation.z,
                    q.position.x, q.position.y, q.position.z, q.orientation.w, q.orientation.x, q.orientation.y, q.orientation.z);
    }
}
