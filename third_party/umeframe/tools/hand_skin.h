// Fits a rigged hand mesh (tools/hand_models/) onto tracked hand joints, on the CPU.
//
// The mesh comes with its rig's joints in the pose it was modeled in ("bind"). Each bone gets a frame, built the same
// way from the bind joints and from the live joints: it starts at the joint, points at the next joint, and its 'up'
// starts as the palm's normal and is carried down each finger (turned by the smallest rotation between each bone's
// direction and the last one's, so a bending finger doesn't twist; a bent finger's bones also line up with its hinge).
// Palm bones are the exception, because rigs place a metacarpal's start differently: the fingers' hang unstretched
// from their knuckle, pointing away from the wrist; the thumb's pivots where the mesh has it (carried with the palm)
// and stretches to the tracked thumb knuckle.
// Each vertex then moves with its bones: live frame x stretch (bone length along it, hand size across) x bind frame
// inverted, mixed by the mesh's skin weights. No rotations are needed from the tracker, only joint positions.
// The other hand is the mesh mirrored.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "fht/math.h"
#include "hand_models/hand_model.h"

namespace hand_skin {

using fht::Vec3;

struct MeshVert {
    float p[3], n[3], uv[2], fade;
};
static_assert(sizeof(MeshVert) == 36, "mesh vertex layout");

// One bone's frame: origin and axes (x across, y up, z along the bone), plus its length.
struct Frame {
    Vec3 o, x, y, z;
    float len = 0;
};

// The next joint along each bone (OpenXR order), -1: none (palm, tips: they use their parent's frame).
inline int child(int j) {
    if (j <= 1) return -1;
    if (j <= 4) return j + 1;  // thumb 2 -> 3 -> 4 -> 5
    if (j == 5) return -1;
    int k = (j - 6) % 5;
    return k == 4 ? -1 : j + 1;
}

// v turned by the smallest rotation that takes unit vector a to unit vector b.
inline Vec3 turn(Vec3 v, Vec3 a, Vec3 b) {
    Vec3 axis = fht::cross(a, b);
    float s = fht::length(axis), c = fht::dot(a, b);
    if (s < 1e-6f) return c > 0 ? v : v - a * (2 * fht::dot(v, a));  // same direction, or (never for a hand) reversed
    Vec3 k = axis * (1 / s);
    return v * c + fht::cross(k, v) * s + k * (fht::dot(k, v) * (1 - c));
}

// Frames for all 26 joints from joint positions (OpenXR order). `thumb_base`: where the thumb's metacarpal pivots.
inline std::array<Frame, 26> frames(const Vec3 J[26], Vec3 thumb_base) {
    std::array<Frame, 26> f{};
    Vec3 fwd = fht::normalize(J[12] - J[1], {0, 1, 0});
    Vec3 across = J[7] - J[22];  // index knuckle -> little knuckle
    Vec3 up = fht::normalize(fht::cross(fwd, across), {0, 0, 1});
    Frame& w = f[1];
    w.o = J[1];
    w.z = fwd;
    w.y = up;
    w.x = fht::cross(w.y, w.z);
    w.len = fht::length(J[12] - J[1]);
    f[0] = w;
    f[0].o = J[0];
    auto chain = [&](std::initializer_list<int> js) {
        Vec3 u = up, z = fwd;
        int last = -1;
        for (int j : js) {
            int c = child(j);
            Frame& b = f[j];
            b.o = J[j];
            if (c < 0) {  // the tip: the last bone's frame, moved to the tip
                b = f[last];
                b.o = J[j];
                continue;
            }
            // Finger palm bones are kept rigid and hung from their knuckle: rigs disagree on where a metacarpal starts
            // (ours: next to the wrist's center, made up; the mesh's: spread across the palm base), so stretching to
            // it bent the palm. The thumb's metacarpal pivots where the mesh has it, carried with the palm, and
            // reaches the tracked thumb knuckle (hanging it from the knuckle swung the thumb's base off the palm).
            const bool palm_bone = j == 6 || j == 11 || j == 16 || j == 21;
            if (palm_bone) {
                b.o = J[c];
                b.z = fht::normalize(J[c] - J[1], fwd);
            } else if (j == 2) {
                b.o = thumb_base;
                b.z = fht::normalize(J[c] - thumb_base, fwd);
            } else {
                b.z = fht::normalize(J[c] - J[j], last >= 0 ? f[last].z : fwd);
            }
            // 'Up' turns with the bone by the smallest rotation from the last bone's direction, so a bending finger
            // keeps its sideways axis (dropping the bone's direction out of the last 'up' spun the frame once a joint
            // bent near 90 degrees: twisted fingers in a fist, Minty 2026-11-26).
            Vec3 y = turn(u, z, b.z);
            y = y - b.z * fht::dot(y, b.z);  // rounding
            b.y = fht::normalize(y, last >= 0 ? f[last].y : up);
            b.x = fht::cross(b.y, b.z);
            b.len = fht::length(J[c] - b.o);
            u = b.y;
            z = b.z;
            last = j;
        }
    };
    chain({2, 3, 4, 5});
    for (int base : {6, 11, 16, 21}) chain({base, base + 1, base + 2, base + 3, base + 4});
    // Carrying 'up' along a finger only knows the bone directions, so a finger whose palm bone fans out sideways (the
    // little finger's does) twists a little as it curls. The finger's own bend says which way it hinges: once it's
    // bent enough to tell, each bone's sideways axis is turned onto that hinge (up to ~15 degrees on UmeTrack's
    // poses). Not the thumb: its hinge lies ~90 degrees from the palm's, so turning onto it as it bent rolled the
    // thumb a quarter turn against its base and creased the web (Minty, 2026-11-26).
    auto hinge = [&](int a, int b, int c, std::initializer_list<int> bones) {
        Vec3 n = fht::cross(f[a].z, f[b].z) + fht::cross(f[b].z, f[c].z);
        float amount = std::clamp((fht::length(n) - 0.1f) / 0.3f, 0.0f, 1.0f);  // ~6 degrees of bend: none; ~23: all
        if (amount <= 0) return;
        if (fht::dot(n, f[b].x) < 0) n = -n;  // bent backwards: the same hinge
        n = fht::normalize(n);
        for (int j : bones) {
            Frame& bf = f[j];
            Vec3 x = bf.x * (1 - amount) + n * amount;
            x = fht::normalize(x - bf.z * fht::dot(x, bf.z), bf.x);
            bf.x = x;
            bf.y = fht::cross(bf.z, bf.x);
        }
    };
    for (int base : {6, 11, 16, 21}) hinge(base + 1, base + 2, base + 3, {base + 1, base + 2, base + 3, base + 4});
    return f;
}

// p' = o + A (p - ob): the bone's live frame x stretch x its bind frame inverted. N: the same for normals.
struct Xform {
    Vec3 ob, o;
    float A[3][3], N[3][3];
};

inline float comp(Vec3 v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }

inline Xform xform(const Frame& b, const Frame& l, float across, float along) {
    Xform t;
    t.ob = b.o;
    t.o = l.o;
    const Vec3 bx[3] = {b.x, b.y, b.z}, lx[3] = {l.x, l.y, l.z};
    const float s[3] = {across, across, along};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            float a = 0, n = 0;
            for (int k = 0; k < 3; ++k) {
                float lk = comp(lx[k], r), bk = comp(bx[k], c);
                a += lk * s[k] * bk;
                n += lk / s[k] * bk;
            }
            t.A[r][c] = a;
            t.N[r][c] = n;
        }
    return t;
}

