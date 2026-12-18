// The handpeek panel in the SteamVR dashboard (holes mode): drawn in software, clicked with the laser pointer.
// Every click applies at once (no restart).
#pragma once
#include <string>
#include <vector>

#include "overlay/panel.h"

namespace handpeek {

enum class HoleAction { None, Toggle, SizeDown, SizeUp, FeatherDown, FeatherUp, InDown, InUp, UpDown, UpUp, DepthDown,
                        DepthUp, OpacityDown, OpacityUp, ShowDown, ShowUp, Quit };

struct HoleStatus {
    int hands = 0;         // hands seen right now
    bool tracker = false;  // hand packets arriving
    bool compositor = false;  // the PC stream is being drawn right now (with handpeek's shader)
    int link = 1;             // 0 PC stream here, 1 not drawn yet / headset off the head / reconnecting, 2 lost
    bool camera = true;       // SteamVR's camera (Arcturus Camera) is on: the passthrough in the holes needs it
};

class HolesPanel {
public:
    static constexpr int kW = 900, kH = 860;

    // inward: how far each eye's hole is moved toward the nose (thousandths of the picture);
    // up: how far the holes are moved up (thousandths of the picture).
    // depth: % of the real eye spacing used to place each eye's hole.
    const Canvas& draw(const Settings& s, int inward, int up, int depth, const HoleStatus& st) {
        hits_.clear();
        const Rgba bg{24, 27, 33, 255}, fg{235, 238, 242, 255}, dim{150, 158, 170, 255}, accent{64, 170, 255, 255},
            btn{52, 58, 70, 255}, on{40, 170, 90, 255}, off{170, 60, 60, 255};
        c_.fill(0, 0, kW, kH, bg);
        c_.text(36, 28, "HANDPEEK", 6, accent);
        c_.text(kW - 40 - c_.text_width("BY NONAMEVR", 2), 56, "BY NONAMEVR", 2, dim);

        int y = 112;
        const int step = 68;
        toggle_row(y, "HOLES", s.enabled, "ON", "OFF", HoleAction::Toggle, fg, on, off);
        y += step;
        value_row(y, "SIZE", std::to_string(s.diameter_cm) + " CM", HoleAction::SizeDown, HoleAction::SizeUp, fg, btn);
        y += step;
        value_row(y, "EDGE FADE", std::to_string(s.feather_pct) + " %", HoleAction::FeatherDown, HoleAction::FeatherUp,
                  fg, btn);
        y += step;
        value_row(y, "INWARD", std::to_string(inward), HoleAction::InDown, HoleAction::InUp, fg, btn);
        y += step;
        value_row(y, "HEIGHT", std::to_string(up), HoleAction::UpDown, HoleAction::UpUp, fg, btn);
        y += step;
        value_row(y, "DEPTH", std::to_string(depth) + " %", HoleAction::DepthDown, HoleAction::DepthUp, fg, btn);
        y += step;
        value_row(y, "OPACITY", std::to_string(s.opacity_pct) + " %", HoleAction::OpacityDown, HoleAction::OpacityUp, fg, btn);
        y += step;
        value_row(y, "SHOW AFTER", std::to_string(s.show_after_ms) + " MS", HoleAction::ShowDown, HoleAction::ShowUp, fg,
                  btn);
        y += 80;
        button(36, y, 824, 64, "QUIT HANDPEEK", Rgba{150, 45, 45, 255}, fg, HoleAction::Quit);

        std::string line = std::string("HANDS: ") + (st.tracker ? std::to_string(st.hands) : std::string("WAITING")) +
                           "   PC LINK: " + (st.link == 0 ? "OK" : st.link == 1 ? "WAITING" : "NOT CONNECTED");
        c_.text(36, kH - 44, line, 3, dim);
        int wy = kH - 80;  // warnings, upward from the status line
        if (st.link == 2) {
            c_.text(36, wy, "NOT CONNECTED TO STEAMVR ON THE PC", 3, off);
            wy -= 30;
        }
        if (!st.camera) c_.text(36, wy, "CAMERA OFF: TURN IT ON IN STEAMVR SETTINGS", 3, off);
        return c_;
    }

    HoleAction hit(int x, int y) const {
        for (const auto& h : hits_)
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return h.a;
        return HoleAction::None;
    }

private:
    struct Hit {
        int x, y, w, h;
        HoleAction a;
    };
    void button(int x, int y, int w, int h, const std::string& label, Rgba bgc, Rgba fg, HoleAction a) {
        c_.fill(x, y, w, h, bgc);
        c_.frame(x, y, w, h, 2, Rgba{90, 98, 112, 255});
        int s = 4;
        c_.text(x + (w - c_.text_width(label, s)) / 2, y + (h - 7 * s) / 2, label, s, fg);
        hits_.push_back({x, y, w, h, a});
    }
    void value_row(int y, const std::string& label, const std::string& value, HoleAction down, HoleAction up, Rgba fg,
                   Rgba btn) {
        c_.text(36, y + 18, label, 4, fg);
        button(520, y, 80, 64, "-", btn, fg, down);
        c_.text(620 + (150 - c_.text_width(value, 4)) / 2, y + 18, value, 4, fg);
        button(780, y, 80, 64, "+", btn, fg, up);
    }
    void toggle_row(int y, const std::string& label, bool v, const char* yes, const char* no, HoleAction a, Rgba fg,
                    Rgba on, Rgba off) {
        c_.text(36, y + 18, label, 4, fg);
        button(520, y, 340, 64, v ? yes : no, v ? on : off, fg, a);
    }

    Canvas c_{kW, kH};
    std::vector<Hit> hits_;
};

}  // namespace handpeek
