#include "manga_canvas.h"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>

namespace prismt {

namespace {

constexpr uint32_t kCanvasBoxId = etch::id("prismt_manga_stage_canvas");
constexpr uint32_t kZoomSpringId = etch::id("prismt_manga_stage_zoom");
constexpr uint32_t kPanSpringId = etch::id("prismt_manga_stage_pan");

constexpr float kMinZoom = 0.12f;
constexpr float kMaxZoom = 12.0f;

float clampf(float v, float lo, float hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

int clampi(int v, int lo, int hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

uint32_t clamp_surface_dim(float logical_px, uint32_t min_px, uint32_t max_px) noexcept {
    if (!std::isfinite(logical_px) || logical_px <= 0.0f) return min_px;
    const uint32_t px = static_cast<uint32_t>(std::lround(logical_px));
    return std::clamp(px, min_px, max_px);
}

struct CanvasBuffer {
    uint32_t w = 0u;
    uint32_t h = 0u;
    std::vector<uint8_t> rgba;

    void blend_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, float alpha) noexcept {
        if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h)) return;
        const float a = clampf(alpha, 0.0f, 1.0f);
        if (a <= 0.001f) return;
        const size_t idx = (static_cast<size_t>(y) * w + static_cast<size_t>(x)) * 4u;
        const float inv = 1.0f - a;
        rgba[idx + 0] = static_cast<uint8_t>(static_cast<float>(rgba[idx + 0]) * inv + static_cast<float>(r) * a + 0.5f);
        rgba[idx + 1] = static_cast<uint8_t>(static_cast<float>(rgba[idx + 1]) * inv + static_cast<float>(g) * a + 0.5f);
        rgba[idx + 2] = static_cast<uint8_t>(static_cast<float>(rgba[idx + 2]) * inv + static_cast<float>(b) * a + 0.5f);
        rgba[idx + 3] = 255u;
    }

    void fill_rect(int x0, int y0, int rw, int rh, uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) noexcept {
        const int x1 = std::min(static_cast<int>(w), x0 + rw);
        const int y1 = std::min(static_cast<int>(h), y0 + rh);
        const int sx = std::max(0, x0);
        const int sy = std::max(0, y0);
        for (int y = sy; y < y1; ++y) {
            for (int x = sx; x < x1; ++x) {
                blend_px(x, y, r, g, b, a);
            }
        }
    }

    void stroke_rect(int x0, int y0, int rw, int rh, int thick, uint8_t r, uint8_t g, uint8_t b) noexcept {
        fill_rect(x0, y0, rw, thick, r, g, b);
        fill_rect(x0, y0 + rh - thick, rw, thick, r, g, b);
        fill_rect(x0, y0, thick, rh, r, g, b);
        fill_rect(x0 + rw - thick, y0, thick, rh, r, g, b);
    }

    void fill_ellipse(float cx, float cy, float rx, float ry, uint8_t r, uint8_t g, uint8_t b,
                      float border_px, uint8_t br, uint8_t bg, uint8_t bb) noexcept {
        const int min_x = std::max(0, static_cast<int>(std::floor(cx - rx - border_px - 2.0f)));
        const int max_x = std::min(static_cast<int>(w) - 1, static_cast<int>(std::ceil(cx + rx + border_px + 2.0f)));
        const int min_y = std::max(0, static_cast<int>(std::floor(cy - ry - border_px - 2.0f)));
        const int max_y = std::min(static_cast<int>(h) - 1, static_cast<int>(std::ceil(cy + ry + border_px + 2.0f)));
        const float inv_rx = 1.0f / std::max(rx, 1.0f);
        const float inv_ry = 1.0f / std::max(ry, 1.0f);
        const float outer_rx = rx + border_px;
        const float outer_ry = ry + border_px;

        for (int y = min_y; y <= max_y; ++y) {
            for (int x = min_x; x <= max_x; ++x) {
                const float dx = static_cast<float>(x) - cx;
                const float dy = static_cast<float>(y) - cy;
                const float d_out = std::hypot(dx / outer_rx, dy / outer_ry);
                if (d_out > 1.02f) continue;
                const float d_in = std::hypot(dx * inv_rx, dy * inv_ry);
                if (d_in <= 1.0f) {
                    blend_px(x, y, r, g, b, 1.0f);
                } else {
                    const float aa = clampf((1.02f - d_out) * 35.0f, 0.0f, 1.0f);
                    blend_px(x, y, br, bg, bb, aa);
                }
            }
        }
    }

    void draw_thick_line(float x0, float y0, float x1, float y1, float half_w,
                         uint8_t r, uint8_t g, uint8_t b, float alpha = 1.0f) noexcept {
        const float pad = half_w + 1.5f;
        const int min_x = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - pad)));
        const int max_x = std::min(static_cast<int>(w) - 1, static_cast<int>(std::ceil(std::max(x0, x1) + pad)));
        const int min_y = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - pad)));
        const int max_y = std::min(static_cast<int>(h) - 1, static_cast<int>(std::ceil(std::max(y0, y1) + pad)));
        const float vx = x1 - x0;
        const float vy = y1 - y0;
        const float len2 = std::max(vx * vx + vy * vy, 1e-4f);

        for (int y = min_y; y <= max_y; ++y) {
            for (int x = min_x; x <= max_x; ++x) {
                const float px = static_cast<float>(x) - x0;
                const float py = static_cast<float>(y) - y0;
                const float t = clampf((px * vx + py * vy) / len2, 0.0f, 1.0f);
                const float dist = std::hypot(px - vx * t, py - vy * t);
                if (dist < half_w + 1.0f) {
                    const float cov = clampf((half_w + 0.8f - dist) * 1.15f, 0.0f, 1.0f);
                    blend_px(x, y, r, g, b, cov * alpha);
                }
            }
        }
    }

    void fill_screentone_rect(int x0, int y0, int rw, int rh, float cell, float dot_lo, float dot_hi,
                              uint8_t r, uint8_t g, uint8_t b, float alpha = 0.85f) noexcept {
        constexpr float kInvSqrt2 = 0.70710678f;
        const int x1 = std::min(static_cast<int>(w), x0 + rw);
        const int y1 = std::min(static_cast<int>(h), y0 + rh);
        const int sx = std::max(0, x0);
        const int sy = std::max(0, y0);
        const float inv_h = 1.0f / std::max(static_cast<float>(rh), 1.0f);

        for (int y = sy; y < y1; ++y) {
            const float ty = static_cast<float>(y - y0) * inv_h;
            const float rad = (dot_lo + (dot_hi - dot_lo) * ty) * 0.45f;
            for (int x = sx; x < x1; ++x) {
                const float rx = (static_cast<float>(x) + static_cast<float>(y)) * kInvSqrt2 / cell;
                const float ry = (static_cast<float>(y) - static_cast<float>(x)) * kInvSqrt2 / cell;
                const float fx = rx - std::floor(rx) - 0.5f;
                const float fy = ry - std::floor(ry) - 0.5f;
                const float d = std::hypot(fx, fy);
                if (d < rad) {
                    const float aa = clampf((rad - d) * 10.0f, 0.0f, 1.0f);
                    blend_px(x, y, r, g, b, aa * alpha);
                }
            }
        }
    }

    void draw_raw_vertical_script(int bx, int by, int bw, int bh, int cols, uint32_t seed) noexcept {
        uint32_t s = seed;
        auto rnd = [&]() noexcept -> float {
            s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            return static_cast<float>(s & 0xFFFFu) / 65535.0f;
        };
        const float col_step = static_cast<float>(bw) / static_cast<float>(cols + 1);
        for (int c = 0; c < cols; ++c) {
            const float cx = static_cast<float>(bx + bw) - col_step * static_cast<float>(c + 1);
            const int glyphs = std::max(3, (bh - 28) / 22);
            for (int g = 0; g < glyphs; ++g) {
                const float gy = static_cast<float>(by + 20 + g * 21);
                if (gy + 12.0f > static_cast<float>(by + bh - 12)) break;
                const float gw = 7.0f + rnd() * 5.0f;
                draw_thick_line(cx - gw * 0.5f, gy - 4.0f, cx + gw * 0.5f, gy - 3.0f, 1.6f, 24, 21, 56);
                draw_thick_line(cx + (rnd() - 0.5f) * 3.0f, gy - 7.0f, cx - (rnd() - 0.5f) * 3.0f, gy + 7.0f, 1.8f, 24, 21, 56);
                if (rnd() > 0.35f) {
                    draw_thick_line(cx - gw * 0.45f, gy + 3.0f, cx + gw * 0.45f, gy + 5.0f, 1.5f, 24, 21, 56);
                }
                if (rnd() > 0.55f) {
                    draw_thick_line(cx - gw * 0.4f, gy - 1.0f, cx + gw * 0.35f, gy - 6.0f, 1.3f, 24, 21, 56);
                }
            }
        }
    }

    void draw_localized_typeset(int bx, int by, int bw, int bh, int rows, uint8_t r, uint8_t g, uint8_t b, uint32_t seed) noexcept {
        uint32_t s = seed;
        auto rnd = [&]() noexcept -> float {
            s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            return static_cast<float>(s & 0xFFFFu) / 65535.0f;
        };
        const float row_step = static_cast<float>(bh - 30) / static_cast<float>(std::max(rows, 1));
        for (int row = 0; row < rows; ++row) {
            const float cy = static_cast<float>(by + 20) + row_step * (static_cast<float>(row) + 0.5f);
            const int chars = std::max(3, (bw - 32) / 16);
            const float total_w = static_cast<float>(chars) * 14.0f;
            const float sx = static_cast<float>(bx) + (static_cast<float>(bw) - total_w) * 0.5f;
            for (int ch = 0; ch < chars; ++ch) {
                const float gx = sx + static_cast<float>(ch) * 14.0f + 7.0f;
                draw_thick_line(gx - 4.5f, cy - 4.5f, gx + 4.5f, cy - 4.5f, 1.4f, r, g, b);
                draw_thick_line(gx - 4.0f, cy + 4.0f, gx + 4.0f, cy + 4.0f, 1.3f, r, g, b);
                draw_thick_line(gx, cy - 5.0f, gx, cy + 5.0f, 1.5f, r, g, b);
                if (rnd() > 0.4f) {
                    draw_thick_line(gx - 4.5f, cy - 4.5f, gx - 4.5f, cy + 3.0f, 1.2f, r, g, b);
                }
                if (rnd() > 0.4f) {
                    draw_thick_line(gx + 4.5f, cy - 4.0f, gx + 4.5f, cy + 4.0f, 1.2f, r, g, b);
                }
            }
        }
    }
};