inline Vec3 mul(const float M[3][3], Vec3 v) {
    return {M[0][0] * v.x + M[0][1] * v.y + M[0][2] * v.z, M[1][0] * v.x + M[1][1] * v.y + M[1][2] * v.z,
            M[2][0] * v.x + M[2][1] * v.y + M[2][2] * v.z};
}

// The mesh for one side, in the bind pose.
struct Mesh {
    std::vector<float> gpu;  // the model's vertices for this side (17 floats each, as hand_models::Loaded)
    std::vector<MeshVert> bind;
    std::vector<std::array<int, 4>> joint;
    std::vector<std::array<float, 4>> weight;
    Vec3 J[26];
    std::array<Frame, 26> f;
    Vec3 thumb_base;  // the thumb's pivot in the hand's frame (wrist frame axes), meters
    // Valve's rig: each bone's frame as modeled, inverted, for this side (column-major).
    bool rig = false;
    std::array<std::array<float, 16>, 26> bind_inv{};
};

// `model` as a right or left hand (mirrored if it was modeled as the other).
inline Mesh load(const hand_models::Loaded& model, bool right) {
    Mesh m;
    const float sx = right != model.right ? -1.0f : 1.0f;
    const int nv = model.verts();
    m.gpu = model.vertex;
    m.bind.resize(nv);
    m.joint.resize(nv);
    m.weight.resize(nv);
    for (int v = 0; v < nv; ++v) {
        float* g = m.gpu.data() + v * 17;
        g[0] *= sx;
        g[3] *= sx;
        const float* s = model.vertex.data() + v * 17;
        m.bind[v] = {{s[0] * sx, s[1], s[2]}, {s[3] * sx, s[4], s[5]}, {s[6], s[7]}, s[8]};
        for (int k = 0; k < 4; ++k) {
            m.joint[v][k] = static_cast<int>(s[9 + k]);
            m.weight[v][k] = s[13 + k];
        }
    }
    for (int j = 0; j < 26; ++j) m.J[j] = {model.bind[j][0] * sx, model.bind[j][1], model.bind[j][2]};
    m.f = frames(m.J, m.J[2]);
    if (model.rig) {
        // The other hand's bones: mirrored across x, and (SteamVR's convention, as Valve's own left glove is rigged)
        // each finger and thumb bone half-turned about its length; the root and wrist only mirrored.
        m.rig = true;
        for (int j = 1; j < 26; ++j) {
            float b[16];
            std::memcpy(b, model.bind_matrix[j], sizeof(b));
            if (sx < 0) {
                for (int c = 0; c < 4; ++c)
                    for (int r = 0; r < 4; ++r) {
                        float sgn = ((r == 0) != (c == 0)) ? -1.0f : 1.0f;  // S B S
                        if (j >= 2 && (c == 1 || c == 2) && c < 3) sgn = -sgn;  // x F (columns y, z)
                        b[c * 4 + r] *= sgn;
                    }
            }
            hand_models::glb_detail::inverse_affine(b, m.bind_inv[j].data());
        }
        m.bind_inv[0] = m.bind_inv[1];
    }
    const Frame& w = m.f[1];
    Vec3 d = m.J[2] - w.o;
    m.thumb_base = {fht::dot(d, w.x), fht::dot(d, w.y), fht::dot(d, w.z)};
    return m;
}

