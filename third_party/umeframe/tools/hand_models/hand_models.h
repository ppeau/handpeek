// The hand models fht_handview can draw, each made by tools/convert_hand_model.py (see that file and each header's
// first line for where it came from and its license).
#pragma once
#include <cstdint>
#include <cstring>

#include "generic_hand.h"
#include "vr_glove.h"
#include "vr_glove_slim.h"

namespace hand_models {

struct Model {
    const char* name;           // hand_model = <name>
    int verts, indices;
    const float* vertex;        // 17 floats a vertex: position, normal, u v, wrist fade, 4 joints, 4 weights
    const uint16_t* index;
    const float (*bind)[3];     // the rig's joints as modeled, OpenXR order
    bool right;                 // modeled as a right hand (the other is mirrored)
    const unsigned char* texture;  // color texture (JPEG), or null
    unsigned texture_bytes;
    const float (*bind_matrix)[16];  // Valve's rig: each bone's frame as modeled (SteamVR bone order), or null
};

#define FHT_MODEL(ns, name, rig) \
    Model { name, ns::kVerts, ns::kIndices, ns::kVertex, ns::kIndex, ns::kBind, ns::kRight, \
            ns::kTextureBytes ? ns::kTexture : nullptr, ns::kTextureBytes, rig }
// Ultraleap's GenericHand (ghost, solid); Valve's glove, as in The Lab and SteamVR's own samples (glove, glove_slim).
inline const Model kModels[] = {
    FHT_MODEL(generic_hand, "generic", nullptr),
    FHT_MODEL(vr_glove, "glove", vr_glove::kBindMatrix),
    FHT_MODEL(vr_glove_slim, "glove_slim", vr_glove_slim::kBindMatrix),
};
#undef FHT_MODEL
constexpr int kCount = sizeof(kModels) / sizeof(kModels[0]);

inline int find(const char* name) {
    for (int i = 0; i < kCount; ++i)
        if (std::strcmp(kModels[i].name, name) == 0) return i;
    return -1;
}

inline int max_verts() {
    int m = 0;
    for (const Model& x : kModels) m = x.verts > m ? x.verts : m;
    return m;
}

}  // namespace hand_models