void generate_synthetic_manga_buffers(CanvasBuffer& raw, CanvasBuffer& clean, CanvasBuffer& comp) {
    constexpr uint32_t kW = 768u;
    constexpr uint32_t kH = 1080u;
    raw.w = kW; raw.h = kH;
    raw.rgba.assign(static_cast<size_t>(kW) * kH * 4u, 255u);

    for (uint32_t y = 0u; y < kH; ++y) {
        for (uint32_t x = 0u; x < kW; ++x) {
            const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
            const uint8_t grain = static_cast<uint8_t>(((x * 19u + y * 37u) % 5u == 0u) ? 2 : 0);
            raw.rgba[i + 0] = static_cast<uint8_t>(250 - grain);
            raw.rgba[i + 1] = static_cast<uint8_t>(249 - grain);
            raw.rgba[i + 2] = static_cast<uint8_t>(253 - grain);
            raw.rgba[i + 3] = 255u;
        }
    }

    raw.fill_rect(14, 24, 16, 2, 140, 134, 185);
    raw.fill_rect(24, 14, 2, 16, 140, 134, 185);
    raw.fill_rect(kW - 30, 24, 16, 2, 140, 134, 185);
    raw.fill_rect(kW - 26, 14, 2, 16, 140, 134, 185);

    raw.fill_rect(38, 38, 692, 326, 243, 241, 252);
    raw.fill_screentone_rect(42, 42, 684, 210, 8.0f, 0.78f, 0.14f, 42, 37, 94, 0.85f);
    raw.fill_ellipse(164.0f, 128.0f, 42.0f, 42.0f, 255, 254, 255, 2.5f, 29, 26, 74);
    raw.fill_ellipse(180.0f, 118.0f, 34.0f, 34.0f, 68, 62, 126, 0.0f, 0, 0, 0);
    const int bldgs[][3] = {
        {42, 236, 56}, {102, 214, 48}, {154, 252, 62}, {220, 198, 52},
        {276, 232, 74}, {354, 184, 44}, {404, 224, 68}, {476, 248, 80},
        {560, 212, 54}, {618, 240, 108}
    };
    for (const auto& b : bldgs) {
        raw.fill_rect(b[0], b[1], b[2], 362 - b[1], 29, 26, 74);
        for (int wy = b[1] + 12; wy < 350; wy += 16) {
            for (int wx = b[0] + 8; wx < b[0] + b[2] - 10; wx += 14) {
                if (((wx + wy) % 3) != 0) {
                    raw.fill_rect(wx, wy, 6, 8, 236, 232, 255, 0.75f);
                }
            }
        }
    }
    raw.stroke_rect(38, 38, 692, 326, 4, 29, 26, 74);

    raw.fill_rect(38, 382, 336, 336, 252, 251, 255);
    for (int k = 0; k < 44; ++k) {
        const float ang = static_cast<float>(k) * (6.2831853f / 44.0f);
        const float r0 = 76.0f + static_cast<float>((k * 17) % 38);
        const float r1 = 235.0f;
        const float sx = 226.0f + std::cos(ang) * r0;
        const float sy = 562.0f + std::sin(ang) * r0;
        const float ex = clampf(226.0f + std::cos(ang) * r1, 42.0f, 370.0f);
        const float ey = clampf(562.0f + std::sin(ang) * r1, 386.0f, 714.0f);
        raw.draw_thick_line(sx, sy, ex, ey, (k % 3 == 0) ? 1.8f : 0.9f, 29, 26, 74, 0.85f);
    }
    raw.fill_ellipse(246.0f, 622.0f, 66.0f, 84.0f, 29, 26, 74, 0.0f, 0, 0, 0);
    raw.draw_thick_line(72.0f, 684.0f, 352.0f, 452.0f, 7.5f, 29, 26, 74, 0.95f);
    raw.draw_thick_line(78.0f, 680.0f, 348.0f, 456.0f, 3.2f, 255, 255, 255, 0.95f);
    raw.stroke_rect(38, 382, 336, 336, 4, 29, 26, 74);

    raw.fill_rect(392, 382, 338, 336, 245, 243, 253);
    raw.fill_screentone_rect(396, 386, 330, 328, 10.0f, 0.25f, 0.52f, 60, 54, 120, 0.55f);
    raw.fill_ellipse(506.0f, 588.0f, 74.0f, 118.0f, 29, 26, 74, 2.5f, 255, 255, 255);
    raw.fill_ellipse(498.0f, 548.0f, 46.0f, 56.0f, 248, 246, 254, 2.5f, 29, 26, 74);
    raw.fill_rect(472, 544, 18, 6, 29, 26, 74);
    raw.fill_rect(504, 544, 18, 6, 29, 26, 74);
    raw.fill_rect(478, 546, 5, 4, 0, 180, 216);
    raw.fill_rect(510, 546, 5, 4, 0, 180, 216);
    raw.stroke_rect(392, 382, 338, 336, 4, 29, 26, 74);

    raw.fill_rect(38, 736, 692, 306, 242, 240, 252);
    raw.fill_screentone_rect(42, 740, 684, 298, 7.0f, 0.62f, 0.22f, 45, 40, 98, 0.72f);
    for (int k = 0; k < 28; ++k) {
        const float y = 748.0f + static_cast<float>(k) * 10.5f;
        raw.draw_thick_line(42.0f, y, 138.0f + static_cast<float>((k * 23) % 52), y + 4.0f, 1.3f, 29, 26, 74, 0.65f);
        raw.draw_thick_line(726.0f, y, 630.0f - static_cast<float>((k * 19) % 52), y - 4.0f, 1.3f, 29, 26, 74, 0.65f);
    }
    raw.stroke_rect(38, 736, 692, 306, 4, 29, 26, 74);

    raw.fill_ellipse(605.0f, 138.0f, 92.0f, 70.0f, 255, 255, 255, 3.5f, 29, 26, 74);
    raw.draw_thick_line(534.0f, 188.0f, 502.0f, 222.0f, 2.8f, 29, 26, 74);
    raw.draw_thick_line(554.0f, 198.0f, 504.0f, 222.0f, 2.8f, 29, 26, 74);

    raw.fill_ellipse(152.0f, 471.0f, 86.0f, 58.0f, 255, 255, 255, 3.8f, 29, 26, 74);
    for (int s = 0; s < 12; ++s) {
        const float a = static_cast<float>(s) * (6.2831853f / 12.0f);
        raw.draw_thick_line(
            152.0f + std::cos(a) * 82.0f, 471.0f + std::sin(a) * 55.0f,
            152.0f + std::cos(a) * 98.0f, 471.0f + std::sin(a) * 67.0f,
            2.0f, 29, 26, 74);
    }

    raw.fill_rect(554, 406, 156, 186, 255, 255, 255);
    raw.stroke_rect(554, 406, 156, 186, 3, 29, 26, 74);
    raw.stroke_rect(560, 412, 144, 174, 1, 140, 134, 196);

    clean = raw;
    comp = raw;

    raw.draw_raw_vertical_script(526, 78, 158, 120, 4, 0x11A4u);
    raw.draw_raw_vertical_script(80, 420, 144, 102, 3, 0x22B8u);
    raw.draw_raw_vertical_script(570, 422, 124, 154, 3, 0x33C2u);
    for (int i = 0; i < 4; ++i) {
        const float gx = 216.0f + static_cast<float>(i) * 96.0f;
        const float gy = 884.0f + ((i % 2 == 0) ? -12.0f : 12.0f);
        raw.draw_thick_line(gx - 30.0f, gy - 42.0f, gx + 34.0f, gy - 32.0f, 12.0f, 255, 255, 255);
        raw.draw_thick_line(gx + 10.0f, gy - 46.0f, gx - 24.0f, gy + 44.0f, 13.0f, 255, 255, 255);
        raw.draw_thick_line(gx - 28.0f, gy - 42.0f, gx + 32.0f, gy - 32.0f, 7.5f, 24, 21, 56);
        raw.draw_thick_line(gx + 10.0f, gy - 44.0f, gx - 22.0f, gy + 42.0f, 8.2f, 24, 21, 56);
        raw.draw_thick_line(gx - 8.0f, gy + 2.0f, gx + 36.0f, gy + 26.0f, 6.2f, 24, 21, 56);
    }

    comp.draw_localized_typeset(526, 80, 158, 116, 4, 29, 26, 74, 0xA101u);
    comp.draw_localized_typeset(78, 422, 148, 98, 3, 91, 80, 240, 0xB202u);
    comp.draw_localized_typeset(568, 424, 128, 150, 5, 29, 26, 74, 0xC303u);
    for (int i = 0; i < 3; ++i) {
        const float gx = 256.0f + static_cast<float>(i) * 124.0f;
        const float gy = 884.0f;
        comp.draw_thick_line(gx - 38.0f, gy - 34.0f, gx + 38.0f, gy - 34.0f, 13.0f, 255, 255, 255);
        comp.draw_thick_line(gx, gy - 46.0f, gx, gy + 46.0f, 13.0f, 255, 255, 255);
        comp.draw_thick_line(gx - 34.0f, gy + 28.0f, gx + 34.0f, gy + 28.0f, 12.0f, 255, 255, 255);

        comp.draw_thick_line(gx - 38.0f, gy - 34.0f, gx + 38.0f, gy - 34.0f, 9.0f, 255, 95, 168);
        comp.draw_thick_line(gx, gy - 46.0f, gx, gy + 46.0f, 9.0f, 255, 95, 168);
        comp.draw_thick_line(gx - 34.0f, gy + 28.0f, gx + 34.0f, gy + 28.0f, 8.5f, 255, 95, 168);

        comp.draw_thick_line(gx - 36.0f, gy - 34.0f, gx + 36.0f, gy - 34.0f, 5.2f, 29, 26, 74);
        comp.draw_thick_line(gx, gy - 44.0f, gx, gy + 44.0f, 5.2f, 29, 26, 74);
        comp.draw_thick_line(gx - 32.0f, gy + 28.0f, gx + 32.0f, gy + 28.0f, 4.8f, 29, 26, 74);
    }
}

