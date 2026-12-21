// The handpeek panel in the SteamVR dashboard (holes mode): drawn in software, clicked with the laser pointer.
// Every click applies at once (no restart). Look: SteamOS-like dark panel, status chips, a holes switch card and
// tiles with round - / + buttons; smooth shapes and the Inter font (ui_paint.h).
#pragma once
#include <string>
#include <vector>

#include "overlay/settings.h"
#include "ui/ui_paint.h"

namespace handpeek {

enum class HoleAction { None, Toggle, SizeDown, SizeUp, FeatherDown, FeatherUp, InDown, InUp, UpDown, UpUp, DepthDown,
                        DepthUp, OpacityDown, OpacityUp, ShowDown, ShowUp, HoldDown, HoldUp, HandsLeft, HandsBoth, HandsRight, Quit,
                        Autostart, Ghost, Calibrate, PcStart, PcRestart, PcPair, PcSetup };

struct HoleStatus {
    int hands = 0;         // hands seen right now
    bool tracker = false;  // hand packets arriving
    bool compositor = false;  // the PC stream is being drawn right now (with handpeek's shader)
    int link = 1;             // 0 PC stream here, 1 not drawn yet / headset off the head / reconnecting, 2 lost
    bool camera = true;       // SteamVR's camera (Arcturus Camera) is on: the passthrough in the holes needs it
    int calib_lead = 0;       // room calibration starts in this many seconds (0: not waiting)
    int calib_left = 0;       // room calibration running: seconds left (0: not running)
    int calib_show_left = 0;  // second part (hands in view): seconds left (0: not running)
    bool calib_wait = false;  // waiting for the tracker's report
    std::string room_note;    // summary of the last calibration
    bool calibrated = false;  // the room was calibrated once
    int room_spots = 0;       // not-a-hand spots found by the calibration
};

// SteamVR on the PC through vrboot (vrboot_link.h), for the card under Quit.
struct PcCard {
    bool installed = false, setting_up = false;
    std::string state;      // running, stopped, starting, stopping, not_paired, unreachable, ""
    int restart_armed = 0;  // seconds left to confirm Restart (0: not armed)
};

class HolesPanel {
public:
    static constexpr int kW = 1440, kH = 1110;
    std::string version;  // shown at the bottom ("v1.2.0"), from the install's VERSION file

    // The icon in the dashboard's bottom bar, drawn like SteamVR's own (measured on the headset): a grey glyph, no
    // background, and a status square in the lower right corner with a transparent gap around it and a small glyph
    // cut out of it (badge alpha 0: no square).
    static std::vector<uint8_t> icon(int n, Rgba badge) {
        Canvas c(n, n);  // transparent
        const float s = n / 100.0f;
    // Layout measured on SteamVR's own bar icons: the glyph fills a box, the square is half the box and centred
    // on its lower right corner, with a thin transparent gap; glyph box + square are centred in the picture.
        const float k = 1.4f * s;  // glyph box 0..77 (5 lower, to sit as low as SteamVR's), the hand ~73 tall
        hand(c, 38.5f * s + 7 * k, 40.4f * s + 2.2f * k, k, kIconGlyph);
        if (badge.a) {
            Canvas gap(n, n), mark(n, n);
            paint::rrect(gap, 51 * s, 51 * s, 52 * s, 52 * s, 10 * s, kWhite);
            cut(c, gap);
            paint::rrect(c, 54 * s, 54 * s, 46 * s, 46 * s, 7 * s, badge);  // SteamVR's square size on screen
            const float m = 0.58f * s;  // small hand, centred in the square
            hand(mark, 77 * s + 7 * m, 77 * s + 2.2f * m, m, kWhite);
            cut(c, mark);
        }
        return std::vector<uint8_t>(c.data(), c.data() + static_cast<size_t>(n) * n * 4);
    }
    // Make c transparent wherever m is drawn.
    static void cut(Canvas& c, const Canvas& m) {
        uint8_t* p = c.pixels();
        const uint8_t* q = m.data();
        for (size_t i = 0, e = static_cast<size_t>(c.width()) * c.height(); i < e; ++i)
            p[i * 4 + 3] = static_cast<uint8_t>(p[i * 4 + 3] * (255 - q[i * 4 + 3]) / 255);
    }
    static constexpr Rgba kIconGreen{89, 191, 64, 255}, kIconOrange{255, 149, 0, 255}, kIconRed{255, 95, 87, 255}, kIconNone{0, 0, 0, 0},
        kIconGlyph{140, 146, 153, 255};  // Steam's green; SteamVR's glyph grey

