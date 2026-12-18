// See ui_paint.h.
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#include "holes/ui_paint.h"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace handpeek {

struct UiFont::Impl {
    stbtt_fontinfo info{};
};

UiFont::UiFont() : impl_(new Impl) {}
UiFont::~UiFont() = default;

bool UiFont::load(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> d;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
    fclose(f);
    if (d.empty() || !stbtt_InitFont(&impl_->info, d.data(), stbtt_GetFontOffsetForIndex(d.data(), 0))) return false;
    data_ = std::move(d);
    impl_->info.data = data_.data();  // InitFont kept the old buffer's address
    return true;
}

namespace {
// Next code point of UTF-8 text (invalid bytes read as '?').
int next_cp(const std::string& s, size_t& i) {
    const unsigned char c = static_cast<unsigned char>(s[i++]);
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (extra < 0) return '?';
    int cp = c & (0x3F >> extra);
    while (extra-- > 0 && i < s.size()) cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    return cp;
}
}  // namespace

float UiFont::width(const std::string& text, float px) const {
    if (!ok()) return static_cast<float>(static_cast<int>(text.size()) * 6 * std::max(1, static_cast<int>(px / 9)));
    const float sc = stbtt_ScaleForMappingEmToPixels(&impl_->info, px);
    float w = 0;
    int prev = 0;
    for (size_t i = 0; i < text.size();) {
        const int cp = next_cp(text, i);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&impl_->info, cp, &adv, &lsb);
        if (prev) w += sc * stbtt_GetCodepointKernAdvance(&impl_->info, prev, cp);
        w += sc * adv;
        prev = cp;
    }
    return w;
}

float UiFont::cap_height(float px) const {
    if (!ok()) return px * 0.7f;
    int x0, y0, x1, y1;
    if (!stbtt_GetCodepointBox(&impl_->info, 'H', &x0, &y0, &x1, &y1)) return px * 0.7f;
    return y1 * stbtt_ScaleForMappingEmToPixels(&impl_->info, px);
}

const UiFont::Glyph& UiFont::glyph(int cp, float px, float subx) const {
    auto& per = cache_[{cp, static_cast<int>(px * 4)}];
    const int q = static_cast<int>(subx * 4) & 3;
    auto it = per.find(q);
    if (it != per.end()) return it->second;
    Glyph g;
    const float sc = stbtt_ScaleForMappingEmToPixels(&impl_->info, px);
    unsigned char* bm =
        stbtt_GetCodepointBitmapSubpixel(&impl_->info, sc, sc, q * 0.25f, 0, cp, &g.w, &g.h, &g.xoff, &g.yoff);
    if (bm) {
        g.a.assign(bm, bm + static_cast<size_t>(g.w) * g.h);
        stbtt_FreeBitmap(bm, nullptr);
    }
    return per.emplace(q, std::move(g)).first->second;
}

void UiFont::draw(Canvas& c, float x, float y, const std::string& text, float px, Rgba col) const {
    if (!ok()) {  // fallback: the bitmap font, cap height matched
        const int s = std::max(1, static_cast<int>(px * 0.7f / 7 + 0.5f));
        std::string up = text;
        for (auto& ch : up) ch = static_cast<char>(toupper(static_cast<unsigned char>(ch)));
        c.text(static_cast<int>(x), static_cast<int>(y) - 7 * s, up, s, col);
        return;
    }
    const float sc = stbtt_ScaleForMappingEmToPixels(&impl_->info, px);
    const int by = static_cast<int>(std::lround(y));
    int prev = 0;
    for (size_t i = 0; i < text.size();) {
        const int cp = next_cp(text, i);
        if (prev) x += sc * stbtt_GetCodepointKernAdvance(&impl_->info, prev, cp);
        const float fx = std::floor(x);
        const Glyph& g = glyph(cp, px, x - fx);
        for (int r = 0; r < g.h; ++r)
            for (int k = 0; k < g.w; ++k)
                if (uint8_t a = g.a[static_cast<size_t>(r) * g.w + k])
                    paint::blend(c, static_cast<int>(fx) + g.xoff + k, by + g.yoff + r, col, a / 255.0f);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&impl_->info, cp, &adv, &lsb);
        x += sc * adv;
        prev = cp;
    }
}

