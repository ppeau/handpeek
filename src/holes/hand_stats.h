// Measurements of one "run" of a tracked hand (from the tracker finding it to losing it), logged to tell false
// finds (a tissue, a mug...) from real hands with rules that hold for everyone. Also gives the filter its online
// values (presence(), jitter()); the decision itself is in holes_main.cpp.
//
// Facts about the tracker (UmeFrame, UmeTrack backend) these rely on:
// - `confidence` is the last result of its "is this still a hand?" check, run every 4 frames (8 when it is sure),
//   starting at 1 before the first check, quantised to 1/255.
// - The hand is skinned from joint angles on one fixed skeleton: bone lengths carry no information; angles, motion
//   and the check do.
// - No smoothing: joint jitter reaches us raw.
#pragma once
#include <openvr.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "fht/protocol.h"

namespace handpeek {

struct HsV {
    float x = 0, y = 0, z = 0;
};
inline HsV operator-(HsV a, HsV b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline HsV operator+(HsV a, HsV b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline HsV operator*(HsV a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(HsV a, HsV b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline HsV cross(HsV a, HsV b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(HsV a) { return std::sqrt(dot(a, a)); }

// q = (w, x, y, z) rotates v.
inline HsV qrot(float w, HsV q, HsV v) {
    HsV t = cross(q, v) * 2.0f;
    return v + t * w + cross(q, t);
}
inline HsV m_apply(const vr::HmdMatrix34_t& m, HsV p) {
    return {m.m[0][0] * p.x + m.m[0][1] * p.y + m.m[0][2] * p.z + m.m[0][3],
            m.m[1][0] * p.x + m.m[1][1] * p.y + m.m[1][2] * p.z + m.m[1][3],
            m.m[2][0] * p.x + m.m[2][1] * p.y + m.m[2][2] * p.z + m.m[2][3]};
}
inline HsV m_inv_apply(const vr::HmdMatrix34_t& m, HsV p) {
    float dx = p.x - m.m[0][3], dy = p.y - m.m[1][3], dz = p.z - m.m[2][3];
    return {m.m[0][0] * dx + m.m[1][0] * dy + m.m[2][0] * dz, m.m[0][1] * dx + m.m[1][1] * dy + m.m[2][1] * dz,
            m.m[0][2] * dx + m.m[1][2] * dy + m.m[2][2] * dz};
}
inline HsV m_inv_rot(const vr::HmdMatrix34_t& m, HsV d) {
    return {m.m[0][0] * d.x + m.m[1][0] * d.y + m.m[2][0] * d.z, m.m[0][1] * d.x + m.m[1][1] * d.y + m.m[2][1] * d.z,
            m.m[0][2] * d.x + m.m[1][2] * d.y + m.m[2][2] * d.z};
}
// Angle (rad) between the rotations of two head poses.
inline float rot_angle(const vr::HmdMatrix34_t& a, const vr::HmdMatrix34_t& b) {
    float tr = 0;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) tr += a.m[k][i] * b.m[k][i];
    return std::acos(std::clamp((tr - 1.0f) * 0.5f, -1.0f, 1.0f));
}

// Where each side's last run ended (world), to see whether new runs are born where a hand was or where clutter is.
struct SpotMemory {
    bool have[2] = {false, false};
    HsV pos[2];
    int64_t ns[2] = {0, 0};
};

class RunStats {
public:
    void start(int side, int64_t now, const SpotMemory& spots) {
        *this = RunStats{};
        side_ = side, start_ns_ = now;
        spots_ = spots;
    }

    // One packet of this hand. head: the head pose (valid); room: joints are in room space, else head-relative.
    void add(const fht::wire::Hand& h, bool room, const vr::HmdMatrix34_t& head, int64_t now) {
        const auto& J = h.joints;
        auto P = [&](int i) { return HsV{J[i].pose.px, J[i].pose.py, J[i].pose.pz}; };
        const HsV palm = P(0);
        const HsV pw = room ? palm : m_apply(head, palm);   // world
        const HsV ph = room ? m_inv_apply(head, palm) : palm;  // head frame
        const float dist = len(ph);
        const float dt = n_ ? std::min(0.2f, (now - last_ns_) * 1e-9f) : 0.0f;
        const float age = (now - start_ns_) * 1e-9f;

        // head rotation speed since the last packet
        float head_dps = 0;
        if (n_ && dt > 0) head_dps = rot_angle(last_head_, head) * 57.2958f / dt;
        if (n_) head_rot_deg_ += rot_angle(last_head_, head) * 57.2958f;
        last_head_ = head;

        // presence
        const float c = h.confidence;
        if (!n_) first_conf_ = c;
        if (n_ && c != last_conf_) {
            ++conf_changes_;
            if (first_change_ms_ < 0) first_change_ms_ = static_cast<int>((now - start_ns_) / 1000000);
        }
        last_conf_ = c;
        const bool verified = first_change_ms_ >= 0 || age > 0.4f;
        verified_ = verified;
        if (verified) {
            if (!have_fast_) fast_ = c, have_fast_ = true;
            else fast_ += (c - fast_) * std::min(1.0f, dt / 0.5f);
            if (!have_ema_) ema_ = c, have_ema_ = true;
            else ema_ += (c - ema_) * std::min(1.0f, dt / 1.0f);
            ema_min_ = std::min(ema_min_, ema_);
            ver_t_ += dt;
            if (c < 0.3f) t_lt03_ += dt, cur_low_ += dt, low_max_ = std::max(low_max_, cur_low_);
            else cur_low_ = 0;
            if (c < 0.5f) t_lt05_ += dt;
            if (c >= 0.8f) t_ge08_ += dt;
            push_capped(confs_, c);
        }

        // world palm motion (all packets, and only while the head is nearly still)
        if (!n_) first_w_ = pw, lo_ = hi_ = pw, birth_az_ = std::atan2(ph.x, -ph.z) * 57.2958f,
                 birth_el_ = std::atan2(ph.y, std::sqrt(ph.x * ph.x + ph.z * ph.z)) * 57.2958f, birth_w_ = pw;
        lo_ = {std::min(lo_.x, pw.x), std::min(lo_.y, pw.y), std::min(lo_.z, pw.z)};
        hi_ = {std::max(hi_.x, pw.x), std::max(hi_.y, pw.y), std::max(hi_.z, pw.z)};
        if (n_) {
            const float step = len(pw - last_w_);
            path_ += step;
            if (dt > 0) push_capped(speeds_, step / dt);
            if (head_dps < 30) path_still_ += step, ++n_still_;
        }
        last_w_ = pw;
        const HsV rel = pw - first_w_;  // about the first position: keeps float precision
        sum_w_ = sum_w_ + rel, sum_w2_ += dot(rel, rel);

        // hand-local fingertips (wrist frame): articulation and jitter
        const auto& wq = J[1].pose;
        const HsV wpos = P(1), qv{-wq.qx, -wq.qy, -wq.qz};  // inverse rotation
        static const int tips[5] = {5, 10, 15, 20, 25};
        float jit = 0;
        for (int f = 0; f < 5; ++f) {
            const HsV q = qrot(wq.qw, qv, P(tips[f]) - wpos);
            if (!n_) tlo_[f] = thi_[f] = q;
            tlo_[f] = {std::min(tlo_[f].x, q.x), std::min(tlo_[f].y, q.y), std::min(tlo_[f].z, q.z)};
            thi_[f] = {std::max(thi_[f].x, q.x), std::max(thi_[f].y, q.y), std::max(thi_[f].z, q.z)};
            if (n_ >= 2) jit += len(q - q1_[f] * 2.0f + q2_[f]);
            q2_[f] = q1_[f], q1_[f] = q;
        }
        if (n_ >= 2) {
            push_capped(jits_, jit / 5);
            jit_recent_ = jits_.size() == 1 ? jit / 5 : jit_recent_ + (jit / 5 - jit_recent_) * 0.3f;
        }
        for (int k = 0; k < 4; ++k) {  // curl of index..little
            const int b = 6 + 5 * k;
            const HsV a = P(b + 1) - P(b), t = P(b + 4) - P(b + 3);
            const float la = len(a), lt = len(t);
            if (la > 1e-5f && lt > 1e-5f) {
                const float ang = std::acos(std::clamp(dot(a, t) / (la * lt), -1.0f, 1.0f)) * 57.2958f;
                curl_sum_[k] += ang, curl_sq_[k] += ang * ang;
            }
        }
        grip_sum_ += h.grip;

        // palm facing the head: palm normal is the palm joint's -Y axis
        const auto& pq = J[0].pose;
        HsV nrm = qrot(pq.qw, {pq.qx, pq.qy, pq.qz}, {0, -1, 0});
        if (room) nrm = m_inv_rot(head, nrm);
        if (dist > 1e-4f) face_sum_ += dot(nrm, ph * (-1.0f / dist));
        if (!n_) first_nrm_ = nrm;
        rot_max_ = std::max(rot_max_, std::acos(std::clamp(dot(nrm, first_nrm_), -1.0f, 1.0f)) * 57.2958f);

        dmin_ = n_ ? std::min(dmin_, dist) : dist, dmax_ = std::max(dmax_, dist), dsum_ += dist;

        // the palm's last 2 s in the room, for stays_put()
        while (!win_.empty() && now - win_.front().ns > kWinNs) win_.erase(win_.begin());
        win_.push_back({now, pw});
        ++n_, last_ns_ = now;

        // snapshots at the ages an online filter would decide at
        for (int i = 0; i < 2; ++i)
            if (snap_[i].empty() && age >= kSnapAge[i]) snap_[i] = brief(age);
    }

    // The log line, when the run ends. Also records where it ended.
    std::string finish(bool shown, SpotMemory& spots) {
        char b[1400];
        const float ms = (last_ns_ - start_ns_) * 1e-6f;
        const float A = articulation();
        const float J = median(jits_);
        auto frac = [&](float t) { return ver_t_ > 0 ? 100.0f * t / ver_t_ : -1.0f; };
        const HsV mean = sum_w_ * (1.0f / std::max(1, n_));
        const float rms = std::sqrt(std::max(0.0f, sum_w2_ / std::max(1, n_) - dot(mean, mean)));
        std::string spot = "spot: ";
        for (int s = 0; s < 2; ++s) {
            char t[96];
            if (spots_.have[s])
                snprintf(t, sizeof t, "%s %.0f cm %.0f s ago; ", s == side_ ? "same" : "other",
                         100 * len(birth_w_ - spots_.pos[s]), (start_ns_ - spots_.ns[s]) * 1e-9f);
            else
                snprintf(t, sizeof t, "%s none; ", s == side_ ? "same" : "other");
            spot += t;
        }
        snprintf(b, sizeof b,
                 "hand run: %s %.0f ms %s@%d ms | presence: first %.2f change@%d ms changes %d <0.3 %.0f%% <0.5 %.0f%% "
                 ">=0.8 %.0f%% median %.2f lowrun %.0f ms emamin %.2f | world: box %.1f cm path %.1f still-path %.1f "
                 "(%d) net %.1f rms %.1f p95 %.0f cm/s headrot %.0f deg | local: artic %.1f cm jitter %.2f mm ratio "
                 "%.3f curl %.0f/%.0f/%.0f/%.0f sd %.0f/%.0f/%.0f/%.0f grip %.2f | pose: facing %.2f palmrot %.0f "
                 "deg dist %.2f/%.2f/%.2f m born az %.0f el %.0f | %s| at 0.6 s: %s | at 1 s: %s",
                 side_ == 1 ? "right" : "left", ms, shown_ms_ >= 0 ? "SHOWN" : "hidden", shown_ms_, first_conf_, first_change_ms_,
                 conf_changes_, frac(t_lt03_), frac(t_lt05_), frac(t_ge08_), median(confs_), low_max_ * 1000,
                 have_ema_ ? ema_min_ : -1.0f, 100 * len(hi_ - lo_), 100 * path_, 100 * path_still_, n_still_,
                 100 * len(last_w_ - first_w_), 100 * rms, 100 * pct(speeds_, 0.95f), head_rot_deg_, 100 * A,
                 1000 * J, A > 0 ? J / A : 0, cm(0), cm(1), cm(2), cm(3), csd(0), csd(1), csd(2), csd(3),
                 grip_sum_ / std::max(1, n_), face_sum_ / std::max(1, n_), rot_max_, dmin_, dsum_ / std::max(1, n_),
                 dmax_, birth_az_, birth_el_, spot.c_str(), snap_[0].empty() ? "-" : snap_[0].c_str(),
                 snap_[1].empty() ? "-" : snap_[1].c_str());
        if (shown_ms_ >= 0) {  // which rule opened the hole (appended: the fields above keep their places)
            const size_t l = strlen(b);
            snprintf(b + l, sizeof b - l, " | by %s",
                     shown_by_ == 'k' ? "known" : shown_by_ == 's' ? "steady" : "check");
        }
        spots.have[side_] = true, spots.pos[side_] = last_w_, spots.ns[side_] = last_ns_;
        return b;
    }

    // For the filter (online): the tracker's hand check has run at least once (or 0.4 s passed), its smoothed
    // value (time constant 0.5 s), and the recent fingertip jitter in the wrist frame (m).
    bool verified() const { return verified_; }
    float presence() const { return have_fast_ ? fast_ : -1.0f; }
    float jitter() const { return n_ >= 3 ? jit_recent_ : -1.0f; }
    // The tracker's check has really run on this find: its value moved off the 1.0 every find starts with. (Real
    // checks never gave exactly 1.0 for long: real hands 0.94-0.97.) A find the tracker loses and finds again many
    // times a second (a tissue; a real hand at the edge of the cameras' view) stays at 1.0 and proves nothing.
    bool checked() const { return first_change_ms_ >= 0; }
    // The find stays put in the room: the one thing seen to hold for resting hands in every light, when the check
    // scores them like a tissue (recorded 2026-12-18, two rooms).
    // - Never checked (found again and again): the finds of the last 0.6 s fall within 8 cm of each other. Real
    //   hand on an armrest at the edge of the view: 2-7 cm over seconds; tissue: 19-25 cm at 0.6 s.
    // - Checked, followed 2 s without a break: the palm's path over those 2 s is under 24 cm (12 cm/s). The path
    //   of something still is the tracker's own noise: real resting hands 7-10 cm/s, tissue and paper 18-39 cm/s.
    //   The check must not say "surely not a hand" (smoothed >= 0.25: paper and empty space score 0.0), and the
    //   fingers must be steady.
    bool stays_put(int64_t now) const {
        if (win_.size() < 6 || now - start_ns_ < kUncheckedNs) return false;
        if (!checked()) {
            HsV lo = win_.back().p, hi = lo;
            int k = 0;
            for (auto it = win_.rbegin(); it != win_.rend() && now - it->ns <= kUncheckedNs; ++it, ++k) {
                lo = {std::min(lo.x, it->p.x), std::min(lo.y, it->p.y), std::min(lo.z, it->p.z)};
                hi = {std::max(hi.x, it->p.x), std::max(hi.y, it->p.y), std::max(hi.z, it->p.z)};
            }
            return k >= 6 && len(hi - lo) <= kUncheckedBoxM;
        }
        if (!have_fast_ || fast_ < kSteadyFloor || jitter() < 0 || jitter() >= kSteadyJitterM) return false;
        if (now - win_.front().ns < kWinNs - 100000000LL) return false;  // not followed for 2 s yet
        float path = 0;
        for (size_t i = 1; i < win_.size(); ++i) {
            if (win_[i].ns - win_[i - 1].ns > kSteadyGapNs) return false;  // lost in between
            path += len(win_[i].p - win_[i - 1].p);
        }
        return path <= kSteadyPathM;
    }
    // how: 'c' the tracker's check, 'k' known hand found again where it was, 's' stays put.
    void mark_shown(int64_t now, char how = 'c') {
        if (shown_ms_ < 0) shown_ms_ = static_cast<int>((now - start_ns_) / 1000000), shown_by_ = how;
    }

private:
    static constexpr float kSnapAge[2] = {0.6f, 1.0f};
    std::string brief(float age) const {
        char b[160];
        snprintf(b, sizeof b, "verified %d ema %.2f <0.3 %.0f%% still-path %.1f cm box %.1f cm",
                 first_change_ms_ >= 0 || age > 0.4f, have_ema_ ? ema_ : -1.0f,
                 ver_t_ > 0 ? 100 * t_lt03_ / ver_t_ : -1.0f, 100 * path_still_, 100 * len(hi_ - lo_));
        return b;
    }
    float articulation() const {
        float a = 0;
        for (int f = 0; f < 5; ++f) a = std::max(a, len(thi_[f] - tlo_[f]));
        return a;
    }
    float cm(int k) const { return n_ ? curl_sum_[k] / n_ : 0; }
    float csd(int k) const {
        if (!n_) return 0;
        const float m = cm(k);
        return std::sqrt(std::max(0.0f, curl_sq_[k] / n_ - m * m));
    }
    static float median(std::vector<float> v) { return pct(std::move(v), 0.5f); }
    static float pct(std::vector<float> v, float p) {
        if (v.empty()) return -1;
        const size_t i = std::min(v.size() - 1, static_cast<size_t>(p * v.size()));
        std::nth_element(v.begin(), v.begin() + i, v.end());
        return v[i];
    }

    int side_ = 0, n_ = 0, n_still_ = 0;
    int64_t start_ns_ = 0, last_ns_ = 0;
    SpotMemory spots_;
    vr::HmdMatrix34_t last_head_{};
    float head_rot_deg_ = 0;
    float first_conf_ = 1, last_conf_ = 1;
    int first_change_ms_ = -1, conf_changes_ = 0;
    bool have_ema_ = false;
    float ema_ = 1, ema_min_ = 1, ver_t_ = 0, t_lt03_ = 0, t_lt05_ = 0, t_ge08_ = 0, cur_low_ = 0, low_max_ = 0;
    std::vector<float> confs_, speeds_, jits_;
    // A hand resting in view for hours would grow these without end: keep the last 4096 samples (about a minute).
    static void push_capped(std::vector<float>& v, float x) {
        if (v.size() >= 4096) v.erase(v.begin(), v.begin() + 2048);
        v.push_back(x);
    }
    HsV first_w_, last_w_, lo_, hi_, sum_w_, birth_w_;
    float sum_w2_ = 0, path_ = 0, path_still_ = 0, birth_az_ = 0, birth_el_ = 0;
    HsV tlo_[5], thi_[5], q1_[5], q2_[5];
    float curl_sum_[4] = {}, curl_sq_[4] = {}, grip_sum_ = 0;
    HsV first_nrm_;
    float face_sum_ = 0, rot_max_ = 0, dmin_ = 0, dmax_ = 0, dsum_ = 0;
    std::string snap_[2];
    bool verified_ = false, have_fast_ = false;
    float fast_ = 1, jit_recent_ = 0;
    int shown_ms_ = -1;
    char shown_by_ = 0;
    struct WinP {
        int64_t ns;
        HsV p;
    };
    std::vector<WinP> win_;  // palm in the room, last kWinNs
    static constexpr int64_t kWinNs = 2000000000LL, kUncheckedNs = 600000000LL, kSteadyGapNs = 120000000LL;
    static constexpr float kUncheckedBoxM = 0.08f, kSteadyPathM = 0.24f, kSteadyFloor = 0.25f, kSteadyJitterM = 0.005f;
};

}  // namespace handpeek
