// A whole network in ncnn: MediaPipe's palm detector and hand landmarker (mediapipe_engine = ncnn, the default).
// The .ncnn.param / .bin files are converted from MediaPipe's ONNX models by tools/mediapipe/convert_ncnn.py and
// ship next to them in third_party/mediapipe (Apache-2.0). Their outputs match ONNX Runtime's: within 0.002 px with
// 32-bit weights; the shipped 16-bit ones are within ~1 px of the 192 px detector image and 0.15 px of the 224 px
// landmark crop, about what ncnn's 16-bit arithmetic on the Frame gives anyway.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "backends/ort_session.h"

namespace fht {

class NcnnNet {
public:
    NcnnNet();
    ~NcnnNet();
    // `files`: path without ".ncnn.param" / ".ncnn.bin". False (with `error`) if it isn't there or the tracker was
    // built without ncnn.
    bool load(const std::string& files, int threads, std::string& error);
    bool loaded() const;
    // `input`: one image {1, H, W, C} (NHWC, as the ONNX model takes it). The network's outputs out0, out1, ... go
    // into `outputs` in that order, flattened (the same order as the ONNX model's outputs). Several threads may run
    // at once.
    bool run(const Tensor& input, std::vector<Tensor*>& outputs, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fht