    // inward: how far each eye's hole is moved toward the nose (thousandths of the picture);
    // up: how far the holes are moved up (thousandths of the picture).
    // depth: % of the real eye spacing used to place each eye's hole.
    // autostart: "Start with SteamVR" is on.
    const Canvas& draw(const Settings& s, int inward, int up, int depth, const HoleStatus& st, const PcCard& pc,
                       bool autostart) {
        hits_.clear();
        const UiFonts& f = UiFonts::get();
        c_.fill(0, 0, kW, kH, kBg);

        // header
        const float m = 40;
        float base = 92;
        f.bold.draw(c_, m, base, "HANDPEEK", 52, kWhite);

        // status chips
        float x = m;
        const float cy = 120;
        const Rgba red{255, 107, 107, 255}, amber{229, 179, 59, 255}, green{89, 191, 64, 255};
        x = chip(x, cy, "PC link", st.link == 0 ? green : st.link == 1 ? amber : red, st.link == 2 ? red : kText);
        x = chip(x, cy, st.camera ? "Camera" : "Camera off", st.camera ? green : red, st.camera ? kText : red);
        const std::string hands = !st.tracker      ? "Tracker off"
                                  : st.hands == 0 ? "No hands"
                                  : st.hands == 1 ? "1 hand"
                                                  : std::to_string(st.hands) + " hands";
        hand_chip(x, cy, hands, !st.tracker ? red : st.hands ? kText : kMuted);
        // "for Steam Frame" over "by NonameVR", at the right of the status chips, as tall as HANDPEEK's capitals
        {
            const float tall = f.bold.cap_height(52), per = f.regular.cap_height(100) / 100;
            const float size = tall / (2.5f * per), cap = per * size;
            const float top = cy + (56 - tall) / 2;
            const std::string l1 = "for Steam Frame", l2 = "by NonameVR";
            f.regular.draw(c_, kW - m - f.regular.width(l1, size), top + cap, l1, size, kAccent);
            f.regular.draw(c_, kW - m - f.regular.width(l2, size), top + tall, l2, size, kMuted);
        }

        // holes switch card, with which hands get a hole
        const float cardy = 200, toph = 120, cardh = 120;
        paint::rrect(c_, m, cardy, kW - 2 * m, cardh, 20, kCard);
        hand_icon(m + 62, cardy + toph / 2, 1.0f, kAccent);
        f.bold.draw(c_, m + 120, cardy + toph / 2 + f.bold.cap_height(38) / 2, s.enabled ? "Holes on" : "Holes off",
                    38, kWhite);
        toggle(kW - m - 28 - 104, cardy + (toph - 58) / 2, s.enabled);
        hits_.push_back({static_cast<int>(m), static_cast<int>(cardy), static_cast<int>(kW - 2 * m),
                         static_cast<int>(toph), HoleAction::Toggle});
        segmented(m + 360, cardy + (toph - 70) / 2, kW - 2 * m - 360 - 28 - 104 - 40, 70, s.hands_mode);

        // tiles
        const float ty = cardy + cardh + 16, th = 150, gap = 16, tw = (kW - 2 * m - 3 * gap) / 4;
        auto col = [&](int i) { return m + i * (tw + gap); };
        tile(col(0), ty, tw, th, "SIZE", std::to_string(s.diameter_cm), "cm", HoleAction::SizeDown, HoleAction::SizeUp);
        tile(col(1), ty, tw, th, "EDGE FADE", std::to_string(s.feather_pct), "%", HoleAction::FeatherDown,
             HoleAction::FeatherUp);
        tile(col(2), ty, tw, th, "INWARD", std::to_string(inward), "", HoleAction::InDown, HoleAction::InUp);
        tile(col(3), ty, tw, th, "HEIGHT", std::to_string(up), "", HoleAction::UpDown, HoleAction::UpUp);
        tile(col(0), ty + (th + gap), tw, th, "DEPTH", std::to_string(depth), "%", HoleAction::DepthDown,
             HoleAction::DepthUp);
        tile(col(1), ty + (th + gap), tw, th, "OPACITY", std::to_string(s.opacity_pct), "%", HoleAction::OpacityDown,
             HoleAction::OpacityUp);
        tile(col(2), ty + (th + gap), tw, th, "SHOW AFTER", std::to_string(s.show_after_ms), "ms",
             HoleAction::ShowDown, HoleAction::ShowUp);
        {
            std::string hv, hu = "s";
            if (s.hold_ms >= kHoldAlways) hv = "Always", hu = "";
            else {
                char b[16];
                std::snprintf(b, sizeof b, s.hold_ms % 1000 ? "%.1f" : "%.0f", s.hold_ms / 1000.0);
                hv = b;
            }
            tile(col(3), ty + (th + gap), tw, th, "HOLD WHEN LOST", hv, hu, HoleAction::HoldDown, HoleAction::HoldUp);
        }

        // (no Quit button: "Close" in Handpeek's menu in the dashboard's bar quits it)
        // "Start with SteamVR": off unless the user turns it on
        const float ay = ty + 2 * (th + gap), ah = 84, hw = (kW - 2 * m - gap) / 2, gx = m + hw + gap;
        paint::rrect(c_, m, ay, hw, ah, 20, kCard);
        f.bold.draw(c_, m + 32, ay + ah / 2 + f.bold.cap_height(30) / 2, "Start with SteamVR", 30, kWhite);
        toggle(m + hw - 28 - 104, ay + (ah - 58) / 2, autostart);
        hits_.push_back({static_cast<int>(m), static_cast<int>(ay), static_cast<int>(hw), static_cast<int>(ah),
                         HoleAction::Autostart});

        // "Glowing hands": a glowing hand over each hand, all the time
        const float gy = ay;
        paint::rrect(c_, gx, gy, hw, ah, 20, kCard);
        f.bold.draw(c_, gx + 32, gy + ah / 2 + f.bold.cap_height(30) / 2, "Glowing hands", 30, kWhite);
        toggle(gx + hw - 28 - 104, gy + (ah - 58) / 2, s.ghost_hands);
        hits_.push_back({static_cast<int>(gx), static_cast<int>(gy), static_cast<int>(hw), static_cast<int>(ah),
                         HoleAction::Ghost});

        const float ry = gy + ah + 16;
        room_card(m, ry, kW - 2 * m, 124, st);

        const float py = ry + 124 + 16;
        pc_card(m, py, kW - 2 * m, 124, pc, st.link == 0);

        if (!version.empty()) {  // small, at the bottom: which version this is
            const std::string v = "Version: " + (version[0] == 'v' ? version.substr(1) : version);
            f.regular.draw(c_, kW - 40 - f.regular.width(v, 22), kH - 30, v, 22, kMuted);  // bottom right
        }

        // what is wrong, if anything (most important first)
        const char* warn = st.link == 2  ? "Not connected to SteamVR on the PC"
                           : !st.camera  ? "Camera off: turn it on in SteamVR settings"
                           : !st.tracker ? "Hand tracker not running"
                                         : nullptr;
        if (warn) f.regular.draw(c_, m, py + 124 + 52, warn, 28, red);
        return c_;
    }