void draw_crop_brackets(etch::Rect r, etch::Color color, float len, float thick, float offset) noexcept {
    const float x0 = r.x - offset;
    const float y0 = r.y - offset;
    const float x1 = r.x + r.w + offset;
    const float y1 = r.y + r.h + offset;
    etch::draw_line({.from = {x0, y0}, .to = {x0 + len, y0}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x0, y0}, .to = {x0, y0 + len}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x1, y0}, .to = {x1 - len, y0}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x1, y0}, .to = {x1, y0 + len}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x0, y1}, .to = {x0 + len, y1}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x0, y1}, .to = {x0, y1 - len}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x1, y1}, .to = {x1 - len, y1}, .color = color, .thickness = thick, .foreground = true});
    etch::draw_line({.from = {x1, y1}, .to = {x1, y1 - len}, .color = color, .thickness = thick, .foreground = true});
}

etch::Vec2 eval_quad_bezier(etch::Vec2 p0, etch::Vec2 p1, etch::Vec2 p2, float t) noexcept {
    const float u = 1.0f - t;
    return {
        u * u * p0.x + 2.0f * u * t * p1.x + t * t * p2.x,
        u * u * p0.y + 2.0f * u * t * p1.y + t * t * p2.y,
    };
}

etch::Vec2 eval_quad_tangent(etch::Vec2 p0, etch::Vec2 p1, etch::Vec2 p2, float t) noexcept {
    const float u = 1.0f - t;
    return {
        2.0f * u * (p1.x - p0.x) + 2.0f * t * (p2.x - p1.x),
        2.0f * u * (p1.y - p0.y) + 2.0f * t * (p2.y - p1.y),
    };
}

}

void MangaCanvas::init(etch::Context* ctx) noexcept {
    if (!ctx) return;
    if (stage_shader_ == 0u) {
        stage_shader_ = etch::create_shader_surface(ctx, sakuga_stage_shader_desc(false, 60.0f));
    }
    ensure_fallback_texture_(ctx);
}

void MangaCanvas::shutdown(etch::Context* ctx) noexcept {
    clear_images(ctx);
    if (ctx) {
        if (fallback_tex_) {
            etch::destroy_texture(ctx, &fallback_tex_);
        }
        if (stage_shader_ != 0u) {
            etch::destroy_shader_surface(ctx, stage_shader_);
        }
    }
    stage_shader_ = 0u;
}

void MangaCanvas::ensure_fallback_texture_(etch::Context* ctx) noexcept {
    if (!ctx || fallback_tex_) return;
    const uint8_t px[4] = {248u, 247u, 252u, 255u};
    fallback_tex_ = etch::create_texture_rgba(ctx, {
        .rgba_pixels = px,
        .width = 1u,
        .height = 1u,
        .srgb = true,
        .debug_name = "prismt_stage_fallback",
    });
    needs_upload_flush_ = true;
}

void MangaCanvas::clear_images(etch::Context* ctx) noexcept {
    clear_preview(ctx);
    if (ctx) {
        if (raw_tex_) etch::destroy_texture(ctx, &raw_tex_);
        if (clean_tex_) etch::destroy_texture(ctx, &clean_tex_);
        if (comp_tex_) etch::destroy_texture(ctx, &comp_tex_);
    }
    raw_tex_ = {};
    clean_tex_ = {};
    comp_tex_ = {};
    page_w_ = 0u;
    page_h_ = 0u;
    drag_kind_ = DragKind::None;
    ++stage_rev_;
}

static etch::LoadedTexture upload_pixels(etch::Context* ctx, const etch::DecodedImage& image, const char* name) noexcept {
    if (!ctx || !image.rgba || !image.width || !image.height) return {};
    return etch::create_texture_rgba(ctx, {
        .rgba_pixels = image.rgba,
        .width = image.width,
        .height = image.height,
        .srgb = true,
        .debug_name = name,
        .generate_mipmaps = true,
    });
}

static etch::LoadedTexture upload_encoded(etch::Context* ctx, const std::vector<uint8_t>& bytes, const char* name) noexcept {
    etch::DecodedImage image{};
    if (!bytes.empty()) etch::decode_image_memory(bytes.data(), bytes.size(), &image);
    auto result = upload_pixels(ctx, image, name);
    etch::free_decoded_image(&image);
    return result;
}

bool MangaCanvas::has_layer(PageImageLayer layer) const noexcept {
    switch (layer) {
        case PageImageLayer::Raw: return static_cast<bool>(raw_tex_);
        case PageImageLayer::Clean: return static_cast<bool>(clean_tex_);
        case PageImageLayer::Composite: return static_cast<bool>(comp_tex_);
    }
    return false;
}

bool MangaCanvas::set_page_layer(etch::Context* ctx, PageImageLayer layer, const etch::DecodedImage& image) noexcept {
    auto texture = upload_pixels(ctx, image, "prismt_page_layer");
    if (!texture) return false;
    auto& slot = layer == PageImageLayer::Raw ? raw_tex_ : layer == PageImageLayer::Clean ? clean_tex_ : comp_tex_;
    if (slot) etch::destroy_texture(ctx, &slot);
    slot = texture;
    if (page_w_ != texture.width || page_h_ != texture.height) {
        page_w_ = texture.width;
        page_h_ = texture.height;
        fit_pending_ = true;
        snap_camera_next_ = true;
    }
    needs_upload_flush_ = true;
    ++stage_rev_;
    return true;
}

bool MangaCanvas::set_preview(etch::Context* ctx, const etch::DecodedImage& image) noexcept {
    auto next = upload_pixels(ctx, image, "prismt_draft");
    if (!next) return false;
    clear_preview(ctx);
    preview_tex_ = next;
    needs_upload_flush_ = true;
    ++stage_rev_;
    return true;
}

void MangaCanvas::clear_preview(etch::Context* ctx) noexcept {
    if (ctx && preview_tex_) etch::destroy_texture(ctx, &preview_tex_);
    preview_tex_ = {};
    if (last_preview_) ++stage_rev_;
    last_preview_ = false;
}

void MangaCanvas::invalidate_composite(etch::Context* ctx) noexcept {
    clear_preview(ctx);
    if (clean_tex_) etch::destroy_texture(ctx, &clean_tex_);
    clean_tex_ = {};
    if (comp_tex_) etch::destroy_texture(ctx, &comp_tex_);
    comp_tex_ = {};
    ++stage_rev_;
}

bool MangaCanvas::set_page_images(
    etch::Context* ctx,
    const std::vector<uint8_t>& raw_png,
    const std::vector<uint8_t>& comp_png,
    const std::vector<uint8_t>& clean_png) noexcept
{
    if (!ctx) return false;
    ensure_fallback_texture_(ctx);

    etch::LoadedTexture new_raw = {};
    etch::LoadedTexture new_clean = {};
    etch::LoadedTexture new_comp = {};

    new_raw = upload_encoded(ctx, raw_png, "prismt_page_raw");
    new_clean = upload_encoded(ctx, clean_png, "prismt_page_clean_z0");
    new_comp = upload_encoded(ctx, comp_png, "prismt_page_comp");

    if (!new_raw && !new_comp && !new_clean) {
        return false;
    }

    if (raw_tex_) etch::destroy_texture(ctx, &raw_tex_);
    if (clean_tex_) etch::destroy_texture(ctx, &clean_tex_);
    if (comp_tex_) etch::destroy_texture(ctx, &comp_tex_);
    clear_preview(ctx);
    raw_tex_ = new_raw;
    clean_tex_ = new_clean;
    comp_tex_ = new_comp;

    page_w_ = comp_tex_ ? comp_tex_.width : (raw_tex_ ? raw_tex_.width : clean_tex_.width);
    page_h_ = comp_tex_ ? comp_tex_.height : (raw_tex_ ? raw_tex_.height : clean_tex_.height);
    needs_upload_flush_ = true;
    fit_pending_ = true;
    snap_camera_next_ = true;
    drag_kind_ = DragKind::None;
    ++stage_rev_;
    return true;
}

