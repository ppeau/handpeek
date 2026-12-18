// A procedurally posed hand, for tests and the fake-hand sender (no cameras needed).
#pragma once
#include <cstdint>

#include "fht/hand.h"

namespace fht {

struct SyntheticPose {
    float pinch = 0;     // 0 = open, 1 = thumb and index tips touching
    float curl = 0;      // 0 = flat, 1 = fist (middle, ring, little)
};

// Joints in the hand's own frame (wrist at the origin, fingers along -Z, back of the hand +Y),
// then moved by `hand_pose`. Joint orientations follow OpenXR (-Z along the bone, +Y out of the back).
HandState make_synthetic_hand(Side side, const Pose& hand_pose, SyntheticPose p, int64_t timestamp_ns);

}  // namespace fht