    HoleAction hit(int x, int y) const {
        for (const auto& h : hits_)
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return h.a;
        return HoleAction::None;
    }

private:
    static constexpr Rgba kBg{14, 20, 27, 255}, kCard{31, 35, 41, 255}, kButton{42, 48, 56, 255},
        kText{220, 222, 223, 255}, kMuted{139, 146, 154, 255}, kWhite{255, 255, 255, 255}, kAccent{26, 159, 255, 255},
        kTrack{61, 68, 80, 255}, kIconGrey{142, 142, 147, 255};

    struct Hit {
        int x, y, w, h;
        HoleAction a;
    };

    // Room calibration: 20 s with the hands out of view, looking around, to find what the tracker takes for a hand.
    void room_card(float x, float y, float w, float h, const HoleStatus& st) {
        const UiFonts& f = UiFonts::get();
        const Rgba green{52, 199, 89, 255}, amber{229, 179, 59, 255};
        paint::rrect(c_, x, y, w, h, 20, kCard);
        std::string title = "Room calibration", sub, label = "Calibrate";
        Rgba dot = kMuted, fill = kAccent;
        if (st.calib_lead) {
            title = "Sit as you play, hide your hands";
            sub = "Starting in " + std::to_string(st.calib_lead) + " s (leave this open)", label = "Stop", fill = kButton, dot = amber;
        } else if (st.calib_left) {
            title = "Look around as in a game";
            sub = "Hands hidden: " + std::to_string(st.calib_left) + " s left", label = "Stop", fill = kButton, dot = amber;
        } else if (st.calib_show_left) {
            title = "Show your hands and play";
            sub = "Act as in a game: " + std::to_string(st.calib_show_left) + " s", label = "Stop", fill = kButton, dot = amber;
        } else if (st.calib_wait) {
            title = "Room calibration", sub = "Finishing…", label = "Stop", fill = kButton, dot = amber;
        } else if (st.calibrated) {
            sub = !st.room_note.empty() ? st.room_note
                  : st.room_spots       ? std::to_string(st.room_spots) + (st.room_spots > 1 ? " spots" : " spot") + " that aren't hands"
                                        : "Nothing here looks like a hand";
            label = "Again", dot = green;
        } else {
            sub = "Tunes hand tracking to where you play: 50 s";
        }
        paint::circle(c_, x + 34, y + 46, 9, dot);
        const float bw = 190, bh = 76, bx = x + w - bw - 22, by = y + (h - bh) / 2;
        const float room = bx - (x + 56) - 16;  // texts stop before the button: smaller if they must
        float ts = 29, ss = 24;
        while (ts > 20 && f.bold.width(title, ts) > room) ts -= 1;
        while (ss > 17 && f.regular.width(sub, ss) > room) ss -= 1;
        f.bold.draw(c_, x + 56, y + 56, title, ts, kWhite);
        f.regular.draw(c_, x + 56, y + 98, sub, ss, kMuted);
        paint::rrect(c_, bx, by, bw, bh, bh / 2, fill);
        const float lw = f.bold.width(label, 30);
        f.bold.draw(c_, bx + (bw - lw) / 2, by + bh / 2 + f.bold.cap_height(30) / 2, label, 30, kWhite);
        hits_.push_back({static_cast<int>(bx) - 10, static_cast<int>(by) - 10, static_cast<int>(bw) + 20, static_cast<int>(bh) + 20,
                         HoleAction::Calibrate});
    }