void MangaCanvas::set_synthetic_demo_page(etch::Context* ctx) noexcept {
    if (!ctx) return;
    ensure_fallback_texture_(ctx);

    CanvasBuffer raw;
    CanvasBuffer clean;
    CanvasBuffer comp;
    generate_synthetic_manga_buffers(raw, clean, comp);

    if (raw_tex_) etch::destroy_texture(ctx, &raw_tex_);
    if (clean_tex_) etch::destroy_texture(ctx, &clean_tex_);
    if (comp_tex_) etch::destroy_texture(ctx, &comp_tex_);

    raw_tex_ = etch::create_texture_rgba(ctx, {
        .rgba_pixels = raw.rgba.data(),
        .width = raw.w,
        .height = raw.h,
        .srgb = true,
        .debug_name = "prismt_demo_raw",
        .generate_mipmaps = true,
    });
    clean_tex_ = etch::create_texture_rgba(ctx, {
        .rgba_pixels = clean.rgba.data(),
        .width = clean.w,
        .height = clean.h,
        .srgb = true,
        .debug_name = "prismt_demo_clean_z0",
        .generate_mipmaps = true,
    });
    comp_tex_ = etch::create_texture_rgba(ctx, {
        .rgba_pixels = comp.rgba.data(),
        .width = comp.w,
        .height = comp.h,
        .srgb = true,
        .debug_name = "prismt_demo_comp",
        .generate_mipmaps = true,
    });

    page_w_ = raw.w;
    page_h_ = raw.h;
    needs_upload_flush_ = true;
    fit_pending_ = true;
    snap_camera_next_ = true;
    drag_kind_ = DragKind::None;
    ++stage_rev_;
}

PageDomModel MangaCanvas::make_demo_dom() {
    PageDomModel m;
    m.width = 768;
    m.height = 1080;
    m.format_profile = "manga_rtl";
    m.target_lang = "zh-CN";
    m.is_color = false;
    m.is_spread = false;

    m.summary.id = 101;
    m.summary.work_id = 1;
    m.summary.chapter_title = "第01話 · プリズム覚醒";
    m.summary.page_index = 0;
    m.summary.filename = "sakuga_demo_001.png";
    m.summary.width = 768;
    m.summary.height = 1080;
    m.summary.format_profile = "manga_rtl";
    m.summary.status = "translated";
    m.summary.needs_review = true;
    m.summary.total_nodes = 4;
    m.summary.bit_exact_unmasked_ratio = 1.0;

    TextNodeView n0;
    n0.id = "node_001";
    n0.reading_order = 1;
    n0.panel_index = 0;
    n0.track = TextTrack::Primary;
    n0.bbox = {508, 62, 194, 152};
    n0.bubble_kind = "speech_oval";
    n0.fusion_mode = "clean_interior";
    n0.restoration_path = "solid_fill";
    n0.speaker_cluster_id = "spk_0";
    n0.source_text = "今夜、この境界を斬る！";
    n0.target_text = "今夜，斩断这道边界！";
    n0.has_clean_z0 = true;
    n0.has_rendered_z1 = true;

    TextNodeView n1;
    n1.id = "node_002";
    n1.reading_order = 2;
    n1.panel_index = 1;
    n1.track = TextTrack::Primary;
    n1.bbox = {58, 404, 188, 134};
    n1.bubble_kind = "shout_spiky";
    n1.fusion_mode = "halftone_backed";
    n1.restoration_path = "fft_halftone_lattice";
    n1.speaker_cluster_id = "spk_1";
    n1.source_text = "気をつけて、先輩っ！";
    n1.target_text = "小心啊，前辈！";
    n1.uncertainty.score = 0.44;
    n1.uncertainty.needs_review = true;
    n1.uncertainty.reasons = {"budget_tight"};
    n1.has_clean_z0 = true;
    n1.has_rendered_z1 = true;

    TextNodeView n2;
    n2.id = "node_003";
    n2.reading_order = 3;
    n2.panel_index = 2;
    n2.track = TextTrack::Aside;
    n2.bbox = {554, 406, 156, 186};
    n2.bubble_kind = "narration_box";
    n2.fusion_mode = "speedline_backed";
    n2.restoration_path = "structure_tensor_line";
    n2.source_text = "原画の網点は一画素も損なわれない。";
    n2.target_text = "原画网点，逐像素零损保留。";
    n2.has_clean_z0 = true;
    n2.has_rendered_z1 = true;

    TextNodeView n3;
    n3.id = "node_004";
    n3.reading_order = 4;
    n3.panel_index = 3;
    n3.track = TextTrack::Primary;
    n3.bbox = {168, 796, 432, 176};
    n3.bubble_kind = "floating_sfx";
    n3.fusion_mode = "occluded_z2";
    n3.restoration_path = "fft_halftone_lattice";
    n3.source_text = "ドゴォォン!!";
    n3.target_text = "轰隆隆!!";
    n3.has_clean_z0 = true;
    n3.has_z2_mask = true;
    n3.has_rendered_z1 = true;

    m.nodes = {n0, n1, n2, n3};

    m.metrics.artwork = ArtworkMeasurement{0, 694820, 1.0};
    m.metrics.total_nodes = 4;
    m.metrics.halftone_restored_nodes = 2;
    m.metrics.deep_fusion_nodes = 1;
    m.metrics.needs_review_nodes = 1;
    m.metrics.analyze_ms = 148.6;
    m.metrics.render_ms = 6.4;
    return m;
}

void MangaCanvas::reset_fit() noexcept {
    fit_pending_ = true;
}

void MangaCanvas::zoom_by(float factor) noexcept {
    if (!std::isfinite(factor) || factor <= 0.0f) return;
    const float new_zoom = clampf(target_zoom_ * factor, kMinZoom, kMaxZoom);
    const float ratio = new_zoom / std::max(target_zoom_, 1e-4f);
    target_pan_.x *= ratio;
    target_pan_.y *= ratio;
    target_zoom_ = new_zoom;
    fit_pending_ = false;
}

void MangaCanvas::set_zoom_100() noexcept {
    target_zoom_ = 1.0f;
    target_pan_ = {0.0f, 0.0f};
    fit_pending_ = false;
}

void MangaCanvas::set_split_pos(float pos_01) noexcept {
    split_pos_ = clampf(pos_01, 0.04f, 0.96f);
    ++stage_rev_;
}

void MangaCanvas::trigger_scan_sweep() noexcept {
    scan_progress_ = 0.005f;
    scan_oneshot_ = true;
    ++stage_rev_;
}

void MangaCanvas::trigger_border_flash() noexcept {
    border_flash_ = 1.0f;
    ++stage_rev_;
}

void MangaCanvas::compute_fit_camera_(etch::Rect canvas_bounds) noexcept {
    if (page_w_ == 0u || page_h_ == 0u || canvas_bounds.w <= 16.0f || canvas_bounds.h <= 16.0f) {
        return;
    }
    const float pad_x = 56.0f;
    const float pad_y = 52.0f;
    const float avail_w = std::max(64.0f, canvas_bounds.w - pad_x);
    const float avail_h = std::max(64.0f, canvas_bounds.h - pad_y);
    const float fit_z = std::min(avail_w / static_cast<float>(page_w_), avail_h / static_cast<float>(page_h_));
    target_zoom_ = clampf(fit_z, kMinZoom, 4.0f);
    target_pan_ = {0.0f, 0.0f};
    fit_pending_ = false;
}

