#include "manga_canvas.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace prismt {
namespace {
// The interactive pass uses the UI font and rectangular bounds. The engine
// replaces it with the actual font, lettering domain, warp and occluders.
struct Line {
    size_t begin, end;
    float advance;
    float start = 0, axis = 0;
};
struct Glyph {
    std::string_view text;
    float advance;
};

etch::Color ink(const std::array<int, 4>& rgba, double alpha) {
    return etch::Color::rgba8(uint8_t(rgba[0]), uint8_t(rgba[1]), uint8_t(rgba[2]),
                             uint8_t(std::clamp(rgba[3] * alpha, 0., 255.)));
}

// For lettering laid over the art, keep the existing line anchors where possible.
// Glyph coordinates are relative to the node's patch, not the full page.
bool anchored_lines(const JsonValue& raw, const TextNodeView& node, const std::vector<Glyph>& glyphs,
                    float tracking, float zoom, float along, float cross, std::vector<Line>& lines, float& size) {
    const auto& style = node.style;
    const auto& layout = raw.at("layout");
    const auto& placed = layout.at("glyphs");
    const auto& roi = raw.at("patches").at("roi");
    if (style.leading_em > 0 || raw.at("style").get_double("leading_em") > 0 ||
        style.orientation != raw.at("style").at("orientation").as_string_ref() ||
        node.target_text != raw.at("target_text").as_string_ref() || node.target_text.empty() ||
        node.target_text.find('\n') != std::string::npos || placed.size() != glyphs.size() || roi.size() != 4)
        return false;
    const bool vertical = style.orientation == "vertical";
    const float dx = float(roi.at(0).as_int() - node.bbox[0]);
    const float dy = float(roi.at(1).as_int() - node.bbox[1]);
    std::vector<Line> anchored;
    float fit = size;
    size_t cursor = 0;
    for (const auto& s : layout.at("lines").as_array()) {
        const auto& str = s.as_string_ref();
        const auto count = std::count_if(str.begin(), str.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
        if (!count || cursor + count > glyphs.size()) return false;
        const auto& first = placed.at(cursor);
        const float x = dx + float(first.get_double("x")), y = dy + float(first.get_double("y"));
        const float start = zoom * (vertical ? y : x);
        const float axis = zoom * (vertical ? x + float(first.get_double("w")) / 2 : y + float(first.get_double("h")) / 2);
        if (start < 0 || start >= along || axis <= 0 || axis >= cross) return false;
        Line line{cursor, cursor + count, tracking * float(count - 1), start, axis};
        for (; cursor < line.end; ++cursor) line.advance += glyphs[cursor].advance;
        if (line.advance <= 0) return false;
        fit = std::min(fit, (along - start) / line.advance);
        if (!anchored.empty()) fit = std::min(fit, std::abs(axis - anchored.back().axis));
        anchored.push_back(line);
    }
    if (cursor != glyphs.size() || anchored.empty() || fit < 1) return false;
    size = fit;
    lines = std::move(anchored);
    return true;
}

void draw_estimate(const JsonValue& raw, const TextNodeView& n, const etch::Rect& box, float zoom, const StudioFonts& fonts) {
    const auto& style = n.style;
    const auto& text = n.has_translation() ? n.target_text : n.source_text;
    if (text.empty() || box.w <= 0 || box.h <= 0) return;
    const bool vertical = style.orientation == "vertical";
    const float along = vertical ? box.h : box.w, cross = vertical ? box.w : box.h;
    const float tracking = float(style.tracking_em == -1 ? .04 : style.tracking_em);
    const float pitch = float(style.leading_em > 0 ? style.leading_em : 1.22);
    const auto face = style.font_weight >= 600 ? fonts.bold : fonts.sans;
    const auto automatic = n.layout_font_size > 0 ? n.layout_font_size : style.source_font_size_px;
    float size = float(style.size_override_px > 0 ? style.size_override_px : automatic) * zoom;
    if (size <= 0) size = std::min(along, cross);
    size = std::min({size, along, cross});
    std::vector<Glyph> glyphs;
    const std::string_view input(text);
    for (size_t i = 0; i < input.size();) {
        const size_t start = i++;
        while (i < input.size() && (uint8_t(input[i]) & 0xc0) == 0x80) ++i;
        const auto ch = input.substr(start, i - start);
        if (ch == "\r") continue;
        const float advance = vertical || ch == "\n" ? 1.f : etch::measure_text(str_sv(ch), face, 32.f).x / 32.f;
        glyphs.push_back({ch, advance});
    }
    std::vector<Line> lines;
    auto wrap = [&](float em) {
        lines.clear();
        Line current{};
        for (size_t i = 0; i < glyphs.size(); ++i) {
            const auto& g = glyphs[i];
            const bool newline = g.text == "\n";
            if (newline || (i > current.begin && (current.advance + tracking + g.advance) * em > along)) {
                lines.push_back(current);
                current = {i + newline, i + newline, 0};
                if (newline) continue;
            }
            current.advance += (i == current.begin ? 0 : tracking) + g.advance;
            current.end = i + 1;
        }
        lines.push_back(current);
        return em * (1.f + float(lines.size() - 1) * pitch);
    };
    const bool anchored = anchored_lines(raw, n, glyphs, tracking, zoom, along, cross, lines, size);
    if (!anchored && wrap(size) > cross) {
        float lo = 0, hi = size;
        for (int i = 0; i < 12; ++i) {
            const float mid = (lo + hi) * .5f;
            if (wrap(mid) > cross) hi = mid;
            else lo = mid;
        }
        size = lo;
    }
    if (size < 1) return;
    const float extent = anchored ? 0 : wrap(size);
    const float align = style.text_align == "start" ? 0.f : style.text_align == "end" ? 1.f : .5f;
    const auto fill = ink(style.fg_color_rgba, style.blend_alpha);
    const auto outline = ink(style.outline_color_rgba, style.blend_alpha);
    const float radius = std::min(size * .25f, zoom * float(style.outline_width_px));
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        float pen = anchored && style.text_align == "auto" ? line.start : (along - line.advance * size) * align;
        const float baseline = anchored ? std::clamp(vertical ? cross - line.axis : line.axis, size * .5f, cross - size * .5f)
                                        : (cross - extent + size) * .5f + float(i) * pitch * size;
        for (size_t j = line.begin; j < line.end; ++j) {
            const auto& g = glyphs[j];
            const float center = pen + size * g.advance * .5f;
            const float x = box.x + (vertical ? cross - baseline : center);
            const float y = box.y + (vertical ? center : baseline);
            const auto draw = [&](float dx, float dy, etch::Color color) {
                etch::draw_text({.text = str_sv(g.text), .pos = {x + dx, y + dy}, .font_id = face,
                                 .size = size, .color = color, .align_x = etch::AlignX::Center, .align_y = etch::AlignY::Center});
            };
            if (radius > 0 && outline.a) {
                draw(-radius, 0, outline); draw(radius, 0, outline);
                draw(0, -radius, outline); draw(0, radius, outline);
            }
            draw(0, 0, fill);
            pen += size * (g.advance + tracking);
        }
    }
}
} // namespace

void MangaCanvas::draw_draft_(const PageDomModel& dom, const std::map<size_t, TextNodeView>& edits, etch::Rect page,
                              float sx, float sy, const StudioFonts& fonts) const {
    for (const auto& [index, n] : edits) {
        const auto& plate = n.keep_original ? raw_tex_ : clean_tex_;
        if (!plate) continue;
        const auto& b = n.bbox;
        const etch::Rect box{page.x + b[0] * sx, page.y + b[1] * sy, b[2] * sx, b[3] * sy};
        if (box.w <= 0 || box.h <= 0) continue;
        etch::draw_image({.texture = plate.texture, .rect = box,
                          .uv_rect = {b[0] * sx / page.w, b[1] * sy / page.h, box.w / page.w, box.h / page.h}});
        if (!n.keep_original) draw_estimate(dom.raw_dom.at("nodes").at(index), n, box, std::min(sx, sy), fonts);
    }
}
} // namespace prismt