    // SteamVR on the PC: start or restart it from here through vrboot, or set vrboot up.
    void pc_card(float x, float y, float w, float h, const PcCard& pc, bool streaming) {
        const UiFonts& f = UiFonts::get();
        const Rgba green{52, 199, 89, 255}, amber{229, 179, 59, 255}, red{255, 107, 107, 255};
        paint::rrect(c_, x, y, w, h, 20, kCard);
        std::string title, sub, label;
        Rgba fill = kAccent;
        HoleAction a = HoleAction::None;
        if (pc.setting_up) {
            title = "Setting up vrboot…", sub = "Its panel appears in the dashboard";
        } else if (!pc.installed) {
            title = "SteamVR on the PC", sub = "Start or restart it from here with vrboot", label = "Set up", a = HoleAction::PcSetup;
        } else if (pc.state == "running") {
            title = streaming ? "SteamVR on the PC: running" : "SteamVR running, not linked";
            sub = "Restart it if the PC stream doesn't come back";
            label = pc.restart_armed ? "Again (" + std::to_string(pc.restart_armed) + ")" : "Restart";
            fill = pc.restart_armed ? amber : kAccent, a = HoleAction::PcRestart;
        } else if (pc.state == "stopped") {
            title = "SteamVR on the PC: stopped", sub = "Start it from here", label = "Start", fill = green, a = HoleAction::PcStart;
        } else if (pc.state == "starting" || pc.state == "stopping") {
            title = "SteamVR on the PC: " + pc.state + "…", sub = "This takes up to a minute";
        } else if (pc.state == "unreachable") {
            title = "PC not reachable", sub = "Is vrboot running on the PC?";
        } else {
            title = "Pair with your PC", sub = "Get vrboot on the PC: github.com/ppeau/vrboot", label = "Pair", a = HoleAction::PcPair;
        }
        const Rgba dot = pc.state == "running" ? (streaming ? green : amber) : pc.state == "stopped" || pc.state == "unreachable" ? red
                                                                                                                                  : kMuted;
        paint::circle(c_, x + 34, y + 46, 9, pc.installed && !pc.setting_up ? dot : kMuted);
        f.bold.draw(c_, x + 56, y + 56, title, 29, kWhite);
        f.regular.draw(c_, x + 56, y + 98, sub, 24, kMuted);
        if (a == HoleAction::None) return;
        const float bw = 190, bh = 76, bx = x + w - bw - 22, by = y + (h - bh) / 2;
        paint::rrect(c_, bx, by, bw, bh, bh / 2, fill);
        const float lw = f.bold.width(label, 30);
        f.bold.draw(c_, bx + (bw - lw) / 2, by + bh / 2 + f.bold.cap_height(30) / 2, label, 30, kWhite);
        hits_.push_back({static_cast<int>(bx) - 10, static_cast<int>(by) - 10, static_cast<int>(bw) + 20, static_cast<int>(bh) + 20, a});
    }