// Each joint's transform taking the mesh as modeled onto `live` (26 joints, OpenXR order).
// palm_lift (m, at the model's size; hand_model_palm_mm): the four finger knuckles are taken this far up their
// fingers before fitting, so the palm and its webbing sit higher and the first finger bones are that much shorter
// (fingertips unchanged). The tracked knuckle is the joint's center, deep in the hand; a model's webbing can start
// lower on its fingers than a real hand's (Minty: GenericHand's looked short with the fingers lined up).
// finger_width (hand_model_finger_width / 100): the fingers' and thumb's thickness against the palm's.
inline std::array<Xform, 26> bones(const Mesh& m, const Vec3 live[26], float palm_lift = 0, float finger_width = 1) {
    std::array<Frame, 26> lf = frames(live, live[2]);
    // Thickness follows the hand's size (wrist to middle knuckle); each bone's length its own.
    const float k = std::clamp(lf[1].len / std::max(m.f[1].len, 1e-4f), 0.7f, 1.4f);
    const Frame& w = lf[1];
    const Vec3 thumb = w.o + (w.x * m.thumb_base.x + w.y * m.thumb_base.y + w.z * m.thumb_base.z) * k;
    Vec3 lifted[26];
    const Vec3* fit = live;
    if (palm_lift > 0) {
        std::copy(live, live + 26, lifted);
        for (int j : {7, 12, 17, 22}) {  // index .. little: proximal joint (knuckle), towards the next joint
            Vec3 d = live[j + 1] - live[j];
            float len = fht::length(d);
            if (len > 1e-4f) lifted[j] = live[j] + d * (std::min(palm_lift * k, 0.4f * len) / len);
        }
        fit = lifted;
    }
    lf = frames(fit, thumb);
    std::array<Xform, 26> t;
    for (int j = 0; j < 26; ++j) {
        float along = k;
        const bool rigid = j <= 1 || j == 6 || j == 11 || j == 16 || j == 21;  // wrist, palm bones: the hand's size
        if (child(j) >= 0 && !rigid && m.f[j].len > 1e-4f)
            along = std::clamp(lf[j].len / m.f[j].len, j == 2 ? 0.7f : 0.5f, j == 2 ? 1.5f : 2.0f);
        const bool finger = !rigid && j != 2;  // thumb past its metacarpal, and the fingers
        t[j] = xform(m.f[j], lf[j], finger ? k * finger_width : k, along);
    }
    return t;
}

