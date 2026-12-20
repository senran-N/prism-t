#include "panel_controls.h"

#include <SDL3/SDL_keycode.h>
#include <charconv>
#include <cmath>

namespace prismt {
namespace {
using RGBA = std::array<int, 4>;
using namespace panel_controls;

etch::Color color(const RGBA& c) {
    return etch::Color::rgba8(uint8_t(c[0]), uint8_t(c[1]), uint8_t(c[2]), uint8_t(c[3]));
}

// Use display-space HSV throughout, including the picker texture. Linear-light
// interpolation between the corners would display the wrong color at the cursor.
RGBA hsv(float hue, float s, float v, int alpha = 255) {
    auto component = [&](float offset) {
        float k = std::fmod(offset + hue * 6, 6.f);
        return int(std::lround(255 * v * (1 - s * std::clamp(std::min(k, 4 - k), 0.f, 1.f))));
    };
    return {component(5), component(3), component(1), alpha};
}

void sync_hsv(const RGBA& c, float& hue, float& s, float& v) {
    const int hi = std::max({c[0], c[1], c[2]}), lo = std::min({c[0], c[1], c[2]});
    const float delta = float(hi - lo);
    v = hi / 255.f;
    if (hi) s = delta / hi;
    if (!delta) return; // Keep hue while crossing gray or black.
    const float sector = hi == c[0] ? (c[1] - c[2]) / delta :
                         hi == c[1] ? 2 + (c[2] - c[0]) / delta : 4 + (c[0] - c[1]) / delta;
    hue = (sector < 0 ? sector + 6 : sector) / 6;
}

bool parse_hex(std::string_view text, RGBA& out) {
    if (text.starts_with('#')) text.remove_prefix(1);
    if (text.size() != 6 && text.size() != 8) return false;
    unsigned value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return false;
    if (text.size() == 8) { out[3] = value & 255; value >>= 8; }
    out[0] = (value >> 16) & 255; out[1] = (value >> 8) & 255; out[2] = value & 255;
    return true;
}

void checker(float x, float y, float w, float h) {
    const float cell = h / 3;
    etch::draw_rect({.rect = {x, y, w, h}, .fill = etch::Color::white()});
    for (int row = 0; row < 3; ++row)
        for (float i = (row % 2) * cell; i < w; i += 2 * cell)
            etch::draw_rect({.rect = {x + i, y + row * cell, std::min(w - i, cell), cell},
                             .fill = etch::Color::rgb_hex(0xc7c7d4)});
}

void marker(float x, float y, float w, float h, etch::Color fill) {
    etch::draw_rect({.rect = {x - 1, y - 1, w + 2, h + 2}, .fill = etch::Color::black(),
                     .radius = etch::Corners::all(h / 2 + 1)});
    etch::draw_rect({.rect = {x, y, w, h}, .fill = fill, .radius = etch::Corners::all(h / 2),
                     .border_color = etch::Color::white(), .border_width = 2});
}
} // namespace

void StudioApp::render_ink_picker_(const TextNodeView& node) {
    using namespace panel_controls;
    auto& picker = picker_;
    auto& draft = state_.node_draft;
    const auto lang = state_.ui_lang;
    const auto& p = palette_;
    const auto tab = [&](bool outline, etch::Str title, const RGBA& rgba) {
        const auto id = etch::id(outline ? "ink_outline" : "ink_fill");
        const bool chosen = picker.outline == outline;
        etch::begin_box({.id = id, .width = etch::Sizing::grow(), .height = etch::Sizing::fixed(30),
                         .padding = etch::Padding::xy(8, 0), .gap = 6, .align_y = etch::AlignY::Center,
                         .background = chosen ? p.subtle_tint : p.surface,
                         .border_color = etch::focused(id) ? p.impact : chosen ? p.primary : p.border_strong,
                         .border_width = 1, .radius = etch::Corners::all(6), .focusable = true});
        if (etch::hovered(id)) etch::set_cursor(etch::Cursor::Hand);
        if (etch::button_behavior(id, title) && !chosen) {
            picker.outline = outline;
            picker.sampling = false;
            picker.node = 0;
            etch::request_redraw(ctx_);
        }
        checker(8, 6, 22, 18);
        etch::draw_rect({.rect = {8, 6, 22, 18}, .fill = color(rgba), .border_color = p.border_strong, .border_width = 1});
        etch::box({.width = etch::Sizing::fixed(22)});
        etch::text(title, {.color = chosen ? p.primary : p.ink_secondary, .font_size_px = 12, .font_id = fonts_.bold});
        etch::end_box();
    };
    etch::begin_box({.width = etch::Sizing::grow(), .gap = 6});
    tab(false, tr(lang,"文字色", "Fill"), draft.fg_rgba);
    tab(true, tr(lang,"描边色", "Stroke"), draft.outline_rgba);
    etch::end_box();

    const bool outline = picker.outline;
    const auto& current = outline ? draft.outline_rgba : draft.fg_rgba;
    const auto& original = outline ? node.style.outline_color_rgba : node.style.fg_color_rgba;
    const uint32_t owner = etch::id(outline ? "stroke" : "fill", draft.input_id());
    const bool switched = owner != picker.node;
    if (switched) {
        picker.node = owner;
        picker.sampling = false;
        picker.hue = picker.saturation = 0;
    }
    if (switched || current != picker.last) sync_hsv(current, picker.hue, picker.saturation, picker.value);
    auto apply = [&](RGBA next, bool from_hsv = false) {
        if (!from_hsv) sync_hsv(next, picker.hue, picker.saturation, picker.value);
        draft.set_color(outline, next);
        picker.sampling = false;
        etch::request_redraw(ctx_);
    };
    auto& h = picker.hue;
    auto& s = picker.saturation;
    auto& v = picker.value;
    constexpr int res = 256;
    if (!picker.spectrum) {
        std::array<etch::Color, 361> colors;
        for (int i = 0; i <= 360; ++i) colors[i] = color(hsv(i / 360.f, 1, 1));
        picker.spectrum = etch::create_texture_rgba(ctx_, {.rgba_pixels = colors.data(), .width = 1, .height = 361});
    }
    if (!picker.plane || h != picker.texture_hue) {
        std::vector<etch::Color> pixels(res * res);
        const auto top = hsv(h, 1, 1);
        for (int y = 0; y < res; ++y) {
            const int brightness = 255 - y;
            for (int x = 0; x < res; ++x) {
                auto channel = [&](int c) { return uint8_t((brightness * (65025 - x * (255 - c)) + 32512) / 65025); };
                pixels[y * res + x] = etch::Color::rgba8(channel(top[0]), channel(top[1]), channel(top[2]));
            }
        }
        if (!picker.plane) picker.plane = etch::create_texture_rgba(ctx_, {.rgba_pixels = pixels.data(), .width = res, .height = res});
        else etch::update_texture_rgba(ctx_, picker.plane.texture, res, res, pixels.data());
        picker.texture_hue = h;
    }
    constexpr float height = 148;
    etch::begin_box({.width = etch::Sizing::grow(), .gap = 9});
    for (bool hue : {false, true}) {
        const auto id = etch::id(hue ? "ink_hue" : "ink_sv");
        etch::begin_box({.id = id, .width = hue ? etch::Sizing::fixed(22) : etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(height), .focusable = true});
        const auto b = etch::element_bounds(id);
        const float w = b.w;
        const auto label = hue ? tr(lang, "色相", "Hue") : tr(lang, "饱和度与明度", "Saturation and brightness");
        etch::set_a11y_override({.element_id = id, .role = etch::A11yRole::Slider, .label = label, .has_role = true, .has_label = true});
        if (etch::hovered(id)) etch::set_cursor(etch::Cursor::Crosshair);
        bool moved = false;
        if (etch::pressed(id) && w > 1 && b.h > 1 && std::isfinite(etch::pointer_pos().x) && std::isfinite(etch::pointer_pos().y)) {
            const auto ptr = etch::pointer_pos();
            const float y = std::clamp((ptr.y - b.y) / b.h, 0.f, 1.f);
            if (hue) h = y;
            else { s = std::clamp((ptr.x - b.x) / w, 0.f, 1.f); v = 1 - y; }
            moved = true;
        } else if (etch::focused(id)) {
            const int dx = int(etch::key_pressed(SDLK_RIGHT, true)) - int(etch::key_pressed(SDLK_LEFT, true));
            const int dy = int(etch::key_pressed(SDLK_DOWN, true)) - int(etch::key_pressed(SDLK_UP, true));
            if (hue) h = std::clamp(h + (dy + dx) / 360.f, 0.f, 1.f);
            else { s = std::clamp(s + dx / 255.f, 0.f, 1.f); v = std::clamp(v - dy / 255.f, 0.f, 1.f); }
            moved = dx || dy;
        }
        if (moved) apply(hsv(h, s, v, current[3] ? current[3] : 255), true);
        const auto texture = hue ? picker.spectrum : picker.plane;
        if (w > 12 && texture) {
            etch::draw_image({.texture = texture.texture, .rect = {0, 0, w, height}, .radius = 5});
            if (hue) marker(-1, std::clamp(h * height - 3, 0.f, height - 6), w + 2, 6, color(hsv(h, 1, 1)));
            else marker(std::clamp(s*w - 5, 0.f, w - 10), std::clamp((1-v)*height - 5, 0.f, height - 10), 10, 10, color(hsv(h,s,v)));
        }
        etch::end_box();
    }
    etch::end_box();

    etch::begin_box({.width = etch::Sizing::grow(), .gap = 6, .align_y = etch::AlignY::Center});
    const auto hex_id = etch::id("ink_hex", owner);
    if (switched || !etch::focused(hex_id))
        std::snprintf(picker.hex, sizeof(picker.hex), "#%02X%02X%02X", current[0], current[1], current[2]);
    auto field = styled_input_desc(hex_id, picker.hex, sizeof(picker.hex), etch::str_lit("#RRGGBB"), p, fonts_, 27);
    field.font_id = fonts_.mono;
    field.padding = etch::Padding::xy(6, 4);
    field.disable_autocorrect = true;
    RGBA checked = current;
    if (etch::focused(hex_id) && !parse_hex(picker.hex, checked)) field.focus_border_color = p.danger;
    const auto input = etch::text_input(field);
    field.focus_border_color = p.impact;
    etch::set_tooltip(hex_id, etch::str_lit("HEX · #RRGGBB / #RRGGBBAA"));
    RGBA next = current;
    if (input.changed && parse_hex(picker.hex, next)) {
        const size_t digits = std::strlen(picker.hex) - (picker.hex[0] == '#');
        if (digits == 6 && !current[3]) next[3] = 255;
        apply(next);
    }
    if (compact_chip(etch::id("ink_original"), tr(lang, "原色", "Reset"), etch::kInvalidIcon, false, p.primary, p, fonts_, 26,
                     tr_cstr(lang,"恢复此颜色的已存值", "Restore the saved color"))) apply(original);
    if (!state_.demo_mode && compact_chip(etch::id("ink_sample"), picker.sampling ? tr(lang,"取消", "Cancel") : tr(lang, "吸管", "Pick"),
                                        icons_.crosshair, picker.sampling, p.primary, p, fonts_, 26,
                                        tr_cstr(lang,"从原图取色，Esc 取消", "Sample the original page. Esc cancels."))) {
        picker.sampling = !picker.sampling;
        if (picker.sampling && !picker.original && !original_request_)
            original_request_ = bridge_.prepare_draft_plate(state_.selected_page_id, PageImageLayer::Raw);
        etch::request_redraw(ctx_);
    }
    etch::end_box();
    etch::begin_box({.width = etch::Sizing::grow(), .gap = 5, .align_y = etch::AlignY::Center});
    for (int i = 0; i < 4; ++i) {
        const auto id = etch::id_index(etch::id("ink_channel", owner), i);
        const auto label = str_sv(std::string_view("RGBA").substr(i, 1));
        etch::text(label, {.color = p.ink_secondary, .font_size_px = 11, .font_id = fonts_.mono});
        auto& buf = picker.channels[i];
        if (switched || !etch::focused(id)) std::snprintf(buf, sizeof(buf), "%d", current[i]);
        field.id = id; field.buffer = buf; field.capacity = sizeof(buf); field.placeholder = label;
        field.input_kind = etch::TextInputKind::Number;
        etch::set_a11y_override({.element_id = id, .label = label, .has_label = true});
        if (etch::text_input(field).changed) {
            int value = 0;
            auto end = buf + std::strlen(buf);
            auto result = std::from_chars(buf, end, value);
            if (result.ec == std::errc{} && result.ptr == end && value >= 0 && value <= 255) {
                next = current; next[i] = value;
                if (i != 3 && !current[3]) next[3] = 255;
                apply(next);
            }
        }
        etch::set_tooltip(id, i == 3 ? tr(lang,"不透明度 0–255", "Opacity 0–255") : etch::str_lit("0–255"));
    }
    etch::end_box();
    float opacity = float(current[3]);
    if (etch::slider({.id = etch::id("ink_alpha"), .label = outline ? tr(lang, "描边不透明度", "Stroke opacity") : tr(lang, "文字不透明度", "Fill opacity"),
                      .value = &opacity, .min_value = 0, .max_value = 255, .step = 1, .format = "%.0f",
                      .fill_color = p.primary, .text_color = p.ink_secondary, .track_color = p.chrome,
                      .thumb_color = p.primary, .show_value = false})) {
        next = current; next[3] = int(opacity); apply(next);
    }
    etch::begin_box({.width = etch::Sizing::grow(), .gap = 6, .align_y = etch::AlignY::Center, .wrap = true});
    const auto swatches = outline ? std::span<const ColorSwatch>(kOutlineColorPresets) : std::span<const ColorSwatch>(kFgColorPresets);
    const auto swatch = [&](uint32_t id, const RGBA& rgba, etch::Str name) {
        const bool selected = current == rgba;
        etch::begin_box({.id = id, .width = etch::Sizing::fixed(23), .height = etch::Sizing::fixed(23),
                         .align_x = etch::AlignX::Center, .align_y = etch::AlignY::Center, .background = color(rgba),
                         .border_color = selected || etch::focused(id) ? p.impact : p.border_strong,
                         .border_width = selected ? 2.f : 1.f, .radius = etch::Corners::all(6), .focusable = true});
        if (etch::hovered(id)) etch::set_cursor(etch::Cursor::Hand);
        if (etch::button_behavior(id, name)) apply(rgba);
        if (!rgba[3]) etch::draw_line({.from = {4,19}, .to = {19,4}, .color = p.danger, .thickness = 1.5f});
        else if (selected) etch::icon({.icon_id = icons_.check, .size_px = 13, .color = etch::Color::readable_on(color(rgba))});
        etch::end_box();
        etch::set_tooltip(id, name);
    };
    for (size_t i = 0; i < swatches.size(); ++i) {
        const auto& sw = swatches[i];
        swatch(etch::id_index(etch::id(outline ? "prismt_ol_sw" : "prismt_fg_sw"), uint32_t(i)), sw.rgba,
               etch::str_cstr(tr_cstr(lang, sw.name_zh, sw.name_en)));
    }
    auto& saved = picker.swatches;
    if (compact_chip(etch::id("ink_pin"), tr(lang, "存色", "Add"), icons_.plus, false, p.primary, p, fonts_, 23,
                     tr_cstr(lang, "在本次会话中收藏此颜色", "Save this swatch for this session")) &&
        std::find(saved.begin(), saved.end(), current) == saved.end()) {
        saved.push_back(current);
        etch::request_redraw(ctx_);
    }
    etch::end_box();
    if (!saved.empty()) {
        etch::begin_box({.width = etch::Sizing::grow(), .gap = 6, .align_y = etch::AlignY::Center, .wrap = true});
        etch::text(tr(lang,"我的色板", "Swatches"), {.color = p.ink_secondary, .font_size_px = 11, .font_id = fonts_.sans});
        size_t remove = saved.size();
        for (size_t i = 0; i < saved.size(); ++i) {
            char tooltip[80];
            const auto& c = saved[i];
            std::snprintf(tooltip, sizeof(tooltip), "#%02X%02X%02X%02X · %s", c[0], c[1], c[2], c[3],
                          tr_cstr(lang,"右键移除", "Right-click to remove"));
            const auto id = etch::id_index(etch::id("ink_swatch"), uint32_t(i));
            swatch(id, c, etch::str_cstr(tooltip));
            if (etch::right_clicked(id)) remove = i;
        }
        if (remove < saved.size()) {
            saved.erase(saved.begin() + remove);
            etch::request_redraw(ctx_);
        }
        etch::end_box();
    }
    picker.last = current;
}
} // namespace prismt