const UiFonts& UiFonts::get() {
    static UiFonts u;
    static bool loaded = [] {
        std::string dir;
        if (const char* e = getenv("HANDPEEK_FONTS")) {
            dir = e;
        } else {
            char exe[4096];
            ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
            if (n > 0) {
                exe[n] = 0;
                std::string p(exe);
                p = p.substr(0, p.rfind('/'));                 // .../bin
                dir = p.substr(0, p.rfind('/')) + "/share/handpeek/fonts";
            }
        }
        u.regular.load(dir + "/Inter-Regular.ttf");
        u.bold.load(dir + "/Inter-SemiBold.ttf");
        return true;
    }();
    (void)loaded;
    return u;
}

namespace paint {

void blend(Canvas& c, int x, int y, Rgba col, float cover) {
    if (x < 0 || y < 0 || x >= c.width() || y >= c.height() || cover <= 0) return;
    const float a = std::min(1.0f, cover) * col.a / 255.0f;
    uint8_t* p = c.pixels() + (static_cast<size_t>(y) * c.width() + x) * 4;
    p[0] = static_cast<uint8_t>(p[0] + (col.r - p[0]) * a + 0.5f);
    p[1] = static_cast<uint8_t>(p[1] + (col.g - p[1]) * a + 0.5f);
    p[2] = static_cast<uint8_t>(p[2] + (col.b - p[2]) * a + 0.5f);
    p[3] = static_cast<uint8_t>(std::min(255.0f, p[3] + (255 - p[3]) * a + 0.5f));
}

namespace {
// Fills every pixel whose centre's signed distance (sd, < 0 inside) is below half a pixel, with coverage.
template <class F>
void shade(Canvas& c, float x0, float y0, float x1, float y1, Rgba col, F sd) {
    for (int y = std::max(0, static_cast<int>(y0) - 1); y < std::min(c.height(), static_cast<int>(y1) + 2); ++y)
        for (int x = std::max(0, static_cast<int>(x0) - 1); x < std::min(c.width(), static_cast<int>(x1) + 2); ++x) {
            const float d = sd(x + 0.5f, y + 0.5f);
            if (d < 0.5f) blend(c, x, y, col, std::min(1.0f, 0.5f - d));
        }
}
}  // namespace

void rrect(Canvas& c, float x, float y, float w, float h, float r, Rgba col) {
    r = std::min(r, std::min(w, h) * 0.5f);
    const float cx = x + w * 0.5f, cy = y + h * 0.5f, hx = w * 0.5f - r, hy = h * 0.5f - r;
    shade(c, x, y, x + w, y + h, col, [&](float px, float py) {
        const float qx = std::fabs(px - cx) - hx, qy = std::fabs(py - cy) - hy;
        const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
    });
}

void circle(Canvas& c, float cx, float cy, float r, Rgba col) {
    shade(c, cx - r, cy - r, cx + r, cy + r, col,
          [&](float px, float py) { return std::hypot(px - cx, py - cy) - r; });
}

void capsule(Canvas& c, float x0, float y0, float x1, float y1, float r, Rgba col) {
    const float dx = x1 - x0, dy = y1 - y0, l2 = std::max(1e-6f, dx * dx + dy * dy);
    shade(c, std::min(x0, x1) - r, std::min(y0, y1) - r, std::max(x0, x1) + r, std::max(y0, y1) + r, col,
          [&](float px, float py) {
              const float t = std::clamp(((px - x0) * dx + (py - y0) * dy) / l2, 0.0f, 1.0f);
              return std::hypot(px - x0 - t * dx, py - y0 - t * dy) - r;
          });
}

}  // namespace paint
}  // namespace handpeek
