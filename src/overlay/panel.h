// The settings panel shown in the SteamVR dashboard: drawn in software into an RGBA buffer (no GPU work of ours),
// clicked with the laser pointer (overlay mouse events).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "font5x7.h"
#include "settings.h"

namespace handpeek {

struct Rgba {
    uint8_t r, g, b, a;
};

class Canvas {
public:
    Canvas(int w, int h) : w_(w), h_(h), px_(static_cast<size_t>(w) * h * 4, 0) {}
    int width() const { return w_; }
    int height() const { return h_; }
    const uint8_t* data() const { return px_.data(); }
    uint8_t* pixels() { return px_.data(); }

    void fill(int x, int y, int w, int h, Rgba c) {
        for (int j = std::max(0, y); j < std::min(h_, y + h); ++j)
            for (int i = std::max(0, x); i < std::min(w_, x + w); ++i) {
                uint8_t* p = &px_[(static_cast<size_t>(j) * w_ + i) * 4];
                p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = c.a;
            }
    }
    void frame(int x, int y, int w, int h, int t, Rgba c) {
        fill(x, y, w, t, c), fill(x, y + h - t, w, t, c), fill(x, y, t, h, c), fill(x + w - t, y, t, h, c);
    }
    // Text in the 5x7 font, `s` pixels per font pixel. UTF-8 accents (e acute...) are drawn without the accent.
    int text_width(const std::string& t, int s) const { return static_cast<int>(glyph_count(t)) * 6 * s - s; }
    void text(int x, int y, const std::string& t, int s, Rgba c) {
        for (size_t k = 0; k < t.size(); ++k) {
            unsigned char ch = static_cast<unsigned char>(t[k]);
            if (ch == 0xC3 && k + 1 < t.size()) {  // UTF-8 Latin-1 supplement: e/E with accents -> E, others -> ?
                unsigned char n = static_cast<unsigned char>(t[++k]);
                ch = (n >= 0x88 && n <= 0x8B) || (n >= 0xA8 && n <= 0xAB) ? 'E' : (n == 0xA0 || n == 0xA2) ? 'A' : '?';
            }
            if (const font::Glyph* g = font::find(static_cast<char>(ch)))
                for (int r = 0; r < 7; ++r)
                    for (int col = 0; col < 5; ++col)
                        if (g->rows[r][col] == '#') fill(x + col * s, y + r * s, s, s, c);
            x += 6 * s;
        }
    }

private:
    static size_t glyph_count(const std::string& t) {
        size_t n = 0;
        for (size_t k = 0; k < t.size(); ++k, ++n)
            if (static_cast<unsigned char>(t[k]) == 0xC3) ++k;
        return n;
    }
    int w_, h_;
    std::vector<uint8_t> px_;
};

// What a click on the panel does.
enum class Action { None, Toggle, SizeDown, SizeUp, FeatherDown, FeatherUp, OpacityDown, OpacityUp, BrightDown, BrightUp,
                    TestToggle, Quit };

struct Status {
    int hands = 0;          // hands tracked right now
    float camera_fps = 0;   // colour frames a second
    float packet_fps = 0;   // hand packets a second
    bool tracker = false;   // packets arriving
    bool cameras = false;   // frames arriving
    bool colour = false;    // from the colour cameras (else grey tracking cameras)
};

class Panel {
public:
    static constexpr int kW = 900, kH = 800;

    // Draws the panel for these settings; remembers where the buttons are.
    const Canvas& draw(const Settings& s, const Status& st) {
        hits_.clear();
        const Rgba bg{24, 27, 33, 255}, fg{235, 238, 242, 255}, dim{150, 158, 170, 255}, accent{64, 170, 255, 255},
            btn{52, 58, 70, 255}, on{40, 170, 90, 255}, off{170, 60, 60, 255};
        c_.fill(0, 0, kW, kH, bg);
        c_.text(36, 28, "HANDPEEK", 6, accent);
        c_.text(36 + c_.text_width("HANDPEEK", 6) + 24, 46, "PASSTHROUGH DES MAINS", 3, dim);

        int y = 120;
        toggle_row(y, "PASSTHROUGH", s.enabled, "ACTIF", "COUPE", Action::Toggle, fg, on, off);
        y += 84;
        value_row(y, "TAILLE DU CERCLE", std::to_string(s.diameter_cm) + " CM", Action::SizeDown, Action::SizeUp, fg, btn);
        y += 84;
        value_row(y, "FONDU DU BORD", std::to_string(s.feather_pct) + " %", Action::FeatherDown, Action::FeatherUp, fg, btn);
        y += 84;
        value_row(y, "OPACITE", std::to_string(s.opacity_pct) + " %", Action::OpacityDown, Action::OpacityUp, fg, btn);
        y += 84;
        value_row(y, "LUMINOSITE", std::to_string(s.brightness_pct) + " %", Action::BrightDown, Action::BrightUp, fg, btn);
        y += 84;
        toggle_row(y, "CERCLE DE TEST", s.test_disc, "VISIBLE", "CACHE", Action::TestToggle, fg, on, btn);
        y += 84;
        button(36, y, 824, 64, "QUITTER (REVIENT AU PROCHAIN DEMARRAGE DE STEAMVR)", Rgba{150, 45, 45, 255}, fg, Action::Quit);

        char line[160];
        std::snprintf(line, sizeof(line), "SUIVI: %s   CAMERAS: %s", st.tracker ? (std::to_string(st.hands) + " MAIN(S)").c_str() : "ATTENTE",
                      st.cameras ? (std::to_string(static_cast<int>(st.camera_fps + 0.5f)) + (st.colour ? " IM/S COULEUR" : " IM/S NB")).c_str() : "ATTENTE");
        c_.text(36, kH - 44, line, 3, dim);
        return c_;
    }

    // Panel pixel (origin top left) -> action.
    Action hit(int x, int y) const {
        for (const auto& h : hits_)
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return h.a;
        return Action::None;
    }

private:
    struct Hit {
        int x, y, w, h;
        Action a;
    };
    void button(int x, int y, int w, int h, const std::string& label, Rgba bgc, Rgba fg, Action a) {
        c_.fill(x, y, w, h, bgc);
        c_.frame(x, y, w, h, 2, Rgba{90, 98, 112, 255});
        int s = 4;
        c_.text(x + (w - c_.text_width(label, s)) / 2, y + (h - 7 * s) / 2, label, s, fg);
        hits_.push_back({x, y, w, h, a});
    }
    void value_row(int y, const std::string& label, const std::string& value, Action down, Action up, Rgba fg, Rgba btn) {
        c_.text(36, y + 18, label, 4, fg);
        button(520, y, 80, 64, "-", btn, fg, down);
        c_.text(620 + (150 - c_.text_width(value, 4)) / 2, y + 18, value, 4, fg);
        button(780, y, 80, 64, "+", btn, fg, up);
    }
    void toggle_row(int y, const std::string& label, bool v, const char* yes, const char* no, Action a, Rgba fg, Rgba on,
                    Rgba off) {
        c_.text(36, y + 18, label, 4, fg);
        button(520, y, 340, 64, v ? yes : no, v ? on : off, fg, a);
    }

    Canvas c_{kW, kH};
    std::vector<Hit> hits_;
};

}  // namespace handpeek
