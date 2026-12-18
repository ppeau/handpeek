// Smooth (anti-aliased) drawing into the panel's RGBA canvas: rounded boxes, circles, capsules and text in the
// Inter font (assets/fonts, SIL OFL), rasterised with stb_truetype. Everything is drawn in software, once per change.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "overlay/panel.h"

namespace handpeek {

// One TrueType face. Without its file, text falls back to the old 5x7 bitmap font.
class UiFont {
public:
    UiFont();
    ~UiFont();
    bool load(const std::string& path);
    bool ok() const { return !data_.empty(); }
    // Width of `text` at `px` pixels (em size), in pixels.
    float width(const std::string& text, float px) const;
    // Height above the baseline of a capital letter, in pixels.
    float cap_height(float px) const;
    // Draws `text` with its baseline at y.
    void draw(Canvas& c, float x, float y, const std::string& text, float px, Rgba col) const;

private:
    struct Glyph {
        int w = 0, h = 0, xoff = 0, yoff = 0;
        std::vector<uint8_t> a;
    };
    const Glyph& glyph(int cp, float px, float subx) const;
    std::vector<uint8_t> data_;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    mutable std::map<std::pair<int, int>, std::map<int, Glyph>> cache_;  // (codepoint, px*4), subpixel x quarter
};

// The fonts the panel uses, loaded once from the install (share/handpeek/fonts) or $HANDPEEK_FONTS.
struct UiFonts {
    UiFont regular, bold;
    static const UiFonts& get();
};

namespace paint {
void blend(Canvas& c, int x, int y, Rgba col, float cover);
void rrect(Canvas& c, float x, float y, float w, float h, float r, Rgba col);
void circle(Canvas& c, float cx, float cy, float r, Rgba col);
void capsule(Canvas& c, float x0, float y0, float x1, float y1, float r, Rgba col);
}  // namespace paint

}  // namespace handpeek