    // A rounded status chip at (x, y) (top left); returns where the next one goes.
    float chip(float x, float y, const std::string& label, Rgba dot, Rgba text) {
        const UiFonts& f = UiFonts::get();
        const float h = 56, w = 22 + 16 + 12 + f.regular.width(label, 27) + 24;
        paint::rrect(c_, x, y, w, h, h / 2, kCard);
        paint::circle(c_, x + 22 + 8, y + h / 2, 8, dot);
        f.regular.draw(c_, x + 22 + 16 + 12, y + h / 2 + f.regular.cap_height(27) / 2, label, 27, text);
        return x + w + 14;
    }
    void hand_chip(float x, float y, const std::string& label, Rgba text) {
        const UiFonts& f = UiFonts::get();
        const float h = 56, w = 20 + 26 + 12 + f.regular.width(label, 27) + 24;
        paint::rrect(c_, x, y, w, h, h / 2, kCard);
        hand_icon(x + 20 + 13, y + h / 2, 0.46f, text);
        f.regular.draw(c_, x + 20 + 26 + 12, y + h / 2 + f.regular.cap_height(27) / 2, label, 27, text);
    }
    // An open hand (palm and fingers as rounded strokes), centred at (cx, cy); scale 1 is ~56 px tall.
    void hand_icon(float cx, float cy, float k, Rgba col) { hand(c_, cx, cy, k, col); }
    static void hand(Canvas& c, float cx, float cy, float k, Rgba col) {
        const float r = 3.4f * k;
        paint::rrect(c, cx - 14 * k, cy - 2 * k, 28 * k, 26 * k, 10 * k, col);  // palm
        const float fx[4] = {-11, -3.7f, 3.7f, 11}, top[4] = {-19, -25, -23, -16};
        for (int i = 0; i < 4; ++i) paint::capsule(c, cx + fx[i] * k, cy, cx + fx[i] * k, cy + top[i] * k, r, col);
        paint::capsule(c, cx - 13 * k, cy + 12 * k, cx - 24 * k, cy + 1 * k, r, col);  // thumb
    }
    // Left / Both / Right: which hands get a hole (mode: 0 both, 1 left, 2 right).
    void segmented(float x, float y, float w, float h, int mode) {
        const UiFonts& f = UiFonts::get();
        paint::rrect(c_, x, y, w, h, h / 2, kButton);
        const char* label[3] = {"Left hand", "Both hands", "Right hand"};
        const int value[3] = {1, 0, 2};
        const HoleAction act[3] = {HoleAction::HandsLeft, HoleAction::HandsBoth, HoleAction::HandsRight};
        const float sw = w / 3;
        for (int i = 0; i < 3; ++i) {
            const float sx = x + i * sw;
            const bool on = mode == value[i];
            if (on) paint::rrect(c_, sx + 5, y + 5, sw - 10, h - 10, (h - 10) / 2, kAccent);
            const float tw = f.regular.width(label[i], 27);
            f.regular.draw(c_, sx + (sw - tw) / 2, y + h / 2 + f.regular.cap_height(27) / 2, label[i], 27,
                           on ? kWhite : kText);
            hits_.push_back({static_cast<int>(sx), static_cast<int>(y), static_cast<int>(sw), static_cast<int>(h), act[i]});
        }
    }
    void toggle(float x, float y, bool on) {
        const float w = 104, h = 58;
        paint::rrect(c_, x, y, w, h, h / 2, on ? kAccent : kTrack);
        paint::circle(c_, on ? x + w - h / 2 : x + h / 2, y + h / 2, h / 2 - 5, kWhite);
    }
    void round_button(float cx, float cy, bool plus, HoleAction a) {
        const float r = 36;
        paint::circle(c_, cx, cy, r, kButton);
        paint::rrect(c_, cx - 13, cy - 2.5f, 26, 5, 2.5f, kWhite);
        if (plus) paint::rrect(c_, cx - 2.5f, cy - 13, 5, 26, 2.5f, kWhite);
        const int s = 96;  // generous target for the laser
        hits_.push_back({static_cast<int>(cx) - s / 2, static_cast<int>(cy) - s / 2, s, s, a});
    }
    void tile(float x, float y, float w, float h, const std::string& label, const std::string& value,
              const std::string& unit, HoleAction down, HoleAction up) {
        const UiFonts& f = UiFonts::get();
        paint::rrect(c_, x, y, w, h, 20, kCard);
        f.regular.draw(c_, x + 26, y + 46, label, 25, kMuted);
        const float rowy = y + 100;
        round_button(x + 20 + 36, rowy, false, down);
        round_button(x + w - 20 - 36, rowy, true, up);
        // the value between the buttons, smaller when it is a word that would not fit ("Always")
        const float room = w - 2 * (20 + 72 + 12), uw = unit.empty() ? 0 : 6 + f.regular.width(unit, 24);
        float vs = 46;  // the same size in every tile (fits "200 ms"); only a word ("Always") gets smaller
        while (vs > 30 && f.bold.width(value, vs) + uw > room) vs -= 2;
        const float vw = f.bold.width(value, vs);
        const float vx = x + (w - vw - uw) / 2, vb = rowy + f.bold.cap_height(vs) / 2;
        f.bold.draw(c_, vx, vb, value, vs, kWhite);
        if (!unit.empty()) f.regular.draw(c_, vx + vw + 6, vb, unit, 24, kMuted);
    }

