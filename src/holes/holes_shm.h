// Shared between handpeek-holes (writer) and the compositor layer (reader): where the passthrough holes are.
#pragma once
#include <unistd.h>

#include <cstdint>
#include <string>

namespace handpeek {

// Exactly the shader's push constants (tools/holes/gen_holes_spv.py).
struct HolesPush {
    float hand[4][4];  // [eye*2 + k]: centre u, centre v (0..1 of the eye's picture, v down), 1/radius u, 1/radius v
    float params[4];   // x: soft edge starts at this share of the radius; y: hole opacity 0..1
};
static_assert(sizeof(HolesPush) == 80, "push constant size");

constexpr uint32_t kHolesMagic = 0x484f4c31;  // "HOL1"

struct HolesShm {
    uint32_t magic;
    uint32_t seq;        // odd while being written
    int64_t written_ns;  // CLOCK_MONOTONIC
    HolesPush push;
};

inline void holes_off(HolesPush& h) {
    for (auto& e : h.hand) e[0] = -10, e[1] = -10, e[2] = 1, e[3] = 1;
    h.params[0] = 0.7f, h.params[1] = 0, h.params[2] = 0, h.params[3] = 0;
}

inline std::string holes_shm_path() { return "/run/user/" + std::to_string(getuid()) + "/handpeek-holes"; }

// Written by the compositor layer (the other way round): when it last drew the PC stream with handpeek's shader.
// handpeek-holes reads it to tell whether the PC stream is there right now.
constexpr uint32_t kBeatMagic = 0x42454154;  // "BEAT"
struct HolesBeat {
    uint32_t magic;
    uint32_t pad;
    int64_t stream_ns;  // CLOCK_MONOTONIC
};
inline std::string holes_beat_path() { return "/run/user/" + std::to_string(getuid()) + "/handpeek-holes-beat"; }

}  // namespace handpeek