MangaCanvasInteraction MangaCanvas::render(const MangaCanvasRenderDesc& desc) noexcept
{
    etch::Context* const ctx = desc.ctx;
    const etch::Rect viewport_hint = desc.viewport_hint;
    const PageDomModel* const dom = desc.dom;
    const int selected_node_idx = desc.selected_node_idx;
    const StageViewMode view_mode = desc.view_mode;
    const bool slash_diagonal = desc.slash_diagonal;
    const CanvasTool tool = desc.tool;
    const bool show_boxes = desc.show_boxes;
    const bool show_flow_dag = desc.show_flow_dag;
    const bool loupe_enabled = desc.loupe_enabled;
    const bool job_busy = desc.job_busy;
    const MangaPalette& palette = desc.palette;
    const StudioFonts& fonts = desc.fonts;
    const StudioIcons& icons = desc.icons;
    SakugaFxEngine* const fx = desc.fx;
    const float dt = desc.dt;
    const UiLang ui_lang = desc.ui_lang;

    MangaCanvasInteraction out;
    out.selected_node_index = selected_node_idx;
    if (!ctx) return out;

    const float safe_dt = (std::isfinite(dt) && dt > 0.0f) ? std::min(dt, 0.1f) : 0.0f;
    bool anim_active = false;

    if (job_busy) {
        scan_progress_ += safe_dt * 0.72f;
        if (scan_progress_ > 1.15f) scan_progress_ = 0.005f;
        anim_active = true;
    } else if (scan_oneshot_) {
        scan_progress_ += safe_dt * 1.35f;
        if (scan_progress_ >= 1.15f) {
            scan_progress_ = 0.0f;
            scan_oneshot_ = false;
        } else {
            anim_active = true;
        }
    } else {
        scan_progress_ = 0.0f;
    }

    if (border_flash_ > 0.001f) {
        border_flash_ = std::max(0.0f, border_flash_ - safe_dt * 2.4f);
        if (border_flash_ > 0.001f) anim_active = true;
    }

    const bool has_fx_motion = !(fx && fx->reduced_motion());
    if (has_fx_motion && (anim_active || job_busy)) {
        pulse_time_ += safe_dt;
    } else if (has_fx_motion && safe_dt > 0.0f && (show_flow_dag || view_mode == StageViewMode::Split || view_mode == StageViewMode::OpticalDiff)) {
        pulse_time_ += safe_dt;
    }

    etch::begin_box({
        .id = kCanvasBoxId,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette.canvas,
        .clip_children = true,
    });

    etch::Rect bounds = etch::element_bounds(kCanvasBoxId);
    if (bounds.w <= 1.0f || bounds.h <= 1.0f) {
        bounds = viewport_hint;
    }

    if (fit_pending_ && page_w_ > 0u && page_h_ > 0u) {
        compute_fit_camera_(bounds);
    }

    if (snap_camera_next_) {
        etch::spring_handoff(kZoomSpringId, target_zoom_, 0.0f);
        etch::spring_vec2_handoff(kPanSpringId, target_pan_, {0.0f, 0.0f});
        snap_camera_next_ = false;
    }
    const float smooth_zoom = clampf(
        etch::spring(kZoomSpringId, target_zoom_, target_zoom_, etch::SpringSpec::snappy()),
        kMinZoom, kMaxZoom);
    const etch::Vec2 smooth_pan = etch::spring_vec2(kPanSpringId, target_pan_, etch::SpringSpec::snappy());
    out.current_zoom = smooth_zoom;

    if (fx) {
        fx->render_paper_halftone(ctx, {0.0f, 0.0f, bounds.w, bounds.h}, smooth_pan, smooth_zoom, palette.dark);
    }

    if (!has_images() || page_w_ == 0u || page_h_ == 0u) {
        const float cx = bounds.w * 0.5f;
        const float cy = bounds.h * 0.5f;
        const etch::Rect card = {cx - 170.0f, cy - 64.0f, 340.0f, 128.0f};
        etch::draw_rect({
            .rect = {card.x + 4.0f, card.y + 4.0f, card.w, card.h},
            .fill = palette.offset_shadow,
            .radius = etch::Corners::all(12.0f),
        });
        etch::draw_rect({
            .rect = card,
            .fill = palette.surface,
            .radius = etch::Corners::all(12.0f),
            .border_color = palette.dark ? palette.border_strong : palette.ink,
            .border_width = 1.5f,
        });
        if (icons.manga_page != etch::kInvalidIcon) {
            etch::draw_icon({
                .icon_id = icons.manga_page,
                .rect = {cx - 16.0f, cy - 42.0f, 32.0f, 32.0f},
                .color = palette.primary,
            });
        }
        etch::draw_text({
            .text = tr(ui_lang, "尚未加载页面", "NO PAGE LOADED"),
            .pos = {cx, cy + 8.0f},
            .font_id = fonts.bold,
            .size = 13.0f,
            .color = palette.ink,
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
        });
        etch::draw_text({
            .text = tr(ui_lang, "请在左侧选择漫画页，或拖入图片与文件夹开始处理", "Select a page on the left or drop images / folders"),
            .pos = {cx, cy + 30.0f},
            .font_id = fonts.sans,
            .size = 11.5f,
            .color = palette.ink_muted,
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
        });
        etch::end_box();
        return out;
    }

    const etch::Vec2 shake = fx ? fx->shake_offset() : etch::Vec2{};
    const float draw_w = static_cast<float>(page_w_) * smooth_zoom;
    const float draw_h = static_cast<float>(page_h_) * smooth_zoom;
    const etch::Rect page_rect = {
        bounds.w * 0.5f + smooth_pan.x - draw_w * 0.5f + shake.x,
        bounds.h * 0.5f + smooth_pan.y - draw_h * 0.5f + shake.y,
        draw_w,
        draw_h,
    };

    const float dom_w = (dom && dom->width > 0) ? static_cast<float>(dom->width) : static_cast<float>(page_w_);
    const float dom_h = (dom && dom->height > 0) ? static_cast<float>(dom->height) : static_cast<float>(page_h_);
    const float sx_page_to_local = draw_w / std::max(dom_w, 1.0f);
    const float sy_page_to_local = draw_h / std::max(dom_h, 1.0f);

    auto bbox_to_local = [&](const std::array<int, 4>& bb) noexcept -> etch::Rect {
        return {
            page_rect.x + static_cast<float>(bb[0]) * sx_page_to_local,
            page_rect.y + static_cast<float>(bb[1]) * sy_page_to_local,
            static_cast<float>(bb[2]) * sx_page_to_local,
            static_cast<float>(bb[3]) * sy_page_to_local,
        };
    };

    auto local_to_page = [&](etch::Vec2 lp) noexcept -> etch::Vec2 {
        return {
            (lp.x - page_rect.x) / std::max(sx_page_to_local, 1e-4f),
            (lp.y - page_rect.y) / std::max(sy_page_to_local, 1e-4f),
        };
    };

    const bool canvas_hovered = etch::hovered(kCanvasBoxId);
    const etch::Vec2 ptr_screen = etch::pointer_pos();
    const bool ptr_valid = std::isfinite(ptr_screen.x) && std::isfinite(ptr_screen.y);
    const etch::Vec2 ptr_local = ptr_valid ? etch::Vec2{ptr_screen.x - bounds.x, ptr_screen.y - bounds.y} : etch::Vec2{-1e5f, -1e5f};

    const uint32_t sdl_mouse = SDL_GetMouseState(nullptr, nullptr);
    const bool middle_down = (sdl_mouse & SDL_BUTTON_MMASK) != 0u;
    const bool right_down = (sdl_mouse & SDL_BUTTON_RMASK) != 0u;
    int num_keys = 0;
    const bool* sdl_keys = SDL_GetKeyboardState(&num_keys);
    const bool space_held = (sdl_keys != nullptr && SDL_SCANCODE_SPACE < num_keys && sdl_keys[SDL_SCANCODE_SPACE]);

    const bool left_down = etch::pressed(kCanvasBoxId);
    const bool left_just_pressed = left_down && !prev_left_down_;
    const bool left_just_released = !left_down && prev_left_down_;
    const bool pan_btn_down = middle_down || right_down;
    const bool pan_btn_just_pressed = pan_btn_down && !prev_pan_btn_down_;
    const bool pan_btn_just_released = !pan_btn_down && prev_pan_btn_down_;

    if (canvas_hovered && ptr_valid) {
        const etch::Vec2 wheel = etch::scroll_delta();
        if (std::fabs(wheel.y) > 0.001f) {
            const float factor = std::pow(1.14f, wheel.y);
            const float new_zoom = clampf(target_zoom_ * factor, kMinZoom, kMaxZoom);
            const float page_u = (ptr_local.x - (bounds.w * 0.5f + target_pan_.x)) / std::max(target_zoom_, 1e-4f);
            const float page_v = (ptr_local.y - (bounds.h * 0.5f + target_pan_.y)) / std::max(target_zoom_, 1e-4f);
            target_zoom_ = new_zoom;
            target_pan_.x = ptr_local.x - bounds.w * 0.5f - page_u * new_zoom;
            target_pan_.y = ptr_local.y - bounds.h * 0.5f - page_v * new_zoom;
            fit_pending_ = false;
        }
    }

    const float slash_tilt = slash_diagonal ? 0.18f : 0.0f;
    const etch::Vec2 split_grip_local = {
        page_rect.x + split_pos_ * page_rect.w,
        page_rect.y + page_rect.h * 0.5f,
    };

    auto near_split_blade = [&](etch::Vec2 lp) noexcept -> bool {
        if (view_mode != StageViewMode::Split || !ptr_valid) return false;
        if (lp.y < page_rect.y - 16.0f || lp.y > page_rect.y + page_rect.h + 16.0f) return false;
        const float v = (lp.y - page_rect.y) / std::max(page_rect.h, 1.0f);
        const float cut_u = split_pos_ - (v - 0.5f) * slash_tilt;
        const float cut_x = page_rect.x + cut_u * page_rect.w;
        const float dx_grip = lp.x - split_grip_local.x;
        const float dy_grip = lp.y - split_grip_local.y;
        return (std::fabs(lp.x - cut_x) <= 13.0f) || ((dx_grip * dx_grip + dy_grip * dy_grip) <= 22.0f * 22.0f);
    };

    int hovered_node_idx = -1;
    bool hover_resize_handle = false;
    if (show_boxes && dom && ptr_valid && canvas_hovered) {
        if (selected_node_idx >= 0 && static_cast<size_t>(selected_node_idx) < dom->nodes.size()) {
            const etch::Rect sr = bbox_to_local(dom->nodes[static_cast<size_t>(selected_node_idx)].bbox);
            const etch::Rect handle_hit = {sr.x + sr.w - 8.0f, sr.y + sr.h - 8.0f, 18.0f, 18.0f};
            if (handle_hit.contains(ptr_local)) {
                hover_resize_handle = true;
            }
        }
        if (!hover_resize_handle) {
            for (int i = static_cast<int>(dom->nodes.size()) - 1; i >= 0; --i) {
                const etch::Rect nr = bbox_to_local(dom->nodes[static_cast<size_t>(i)].bbox);
                if (nr.contains(ptr_local)) {
                    hovered_node_idx = i;
                    break;
                }
            }
        }
    }

    if (drag_kind_ == DragKind::None && canvas_hovered && ptr_valid) {
        if (pan_btn_just_pressed) {
            drag_kind_ = DragKind::Pan;
            drag_start_local_ = ptr_local;
            drag_start_pan_ = target_pan_;
        } else if (left_just_pressed && !desc.eyedropper) {
            if (tool == CanvasTool::Pan || space_held) {
                drag_kind_ = DragKind::Pan;
                drag_start_local_ = ptr_local;
                drag_start_pan_ = target_pan_;
            } else if (near_split_blade(ptr_local)) {
                drag_kind_ = DragKind::SplitCurtain;
                drag_start_local_ = ptr_local;
            } else if (tool == CanvasTool::DrawBox && page_rect.contains(ptr_local)) {
                drag_kind_ = DragKind::DrawNewBox;
                draw_start_page_ = local_to_page(ptr_local);
                draw_curr_page_ = draw_start_page_;
            } else if (tool == CanvasTool::Select && show_boxes && dom) {
                if (hover_resize_handle && selected_node_idx >= 0 &&
                    static_cast<size_t>(selected_node_idx) < dom->nodes.size()) {
                    drag_kind_ = DragKind::ResizeNode;
                    drag_node_idx_ = static_cast<size_t>(selected_node_idx);
                    drag_start_local_ = ptr_local;
                    drag_orig_bbox_ = dom->nodes[drag_node_idx_].bbox;
                    live_bbox_ = drag_orig_bbox_;
                } else if (hovered_node_idx >= 0) {
                    if (hovered_node_idx != selected_node_idx) {
                        out.selected_node_index = hovered_node_idx;
                        out.selection_changed = true;
                        if (fx) {
                            fx->trigger(SakugaBurstKind::ClickSpark, ptr_screen, {bounds.w, bounds.h}, palette);
                        }
                    }
                    if (etch::double_clicked(kCanvasBoxId)) {
                        out.node_double_clicked = true;
                    } else {
                        drag_kind_ = DragKind::MoveNode;
                        drag_node_idx_ = static_cast<size_t>(hovered_node_idx);
                        drag_start_local_ = ptr_local;
                        drag_orig_bbox_ = dom->nodes[drag_node_idx_].bbox;
                        live_bbox_ = drag_orig_bbox_;
                    }
                } else if (selected_node_idx >= 0 && page_rect.contains(ptr_local)) {
                    out.selected_node_index = -1;
                    out.selection_changed = true;
                }
            }
        }
    }

    switch (drag_kind_) {
        case DragKind::Pan: {
            etch::set_cursor(etch::Cursor::Move);
            if (ptr_valid) {
                target_pan_.x = drag_start_pan_.x + (ptr_local.x - drag_start_local_.x);
                target_pan_.y = drag_start_pan_.y + (ptr_local.y - drag_start_local_.y);
                fit_pending_ = false;
            }
            if ((!pan_btn_down && !left_down) || pan_btn_just_released || left_just_released) {
                drag_kind_ = DragKind::None;
            }
            break;
        }
        case DragKind::SplitCurtain: {
            etch::set_cursor(etch::Cursor::ResizeEW);
            if (ptr_valid && page_rect.w > 1.0f) {
                const float u = (ptr_local.x - page_rect.x) / page_rect.w;
                const float v = clampf((ptr_local.y - page_rect.y) / std::max(page_rect.h, 1.0f), 0.0f, 1.0f);
                const float next_pos = clampf(u + (v - 0.5f) * slash_tilt, 0.04f, 0.96f);
                if (std::fabs(next_pos - split_pos_) > 0.0005f) {
                    split_pos_ = next_pos;
                    out.split_changed = true;
                    ++stage_rev_;
                }
            }
            if (!left_down || left_just_released) {
                drag_kind_ = DragKind::None;
            }
            break;
        }
        case DragKind::MoveNode: {
            etch::set_cursor(etch::Cursor::Move);
            if (ptr_valid) {
                const int dx = static_cast<int>(std::lround((ptr_local.x - drag_start_local_.x) / std::max(sx_page_to_local, 1e-4f)));
                const int dy = static_cast<int>(std::lround((ptr_local.y - drag_start_local_.y) / std::max(sy_page_to_local, 1e-4f)));
                const int max_x = std::max(0, static_cast<int>(dom_w) - drag_orig_bbox_[2]);
                const int max_y = std::max(0, static_cast<int>(dom_h) - drag_orig_bbox_[3]);
                live_bbox_ = {
                    clampi(drag_orig_bbox_[0] + dx, 0, max_x),
                    clampi(drag_orig_bbox_[1] + dy, 0, max_y),
                    drag_orig_bbox_[2],
                    drag_orig_bbox_[3],
                };
            }
            if (!left_down || left_just_released) {
                if (live_bbox_ != drag_orig_bbox_) {
                    out.node_bbox_committed = true;
                    out.edited_index = drag_node_idx_;
                    out.new_bbox = live_bbox_;
                }
                drag_kind_ = DragKind::None;
            }
            break;
        }
        case DragKind::ResizeNode: {
            etch::set_cursor(etch::Cursor::ResizeNWSE);
            if (ptr_valid) {
                const int dx = static_cast<int>(std::lround((ptr_local.x - drag_start_local_.x) / std::max(sx_page_to_local, 1e-4f)));
                const int dy = static_cast<int>(std::lround((ptr_local.y - drag_start_local_.y) / std::max(sy_page_to_local, 1e-4f)));
                const int max_w = std::max(16, static_cast<int>(dom_w) - drag_orig_bbox_[0]);
                const int max_h = std::max(16, static_cast<int>(dom_h) - drag_orig_bbox_[1]);
                live_bbox_ = {
                    drag_orig_bbox_[0],
                    drag_orig_bbox_[1],
                    clampi(drag_orig_bbox_[2] + dx, 16, max_w),
                    clampi(drag_orig_bbox_[3] + dy, 16, max_h),
                };
            }
            if (!left_down || left_just_released) {
                if (live_bbox_ != drag_orig_bbox_) {
                    out.node_bbox_committed = true;
                    out.edited_index = drag_node_idx_;
                    out.new_bbox = live_bbox_;
                }
                drag_kind_ = DragKind::None;
            }
            break;
        }
        case DragKind::DrawNewBox: {
            etch::set_cursor(etch::Cursor::Crosshair);
            if (ptr_valid) {
                const etch::Vec2 p = local_to_page(ptr_local);
                draw_curr_page_ = {
                    clampf(p.x, 0.0f, dom_w),
                    clampf(p.y, 0.0f, dom_h),
                };
            }
            if (!left_down || left_just_released) {
                const int x0 = static_cast<int>(std::lround(std::min(draw_start_page_.x, draw_curr_page_.x)));
                const int y0 = static_cast<int>(std::lround(std::min(draw_start_page_.y, draw_curr_page_.y)));
                const int x1 = static_cast<int>(std::lround(std::max(draw_start_page_.x, draw_curr_page_.x)));
                const int y1 = static_cast<int>(std::lround(std::max(draw_start_page_.y, draw_curr_page_.y)));
                if ((x1 - x0) >= 12 && (y1 - y0) >= 12) {
                    out.new_box_drawn = true;
                    out.drawn_bbox = {x0, y0, x1 - x0, y1 - y0};
                    if (fx && ptr_valid) {
                        fx->trigger(SakugaBurstKind::ClickSpark, ptr_screen, {bounds.w, bounds.h}, palette);
                    }
                }
                drag_kind_ = DragKind::None;
            }
            break;
        }
        case DragKind::None: {
            if (canvas_hovered && ptr_valid) {
                if (tool == CanvasTool::Pan || space_held) {
                    etch::set_cursor(etch::Cursor::Move);
                } else if (near_split_blade(ptr_local)) {
                    etch::set_cursor(etch::Cursor::ResizeEW);
                } else if (tool == CanvasTool::DrawBox) {
                    etch::set_cursor(etch::Cursor::Crosshair);
                } else if (hover_resize_handle) {
                    etch::set_cursor(etch::Cursor::ResizeNWSE);
                } else if (hovered_node_idx >= 0) {
                    etch::set_cursor(etch::Cursor::Hand);
                }
            }
            break;
        }
    }

    prev_left_down_ = left_down;
    prev_pan_btn_down_ = pan_btn_down;

    etch::draw_rect({
        .rect = {page_rect.x + 5.0f, page_rect.y + 5.0f, page_rect.w, page_rect.h},
        .fill = palette.offset_shadow,
        .radius = etch::Corners::all(4.0f),
    });

    if (needs_upload_flush_) {
        etch::flush_texture_uploads(ctx);
        needs_upload_flush_ = false;
    }

    if (stage_shader_ != 0u) {
        const uint32_t surf_w = clamp_surface_dim(page_rect.w, 64u, 2048u);
        const uint32_t surf_h = clamp_surface_dim(page_rect.h, 64u, 2048u);
        const float aspect = static_cast<float>(surf_w) / std::max(static_cast<float>(surf_h), 1.0f);

        float loupe_u = 0.5f;
        float loupe_v = 0.5f;
        float loupe_rad = 0.0f;
        float loupe_zoom = 2.6f;
        if (loupe_enabled && ptr_valid && page_rect.contains(ptr_local)) {
            loupe_u = clampf((ptr_local.x - page_rect.x) / std::max(page_rect.w, 1.0f), 0.0f, 1.0f);
            loupe_v = clampf((ptr_local.y - page_rect.y) / std::max(page_rect.h, 1.0f), 0.0f, 1.0f);
            loupe_rad = 0.145f;
        }

        float shader_mode = 0.0f;
        switch (view_mode) {
            case StageViewMode::Final:       shader_mode = 0.0f; break;
            case StageViewMode::Raw:         shader_mode = 1.0f; break;
            case StageViewMode::CleanZ0:     shader_mode = 1.0f; break;
            case StageViewMode::Split:       shader_mode = 2.0f; break;
            case StageViewMode::OpticalDiff: shader_mode = 3.0f; break;
        }
        const etch::LoadedTexture& slot0_tex = (view_mode == StageViewMode::CleanZ0 && clean_tex_) ? clean_tex_ : raw_tex_;

        const bool preview = desc.use_preview && preview_tex_;
        if (preview != last_preview_) { last_preview_ = preview; ++stage_rev_; }
        const auto& composite = preview ? preview_tex_ : comp_tex_;
        const std::array<float, 16> cur_params = {
            shader_mode, split_pos_, slash_tilt, scan_progress_,
            loupe_u, loupe_v, loupe_rad, loupe_zoom,
            palette.dark ? 0.0f : 1.0f, 0.85f, pulse_time_, aspect,
            slot0_tex ? 1.0f : 0.0f, composite ? 1.0f : 0.0f, border_flash_, static_cast<float>(view_mode),
        };
        bool params_changed = (surf_w != last_surf_w_ || surf_h != last_surf_h_);
        if (!params_changed) {
            for (size_t i = 0u; i < 16u; ++i) {
                if (std::fabs(cur_params[i] - last_params_[i]) > 1e-4f) {
                    params_changed = true;
                    break;
                }
            }
        }
        if (params_changed) {
            last_surf_w_ = surf_w;
            last_surf_h_ = surf_h;
            last_params_ = cur_params;
            ++stage_rev_;
        }

        etch::ShaderSurfaceEvalDesc eval = {};
        eval.width = surf_w;
        eval.height = surf_h;
        eval.revision = stage_rev_;
        eval.enabled = true;
        eval.textures[0] = slot0_tex ? slot0_tex.texture : fallback_tex_.texture;
        eval.textures[1] = composite ? composite.texture : fallback_tex_.texture;
        eval.params[0] = {cur_params[0], cur_params[1], cur_params[2], cur_params[3]};
        eval.params[1] = {cur_params[4], cur_params[5], cur_params[6], cur_params[7]};
        eval.params[2] = {cur_params[8], cur_params[9], cur_params[10], cur_params[11]};
        eval.params[3] = {cur_params[12], cur_params[13], cur_params[14], cur_params[15]};

        SDL_GPUTexture* stage_tex = etch::eval_shader_surface(ctx, stage_shader_, eval);
        if (stage_tex) {
            etch::draw_image({
                .texture = stage_tex,
                .rect = page_rect,
                .tint = etch::Color::white(),
                .radius = 4.0f,
                .foreground = false,
            });
        }
    }

    if (dom && desc.draft && view_mode == StageViewMode::Final)
        draw_draft_(*dom, *desc.draft, page_rect, sx_page_to_local, sy_page_to_local, fonts);

    etch::draw_rect({
        .rect = page_rect,
        .fill = etch::Color::transparent(),
        .radius = etch::Corners::all(4.0f),
        .border_color = palette.dark ? palette.border_strong : palette.ink,
        .border_width = 2.0f,
        .foreground = true,
    });

    if (view_mode == StageViewMode::Split) {
        const bool grip_hot = (drag_kind_ == DragKind::SplitCurtain) || near_split_blade(ptr_local);
        const float pill_y = page_rect.y + 12.0f;

        auto draw_split_pill = [&](float px, etch::Str label, etch::Color accent) noexcept {
            const float pw = 56.0f;
            const float ph = 22.0f;
            etch::draw_rect({
                .rect = {px + 2.0f, pill_y + 2.0f, pw, ph},
                .fill = palette.offset_shadow,
                .radius = etch::Corners::all(6.0f),
                .foreground = true,
            });
            etch::draw_rect({
                .rect = {px, pill_y, pw, ph},
                .fill = palette.dark ? palette.elevated : palette.ink,
                .radius = etch::Corners::all(6.0f),
                .border_color = accent,
                .border_width = 1.5f,
                .foreground = true,
            });
            etch::draw_text({
                .text = label,
                .pos = {px + pw * 0.5f, pill_y + ph * 0.5f},
                .font_id = (ui_lang == UiLang::Zh) ? fonts.bold : fonts.mono,
                .size = (ui_lang == UiLang::Zh) ? 11.0f : 10.5f,
                .color = etch::Color::white(),
                .align_x = etch::AlignX::Center,
                .align_y = etch::AlignY::Center,
                .foreground = true,
            });
        };

        if (split_pos_ > 0.14f) {
            draw_split_pill(page_rect.x + 12.0f, tr(ui_lang, "原图", "RAW"), palette.cyan);
        }
        if (split_pos_ < 0.86f) {
            draw_split_pill(page_rect.x + page_rect.w - 68.0f, tr(ui_lang, "成图", "FINAL"), palette.impact);
        }

        const float gx = split_grip_local.x;
        const float gy = split_grip_local.y;
        const float gw = grip_hot ? 30.0f : 26.0f;
        const float gh = grip_hot ? 40.0f : 36.0f;
        etch::draw_rect({
            .rect = {gx - gw * 0.5f + 2.0f, gy - gh * 0.5f + 2.0f, gw, gh},
            .fill = with_alpha(palette.ink, 160u),
            .radius = etch::Corners::all(gw * 0.5f),
            .foreground = true,
        });
        etch::draw_rect({
            .rect = {gx - gw * 0.5f, gy - gh * 0.5f, gw, gh},
            .fill = grip_hot ? palette.impact : palette.surface,
            .radius = etch::Corners::all(gw * 0.5f),
            .border_color = grip_hot ? etch::Color::white() : palette.ink,
            .border_width = 2.0f,
            .foreground = true,
        });
        const etch::Color chev_col = grip_hot ? etch::Color::white() : palette.ink;
        etch::draw_line({.from = {gx - 4.0f, gy - 5.0f}, .to = {gx - 8.5f, gy}, .color = chev_col, .thickness = 1.8f, .foreground = true});
        etch::draw_line({.from = {gx - 8.5f, gy}, .to = {gx - 4.0f, gy + 5.0f}, .color = chev_col, .thickness = 1.8f, .foreground = true});
        etch::draw_line({.from = {gx + 4.0f, gy - 5.0f}, .to = {gx + 8.5f, gy}, .color = chev_col, .thickness = 1.8f, .foreground = true});
        etch::draw_line({.from = {gx + 8.5f, gy}, .to = {gx + 4.0f, gy + 5.0f}, .color = chev_col, .thickness = 1.8f, .foreground = true});
    }

    if (show_flow_dag && dom && dom->nodes.size() >= 2u) {
        std::vector<size_t> order(dom->nodes.size());
        std::iota(order.begin(), order.end(), 0u);
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return dom->nodes[a].reading_order < dom->nodes[b].reading_order;
        });

        for (size_t e = 0u; e + 1u < order.size(); ++e) {
            const size_t ia = order[e];
            const size_t ib = order[e + 1u];
            const std::array<int, 4> bba = ((drag_kind_ == DragKind::MoveNode || drag_kind_ == DragKind::ResizeNode) && drag_node_idx_ == ia)
                ? live_bbox_ : dom->nodes[ia].bbox;
            const std::array<int, 4> bbb = ((drag_kind_ == DragKind::MoveNode || drag_kind_ == DragKind::ResizeNode) && drag_node_idx_ == ib)
                ? live_bbox_ : dom->nodes[ib].bbox;
            const etch::Rect ra = bbox_to_local(bba);
            const etch::Rect rb = bbox_to_local(bbb);
            const etch::Vec2 p0 = {ra.x + ra.w * 0.5f, ra.y + ra.h * 0.5f};
            const etch::Vec2 p2 = {rb.x + rb.w * 0.5f, rb.y + rb.h * 0.5f};

            const etch::Vec2 d = {p2.x - p0.x, p2.y - p0.y};
            const float dist = std::hypot(d.x, d.y);
            if (dist < 4.0f) continue;

            const float bow = std::clamp(dist * 0.16f, 16.0f, 64.0f);
            const etch::Vec2 perp = {-d.y / dist, d.x / dist};
            const etch::Vec2 p1 = {
                (p0.x + p2.x) * 0.5f + perp.x * bow,
                (p0.y + p2.y) * 0.5f + perp.y * bow,
            };

            etch::draw_bezier({
                .p0 = p0,
                .p1 = p1,
                .p2 = p2,
                .cubic = false,
                .color_start = with_alpha(palette.primary, 220u),
                .color_end = with_alpha(palette.impact, 235u),
                .thickness = 2.25f,
                .glow_color = with_alpha(palette.impact, 110u),
                .glow_px = 5.5f,
                .foreground = true,
            });

            const float pulse_t = std::fmod(pulse_time_ * 0.55f + static_cast<float>(e) * 0.29f + 0.35f, 1.0f);
            const etch::Vec2 dot = eval_quad_bezier(p0, p1, p2, pulse_t);
            etch::draw_ring({
                .center = dot,
                .radius = 6.0f,
                .thickness = 1.6f,
                .color = with_alpha(palette.impact, 200u),
                .glow_color = with_alpha(palette.impact, 110u),
                .glow_px = 4.0f,
                .foreground = true,
            });
            etch::draw_rect({
                .rect = {dot.x - 3.5f, dot.y - 3.5f, 7.0f, 7.0f},
                .fill = etch::Color::white(),
                .radius = etch::Corners::all(3.5f),
                .border_color = palette.impact,
                .border_width = 1.5f,
                .foreground = true,
            });

            const etch::Vec2 tip = eval_quad_bezier(p0, p1, p2, 0.86f);
            const etch::Vec2 tan = eval_quad_tangent(p0, p1, p2, 0.86f);
            const float tlen = std::max(std::hypot(tan.x, tan.y), 1e-4f);
            const etch::Vec2 dir = {tan.x / tlen, tan.y / tlen};
            const etch::Vec2 side = {-dir.y, dir.x};
            const float aw = 9.0f;
            const etch::Vec2 wing_l = {tip.x - dir.x * aw + side.x * (aw * 0.55f), tip.y - dir.y * aw + side.y * (aw * 0.55f)};
            const etch::Vec2 wing_r = {tip.x - dir.x * aw - side.x * (aw * 0.55f), tip.y - dir.y * aw - side.y * (aw * 0.55f)};
            etch::draw_line({.from = wing_l, .to = tip, .color = palette.impact, .thickness = 2.4f, .foreground = true});
            etch::draw_line({.from = wing_r, .to = tip, .color = palette.impact, .thickness = 2.4f, .foreground = true});
        }
    }

    if (show_boxes && dom) {
        const int active_sel = out.selected_node_index;
        for (size_t i = 0u; i < dom->nodes.size(); ++i) {
            const TextNodeView& node = dom->nodes[i];
            const bool is_selected = (static_cast<int>(i) == active_sel);
            const bool is_hovered = (static_cast<int>(i) == hovered_node_idx);
            const bool is_dragging_this =
                ((drag_kind_ == DragKind::MoveNode || drag_kind_ == DragKind::ResizeNode) && drag_node_idx_ == i);

            const std::array<int, 4>& bb = is_dragging_this ? live_bbox_ : node.bbox;
            const etch::Rect nr = bbox_to_local(bb);
            if (nr.w < 2.0f || nr.h < 2.0f) continue;

            etch::Color stroke = palette.primary;
            if (is_selected) stroke = palette.impact;
            else if (node.uncertainty.needs_review) stroke = palette.amber;
            else if (node.keep_original) stroke = palette.emerald;
            else if (is_hovered) stroke = palette.cyan;

            // Do not tint the artwork or lettering under selection handles.
            etch::draw_rect({
                .rect = nr,
                .fill = etch::Color::transparent(),
                .radius = etch::Corners::all(4.0f),
                .border_color = stroke,
                .border_width = is_selected ? 2.2f : (is_hovered ? 2.0f : 1.5f),
                .foreground = true,
            });

            if (is_selected) {
                draw_crop_brackets(nr, palette.dark ? etch::Color::white() : palette.ink, 11.0f, 2.0f, 5.0f);

                etch::draw_border_beam({
                    .rect = {nr.x - 1.5f, nr.y - 1.5f, nr.w + 3.0f, nr.h + 3.0f},
                    .radius = etch::Corners::all(5.0f),
                    .beam = {
                        .color = palette.impact,
                        .base_color = with_alpha(palette.primary, 140u),
                        .width = 2.2f,
                        .angle_rad = pulse_time_ * 2.2f,
                        .sweep_fraction = 0.28f,
                        .glow_px = 4.5f,
                        .speed = has_fx_motion ? 1.4f : 0.0f,
                        .beam_active = has_fx_motion,
                        .symmetric_dual = true,
                    },
                    .foreground = true,
                });

                const etch::Rect handle = {nr.x + nr.w - 5.5f, nr.y + nr.h - 5.5f, 11.0f, 11.0f};
                etch::draw_rect({
                    .rect = handle,
                    .fill = palette.impact,
                    .radius = etch::Corners::all(2.5f),
                    .border_color = etch::Color::white(),
                    .border_width = 1.6f,
                    .foreground = true,
                });
            }

            const float badge_d = 21.0f;
            const etch::Rect badge_r = {nr.x - 9.0f, nr.y - 9.0f, badge_d, badge_d};
            etch::draw_rect({
                .rect = {badge_r.x + 1.5f, badge_r.y + 1.5f, badge_d, badge_d},
                .fill = with_alpha(palette.ink, 150u),
                .radius = etch::Corners::all(badge_d * 0.5f),
                .foreground = true,
            });
            etch::draw_rect({
                .rect = badge_r,
                .fill = stroke,
                .radius = etch::Corners::all(badge_d * 0.5f),
                .border_color = etch::Color::white(),
                .border_width = 1.6f,
                .foreground = true,
            });
            char num_buf[16] = {};
            const int n = std::snprintf(num_buf, sizeof(num_buf), "%d",
                                        display_reading_order(*dom, i));
            if (n > 0) {
                etch::draw_text({
                    .text = etch::Str{num_buf, static_cast<uint32_t>(n), false},
                    .pos = {badge_r.x + badge_d * 0.5f, badge_r.y + badge_d * 0.5f},
                    .font_id = fonts.mono,
                    .size = 10.5f,
                    .color = etch::Color::white(),
                    .align_x = etch::AlignX::Center,
                    .align_y = etch::AlignY::Center,
                    .foreground = true,
                });
            }
        }
    }

    if (drag_kind_ == DragKind::DrawNewBox) {
        const int x0 = static_cast<int>(std::lround(std::min(draw_start_page_.x, draw_curr_page_.x)));
        const int y0 = static_cast<int>(std::lround(std::min(draw_start_page_.y, draw_curr_page_.y)));
        const int x1 = static_cast<int>(std::lround(std::max(draw_start_page_.x, draw_curr_page_.x)));
        const int y1 = static_cast<int>(std::lround(std::max(draw_start_page_.y, draw_curr_page_.y)));
        const etch::Rect mr = bbox_to_local({x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0)});

        etch::draw_rect({
            .rect = mr,
            .fill = with_alpha(palette.impact, 40u),
            .radius = etch::Corners::all(4.0f),
            .border_color = palette.impact,
            .border_width = 2.0f,
            .foreground = true,
        });
        draw_crop_brackets(mr, palette.impact, 10.0f, 2.0f, 4.0f);

        char dim_buf[40] = {};
        const int dn = std::snprintf(dim_buf, sizeof(dim_buf), "%dx%d px", x1 - x0, y1 - y0);
        if (dn > 0) {
            const float pill_w = 78.0f;
            const float pill_h = 20.0f;
            const float px = mr.x;
            const float py = std::max(6.0f, mr.y - pill_h - 6.0f);
            etch::draw_rect({
                .rect = {px, py, pill_w, pill_h},
                .fill = palette.ink,
                .radius = etch::Corners::all(5.0f),
                .border_color = palette.impact,
                .border_width = 1.2f,
                .foreground = true,
            });
            etch::draw_text({
                .text = etch::Str{dim_buf, static_cast<uint32_t>(dn), false},
                .pos = {px + pill_w * 0.5f, py + pill_h * 0.5f},
                .font_id = fonts.mono,
                .size = 10.5f,
                .color = etch::Color::white(),
                .align_x = etch::AlignX::Center,
                .align_y = etch::AlignY::Center,
                .foreground = true,
            });
        }
    }

    if (desc.eyedropper && desc.eyedropper->rgba && desc.eyedropper->width && desc.eyedropper->height &&
        canvas_hovered && ptr_valid && page_rect.contains(ptr_local)) {
        etch::set_cursor(etch::Cursor::Crosshair);
        const auto& image = *desc.eyedropper;
        const auto x = std::min(image.width - 1, uint32_t((ptr_local.x - page_rect.x) * image.width / page_rect.w));
        const auto y = std::min(image.height - 1, uint32_t((ptr_local.y - page_rect.y) * image.height / page_rect.h));
        const auto* rgb = image.rgba + 4 * (size_t(y) * image.width + x);
        if (left_just_pressed) out.sample = std::array<int, 4>{rgb[0], rgb[1], rgb[2], 255};
        const float bx = ptr_local.x + (ptr_local.x + 116 < bounds.w ? 14 : -114);
        const float by = ptr_local.y + (ptr_local.y > 48 ? -42 : 14);
        etch::draw_rect({.rect = {bx, by, 100, 30}, .fill = palette.surface, .radius = etch::Corners::all(6),
                         .border_color = palette.ink, .border_width = 1, .foreground = true});
        etch::draw_rect({.rect = {bx + 5, by + 5, 20, 20}, .fill = etch::Color::rgba8(rgb[0], rgb[1], rgb[2]),
                         .radius = etch::Corners::all(4), .border_color = palette.border, .border_width = 1, .foreground = true});
        char hex[12];
        std::snprintf(hex, sizeof(hex), "#%02X%02X%02X", rgb[0], rgb[1], rgb[2]);
        etch::draw_text({.text = etch::str_cstr(hex), .pos = {bx + 31, by + 15}, .font_id = fonts.mono,
                         .size = 12, .color = palette.ink, .align_y = etch::AlignY::Center, .foreground = true});
    }

    if (anim_active) {
        etch::request_redraw(ctx);
    }

    etch::end_box();
    return out;
}

}