    Canvas c_{kW, kH};
    std::vector<Hit> hits_;
};

// What to do during the room calibration, shown big in front of the eyes (an overlay that follows the head), so
// it can't be missed whatever the user looks at. step: 0 get ready, 1 hands hidden, 2 hands in view, 3 finishing,
// 4 done (note: the result).
class CalibGuide {
public:
    static constexpr int kW = 1400, kH = 640;
    const Canvas& draw(int step, int secs_left, float done_share, const std::string& note) {
        const UiFonts& f = UiFonts::get();
        const Rgba bg{14, 20, 27, 238}, card{31, 35, 41, 255}, text{220, 222, 223, 255}, muted{139, 146, 154, 255},
            white{255, 255, 255, 255}, accent{26, 159, 255, 255}, green{52, 199, 89, 255}, track{61, 68, 80, 255};
        c_ = Canvas(kW, kH);
        paint::rrect(c_, 0, 0, kW, kH, 48, bg);
        const char* part = step <= 1 ? "PART 1 OF 2" : step == 2 ? "PART 2 OF 2" : "";
        f.bold.draw(c_, 70, 100, "HANDPEEK  ·  ROOM CALIBRATION", 34, accent);
        if (*part) f.bold.draw(c_, kW - 70 - f.bold.width(part, 34), 100, part, 34, muted);
        std::string title, sub;
        switch (step) {
            case 0: title = "Sit as you play, then hide your hands", sub = "In your seat, rig or desk. Starting in a moment"; break;
            case 1: title = "Keep them hidden, look around", sub = "Turn your head as you do in a game: left, right, down"; break;
            case 2: title = "Show your hands and play", sub = "Act as if you were playing: stick, wheel, mouse, armrests"; break;
            case 3: title = "Finishing…", sub = "Hand tracking restarts: about 3 seconds"; break;
            default: title = "Done", sub = note; break;
        }
        float ts = 78;
        while (ts > 44 && f.bold.width(title, ts) > kW - 140 - (step <= 2 ? 220 : 0)) ts -= 2;
        f.bold.draw(c_, 70, 250, title, ts, step >= 4 ? green : white);
        f.regular.draw(c_, 70, 330, sub, 40, text);
        if (step <= 2) {  // the seconds left, big, on the right
            const std::string n = std::to_string(secs_left);
            f.bold.draw(c_, kW - 70 - f.bold.width(n, 150), 300, n, 150, white);
            paint::rrect(c_, 70, 400, kW - 140, 20, 10, track);
            paint::rrect(c_, 70, 400, std::max(20.0f, (kW - 140) * std::clamp(done_share, 0.0f, 1.0f)), 20, 10, accent);
        }
        paint::rrect(c_, 70, 470, kW - 140, 110, 24, card);
        f.regular.draw(c_, 100, 516, "You don't need to see your room: the tracking cameras see it anyway.", 30, muted);
        f.regular.draw(c_, 100, 558, "To stop: open the dashboard, then Stop in Handpeek's panel.", 30, muted);
        return c_;
    }

private:
    Canvas c_{kW, kH};
};

}  // namespace handpeek
