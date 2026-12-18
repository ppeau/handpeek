// fht_fakehand: sends two synthetic hands to the PC driver, so the driver can be tested without a Frame.
//   fht_fakehand [host] [port] [--mode pinch|dashboard|still] [--seconds N]
// Hands float in front of the headset and follow it (they're sent head-relative).
//   pinch     : both index fingers pinch every 2 s (default)
//   dashboard : left palm turns towards you and pinches (should open the SteamVR dashboard)
//   still     : open hands, no motion
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "common/synthetic_hand.h"
#include "common/udp.h"
#include "output/hand_processor.h"

using namespace fht;

static Quat axis_angle(Vec3 a, float rad) {
    a = normalize(a);
    float s = std::sin(rad * 0.5f);
    return {std::cos(rad * 0.5f), a.x * s, a.y * s, a.z * s};
}

int main(int argc, char** argv) {
    std::string host = "127.0.0.1", mode = "pinch";
    int port = wire::kDefaultPort;
    double seconds = 0;  // 0 = forever
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atof(argv[++i]);
        else if (positional == 0) { host = argv[i]; ++positional; }
        else if (positional == 1) { port = std::atoi(argv[i]); ++positional; }
    }

    UdpSocket sock;
    std::string err;
    if (!sock.connect(host, static_cast<uint16_t>(port), err)) {
        std::fprintf(stderr, "fht_fakehand: %s\n", err.c_str());
        return 1;
    }
    std::printf("fht_fakehand: sending to %s:%d, mode %s. Ctrl+C to stop.\n", host.c_str(), port, mode.c_str());

    Config cfg;  // defaults
    HandProcessor left(Side::Left), right(Side::Right);
    left.configure(cfg);
    right.configure(cfg);
    const Pose head{};  // joints are head-relative

    auto start = std::chrono::steady_clock::now();
    uint32_t seq = 0;
    bool last_sys = false;
    const float pi = 3.14159265f;
    for (;;) {
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (seconds > 0 && t > seconds) break;
        int64_t t_ns = static_cast<int64_t>(t * 1e9);

        // Pinch: closes for about 0.5 s every 2 s.
        float phase = static_cast<float>(std::fmod(t, 2.0));
        float pinch = mode == "still" ? 0.0f : 0.5f - 0.5f * std::cos(2 * pi * std::fmin(phase / 0.8f, 1.0f));
        if (phase > 0.8f) pinch = 0;

        // Palms facing each other: right hand rolled -90 degrees about Z, left +90 (SteamVR's bind pose).
        Pose rp{{0.17f, -0.25f, -0.40f}, axis_angle({0, 0, 1}, -pi / 2)};
        Pose lp{{-0.17f, -0.25f, -0.40f}, axis_angle({0, 0, 1}, pi / 2)};
        SyntheticPose lsp{pinch, 0.1f}, rsp{pinch, 0.1f};
        if (mode == "dashboard") {
            // Left hand up in front of the face, fingers up, palm towards the eyes, pinching every 2 s.
            // (180 degrees about (0, 1, -1): fingers -Z -> +Y, back of the hand +Y -> -Z.)
            lp = {{-0.05f, -0.12f, -0.35f}, axis_angle({0, 1, -1}, pi)};
            rsp.pinch = 0;
        }
        HandState lh = make_synthetic_hand(Side::Left, lp, lsp, t_ns);
        HandState rh = make_synthetic_hand(Side::Right, rp, rsp, t_ns);

        wire::Packet p = make_packet(left.process(lh, head), right.process(rh, head), seq++, t_ns);
        uint8_t buf[kWireBytes];
        sock.send(buf, encode_packet(p, buf));
        bool sys = (p.hands[0].buttons | p.hands[1].buttons) & wire::kSystem;
        if (sys && !last_sys) std::printf("t=%.1fs  SYSTEM button sent (dashboard gesture)\n", t);
        last_sys = sys;
        if (seq % 90 == 0)
            std::printf("t=%.1fs  left buttons=0x%02x pinch=%.2f   right buttons=0x%02x pinch=%.2f\n", t,
                        p.hands[0].buttons, p.hands[0].pinch[0], p.hands[1].buttons, p.hands[1].pinch[0]);
        std::this_thread::sleep_for(std::chrono::microseconds(11111));  // ~90 Hz
    }
    return 0;
}