// The same, as 4x4 matrices for the GPU (column-major): 26 for positions, then 26 for normals.
inline void bone_matrices(const std::array<Xform, 26>& t, float out[52][16]) {
    for (int j = 0; j < 26; ++j) {
        const Xform& x = t[j];
        Vec3 off = x.o - mul(x.A, x.ob);  // p' = A p + (o - A ob)
        float* M = out[j];
        float* N = out[26 + j];
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) {
                M[c * 4 + r] = c < 3 ? (r < 3 ? x.A[r][c] : 0.0f) : (r == 0 ? off.x : r == 1 ? off.y : r == 2 ? off.z : 1.0f);
                N[c * 4 + r] = c < 3 && r < 3 ? x.N[r][c] : (c == r ? 1.0f : 0.0f);
            }
    }
}

// Valve's rig following SteamVR's skeleton as games draw it: each bone's matrix = its pose (as SteamVR has it, room
// space) x its frame as modeled, inverted. No stretching: the mesh keeps its own proportions, as in games.
// `bones[j]`: SteamVR bone j's pose, j = 1-25 (0 unused). Matrices for the GPU as bone_matrices().
inline void rig_matrices(const Mesh& m, const fht::Pose bones[26], float out[52][16]) {
    for (int j = 0; j < 26; ++j) {
        const fht::Pose& p = bones[j < 1 ? 1 : j];
        Vec3 ax[3] = {fht::rotate(p.orientation, {1, 0, 0}), fht::rotate(p.orientation, {0, 1, 0}),
                      fht::rotate(p.orientation, {0, 0, 1})};
        float W[16] = {ax[0].x, ax[0].y, ax[0].z, 0, ax[1].x, ax[1].y, ax[1].z, 0, ax[2].x, ax[2].y, ax[2].z, 0,
                       p.position.x, p.position.y, p.position.z, 1};
        const float* B = m.bind_inv[j < 1 ? 1 : j].data();
        float* M = out[j];
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) {
                float v = 0;
                for (int k = 0; k < 4; ++k) v += W[k * 4 + r] * B[c * 4 + k];
                M[c * 4 + r] = v;
            }
        // Normals: the inverse transpose of M's 3x3.
        float inv[16];
        hand_models::glb_detail::inverse_affine(M, inv);
        float* N = out[26 + j];
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) N[c * 4 + r] = c < 3 && r < 3 ? inv[r * 4 + c] : (c == r ? 1.0f : 0.0f);
    }
}

// The mesh fitted to `live` (26 joints, OpenXR order) into `out` (resized to the vertex count), on the CPU.
inline void skin(const Mesh& m, const Vec3 live[26], std::vector<MeshVert>& out, float palm_lift = 0,
                 float finger_width = 1) {
    const std::array<Xform, 26> t = bones(m, live, palm_lift, finger_width);
    out.resize(m.bind.size());
    for (size_t v = 0; v < m.bind.size(); ++v) {
        const MeshVert& b = m.bind[v];
        Vec3 p{b.p[0], b.p[1], b.p[2]}, n{b.n[0], b.n[1], b.n[2]};
        Vec3 sp{}, sn{};
        for (int i = 0; i < 4; ++i) {
            float w = m.weight[v][i];
            if (w <= 0) continue;
            const Xform& x = t[m.joint[v][i]];
            sp = sp + (x.o + mul(x.A, p - x.ob)) * w;
            sn = sn + mul(x.N, n) * w;
        }
        sn = fht::normalize(sn, n);
        out[v] = {{sp.x, sp.y, sp.z}, {sn.x, sn.y, sn.z}, {b.uv[0], b.uv[1]}, b.fade};
    }
}

}  // namespace hand_skin
