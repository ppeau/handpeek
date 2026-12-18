#include "common/synthetic_hand.h"

namespace fht {
namespace {

void put(HandState& h, Joint j, Vec3 p, float r = 0.010f) {
    h.joints[static_cast<int>(j)].pose.position = p;
    h.joints[static_cast<int>(j)].radius = r;
}

// Bend a finger chain downwards (towards the palm, -Y) by `amount` (0-1), around each joint in turn.
void curl_finger(HandState& h, Joint first, int count, float amount) {
    const float max_angle = 1.4f;  // radians per joint at full curl (about 80 degrees)
    float angle = 0;
    int base = static_cast<int>(first);
    float lens[8] = {};  // bone lengths, measured before anything moves
    for (int k = 1; k < count && k < 8; ++k)
        lens[k] = distance(h.joints[base + k].pose.position, h.joints[base + k - 1].pose.position);
    for (int k = 1; k < count && k < 8; ++k) {
        angle += max_angle * amount;
        Vec3& prev = h.joints[base + k - 1].pose.position;
        float len = lens[k];
        // The chain starts along -Z and rotates about X towards -Y.
        h.joints[base + k].pose.position = prev + Vec3{0, -std::sin(angle) * len, -std::cos(angle) * len};
    }
}

}  // namespace

HandState make_synthetic_hand(Side side, const Pose& hand_pose, SyntheticPose sp, int64_t t) {
    HandState h;
    h.side = side;
    h.tracked = true;
    h.confidence = 1;
    h.timestamp_ns = t;
    // Palm down, fingers forward: a right hand's thumb is on its left (-X), a left hand's on +X.
    const float sx = side == Side::Right ? -1.0f : 1.0f;

    put(h, Joint::Wrist, {0, 0, 0});
    put(h, Joint::Palm, {0, 0, -0.045f});
    struct F { Joint first; float x; float len; };
    const F fingers[4] = {{Joint::IndexMetacarpal, 0.022f, 1.00f},
                          {Joint::MiddleMetacarpal, 0.002f, 1.08f},
                          {Joint::RingMetacarpal, -0.016f, 1.00f},
                          {Joint::LittleMetacarpal, -0.032f, 0.82f}};
    const float seg[5] = {-0.010f, -0.075f, -0.115f, -0.140f, -0.158f};  // metacarpal .. tip (z)
    for (const F& f : fingers) {
        int base = static_cast<int>(f.first);
        for (int k = 0; k < 5; ++k)
            put(h, static_cast<Joint>(base + k), {sx * f.x, 0, seg[k] * (k == 0 ? 1.0f : f.len)},
                k == 4 ? 0.008f : 0.010f);
    }
    put(h, Joint::ThumbMetacarpal, {sx * 0.025f, -0.010f, -0.015f});
    put(h, Joint::ThumbProximal, {sx * 0.045f, -0.015f, -0.040f});
    put(h, Joint::ThumbDistal, {sx * 0.060f, -0.018f, -0.065f});
    put(h, Joint::ThumbTip, {sx * 0.070f, -0.020f, -0.085f}, 0.009f);

    // Curl middle, ring and little fingers; curl the index a little with the pinch.
    curl_finger(h, Joint::MiddleProximal, 4, sp.curl);
    curl_finger(h, Joint::RingProximal, 4, sp.curl);
    curl_finger(h, Joint::LittleProximal, 4, sp.curl);
    curl_finger(h, Joint::IndexProximal, 4, 0.35f * sp.pinch);
    // Thumb tip moves to the index tip; the distal joint follows part of the way.
    Vec3 idx_tip = h.pos(Joint::IndexTip);
    Vec3 thumb_tip = h.pos(Joint::ThumbTip);
    Vec3 thumb_dist = h.pos(Joint::ThumbDistal);
    put(h, Joint::ThumbTip, lerp(thumb_tip, idx_tip, sp.pinch), 0.009f);
    put(h, Joint::ThumbDistal, lerp(thumb_dist, (thumb_dist + idx_tip) * 0.5f, 0.6f * sp.pinch));

    // Orientations: -Z along each bone (towards the next joint), +Y as close to the back of the hand as possible.
    const Vec3 up{0, 1, 0};
    auto orient_chain = [&](Joint first, int count) {
        int base = static_cast<int>(first);
        for (int k = 0; k < count; ++k) {
            int a = base + (k < count - 1 ? k : k - 1);
            Vec3 dir = h.joints[a + 1].pose.position - h.joints[a].pose.position;
            h.joints[base + k].pose.orientation = look_rotation(dir, up);
        }
    };
    orient_chain(Joint::ThumbMetacarpal, 4);
    for (const F& f : fingers) orient_chain(f.first, 5);
    h.joints[static_cast<int>(Joint::Wrist)].pose.orientation = {};
    h.joints[static_cast<int>(Joint::Palm)].pose.orientation = {};

    // Move into place.
    for (auto& j : h.joints) {
        j.pose.position = hand_pose.position + rotate(hand_pose.orientation, j.pose.position);
        j.pose.orientation = hand_pose.orientation * j.pose.orientation;
    }
    return h;
}

}  // namespace fht
