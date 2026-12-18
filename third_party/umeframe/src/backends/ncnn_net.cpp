#include "backends/ncnn_net.h"

#include <cstring>
#include <fstream>

#ifdef FHT_WITH_NCNN
#include <ncnn/net.h>
#endif

namespace fht {

#ifdef FHT_WITH_NCNN
struct NcnnNet::Impl {
    ncnn::Net net;
    int in = -1;
    std::vector<int> outs;  // blob indices of out0, out1, ...
};

NcnnNet::NcnnNet() : impl_(std::make_unique<Impl>()) {}
NcnnNet::~NcnnNet() = default;

bool NcnnNet::load(const std::string& files, int threads, std::string& error) {
    impl_ = std::make_unique<Impl>();
    if (!std::ifstream(files + ".ncnn.param") || !std::ifstream(files + ".ncnn.bin")) {
        error = files + ".ncnn.param/.bin not found";
        return false;
    }
    ncnn::Option& o = impl_->net.opt;
    o.num_threads = std::max(1, threads);
    o.lightmode = true;
    o.use_vulkan_compute = false;
    o.use_fp16_packed = o.use_fp16_storage = o.use_fp16_arithmetic = true;  // ncnn's default on ARM
    o.use_bf16_storage = false;
    if (impl_->net.load_param((files + ".ncnn.param").c_str()) != 0 ||
        impl_->net.load_model((files + ".ncnn.bin").c_str()) != 0) {
        error = files + ".ncnn.param/.bin didn't load";
        impl_ = std::make_unique<Impl>();
        return false;
    }
    // Inputs and outputs by name, as tools/mediapipe/convert_ncnn.py leaves them: in0; out0, out1, ...
    const std::vector<const char*>& names = impl_->net.output_names();
    for (int k = 0;; ++k) {
        std::string want = "out" + std::to_string(k);
        int found = -1;
        for (size_t i = 0; i < names.size(); ++i)
            if (want == names[i]) found = impl_->net.output_indexes()[i];
        if (found < 0) break;
        impl_->outs.push_back(found);
    }
    const std::vector<const char*>& in_names = impl_->net.input_names();
    for (size_t i = 0; i < in_names.size(); ++i)
        if (std::strcmp(in_names[i], "in0") == 0) impl_->in = impl_->net.input_indexes()[i];
    if (impl_->in < 0 || impl_->outs.empty()) {
        error = files + ".ncnn.param: no in0 / out0";
        impl_ = std::make_unique<Impl>();
        return false;
    }
    return true;
}

bool NcnnNet::loaded() const { return impl_ && impl_->in >= 0; }

bool NcnnNet::run(const Tensor& input, std::vector<Tensor*>& outputs, std::string& error) {
    if (!loaded() || input.shape.size() != 4 || input.shape[0] != 1 || outputs.size() > impl_->outs.size()) {
        error = "ncnn: not loaded, or input/outputs don't fit";
        return false;
    }
    const int h = static_cast<int>(input.shape[1]), w = static_cast<int>(input.shape[2]), c = static_cast<int>(input.shape[3]);
    if (input.data.size() != static_cast<size_t>(h) * w * c) {
        error = "ncnn: input size doesn't match its shape";
        return false;
    }
    // NHWC as ncnn's (w = C, h = W, c = H): the converted network starts by turning it into NCHW, as the ONNX
    // one does. Each ncnn channel (one image row) must start where the row does: rows of 3 x 192 or 3 x 224 floats
    // are multiples of 16 bytes, so ncnn reads the image in place.
    if ((static_cast<size_t>(c) * w * sizeof(float)) % 16 != 0) {
        error = "ncnn: image rows not 16-byte multiples";
        return false;
    }
    ncnn::Mat in(c, w, h, const_cast<float*>(input.data.data()));
    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input(impl_->in, in) != 0) {
        error = "ncnn: input rejected";
        return false;
    }
    for (size_t k = 0; k < outputs.size(); ++k) {
        ncnn::Mat m;
        if (ex.extract(impl_->outs[k], m) != 0 || m.empty()) {
            error = "ncnn: output " + std::to_string(k) + " failed";
            return false;
        }
        if (m.elembits() != 32) {  // ncnn hands back fp32 outputs; anything else is a surprise
            ncnn::Mat f;
            ncnn::cast_float16_to_float32(m, f);
            m = f;
        }
        const size_t per = static_cast<size_t>(m.w) * m.h * m.d;
        Tensor& t = *outputs[k];
        t.data.resize(per * m.c);
        for (int ch = 0; ch < m.c; ++ch)
            std::memcpy(t.data.data() + ch * per, m.channel(ch).data, per * sizeof(float));
        t.shape = {static_cast<int64_t>(t.data.size())};
    }
    return true;
}
#else
struct NcnnNet::Impl {};
NcnnNet::NcnnNet() = default;
NcnnNet::~NcnnNet() = default;
bool NcnnNet::load(const std::string&, int, std::string& error) {
    error = "the tracker was built without ncnn";
    return false;
}
bool NcnnNet::loaded() const { return false; }
bool NcnnNet::run(const Tensor&, std::vector<Tensor*>&, std::string& error) {
    error = "the tracker was built without ncnn";
    return false;
}
#endif

}  // namespace fht
