#pragma once
#include "studio_app.h"
#include <cctype>

namespace prismt::panel_controls {
inline etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

inline etch::Str to_etch_str(const std::string& s) noexcept {
    return etch::Str{s.data(), static_cast<uint32_t>(s.size()), false};
}

inline bool contains_case_insensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty())
        return true;
    if (needle.size() > haystack.size())
        return false;
    for (size_t i = 0u; i + needle.size() <= haystack.size(); ++i) {
        bool ok = true;
        for (size_t j = 0u; j < needle.size(); ++j) {
            const int a = std::tolower(static_cast<unsigned char>(haystack[i + j]));
            const int b = std::tolower(static_cast<unsigned char>(needle[j]));
            if (a != b) {
                ok = false;
                break;
            }
        }
        if (ok)
            return true;
    }
    return false;
}

inline bool compact_chip(uint32_t id, etch::Str label, uint16_t icon_id, bool active, etch::Color active_accent,
                         const MangaPalette& p, const StudioFonts& fonts, float height_px = 24.0f,
                         const char* tooltip = nullptr) noexcept {
    const bool hov = etch::hovered(id);
    if (hov)
        etch::set_cursor(etch::Cursor::Hand);
    const bool has_label = (label.chars != nullptr && label.length > 0u);
    const etch::Color accent = (active_accent.a > 0u) ? active_accent : p.primary;

    etch::begin_box({
        .id = id,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(height_px),
        .padding = etch::Padding::xy(has_label ? 8.0f : 6.0f, 0.0f),
        .gap = 5.0f,
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = active ? with_alpha(accent, p.dark ? 54u : 28u) : p.surface,
        .border_color = etch::focused(id) ? p.impact : active ? accent : (hov ? p.border_strong : p.border),
        .border_width = etch::focused(id) ? 2.f : active ? 1.25f : 1.0f,
        .radius = etch::Corners::all(6.0f),
        .focusable = true,
        .continuous_corners = true,
        .hover_background = active ? with_alpha(accent, p.dark ? 72u : 42u) : p.subtle_tint,
        .press_scale = 0.96f,
        .transition = etch::SpringSpec::snappy(),
    });
    const auto accessible = has_label ? label : tooltip ? etch::str_cstr(tooltip) : etch::Str{};
    const bool activated = etch::button_behavior(id, accessible);
    if (icon_id != etch::kInvalidIcon) {
        etch::icon({
            .icon_id = icon_id,
            .size_px = 12.5f,
            .color = active ? accent : (hov ? p.ink : p.ink_secondary),
        });
    }
    if (has_label) {
        etch::text(label, {
                              .color = active ? (p.dark ? p.ink : accent) : (hov ? p.ink : p.ink_secondary),
                              .font_size_px = 11.0f,
                              .font_id = active ? fonts.bold : fonts.sans,
                              .wrap = false,
                              .opentype_flags = etch::OpenTypeFlag_TabularNums,
                          });
    }
    etch::end_box();

    if (tooltip && tooltip[0] != '\0') {
        etch::set_tooltip(id, etch::str_cstr(tooltip));
    }
    return activated;
}

inline bool mini_icon_btn(uint32_t id, uint16_t icon_id, etch::Color col, const MangaPalette& p,
                          const char* tooltip = nullptr, float size_px = 22.0f) noexcept {
    const bool hov = etch::hovered(id);
    if (hov)
        etch::set_cursor(etch::Cursor::Hand);
    etch::begin_box({
        .id = id,
        .width = etch::Sizing::fixed(size_px),
        .height = etch::Sizing::fixed(size_px),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = hov ? p.subtle_tint : etch::Color::transparent(),
        .border_color = p.impact,
        .border_width = etch::focused(id) ? 2.f : 0.f,
        .radius = etch::Corners::all(5.0f),
        .focusable = true,
    });
    const bool activated = etch::button_behavior(id, tooltip ? etch::str_cstr(tooltip) : etch::Str{});
    const float glyph_px = size_px <= 19.0f ? 11.0f : 12.5f;
    etch::icon({.icon_id = icon_id, .size_px = glyph_px, .color = hov ? col : p.ink_muted});
    etch::end_box();
    if (tooltip)
        etch::set_tooltip(id, etch::str_cstr(tooltip));
    return activated;
}

inline etch::TextInputDesc styled_input_desc(uint32_t id, char* buf, uint32_t cap, etch::Str placeholder,
                                             const MangaPalette& p, const StudioFonts& fonts,
                                             float height_px = 30.0f) noexcept {
    etch::TextInputDesc d = {};
    d.id = id;
    d.buffer = buf;
    d.capacity = cap;
    d.placeholder = placeholder;
    d.width = etch::Sizing::grow();
    d.height = etch::Sizing::fixed(height_px);
    d.padding = etch::Padding::xy(9.0f, 6.0f);
    d.font_size_px = 12.0f;
    d.font_id = fonts.sans;
    d.text_color = p.ink;
    d.placeholder_color = p.ink_muted;
    d.selection_color = p.selection;
    d.caret_color = p.impact;
    d.composition_color = p.primary;
    d.background = p.surface;
    d.border_color = p.border_strong;
    d.hover_border_color = p.primary;
    d.focus_border_color = p.primary;
    d.border_width = 1.0f;
    d.focus_border_width = 1.75f;
    d.radius = etch::Corners::all(8.0f);
    d.focus_glow_blur = 6.0f;
    return d;
}

inline void keycap_badge(etch::Str keys, const MangaPalette& p, const StudioFonts& fonts) noexcept {
    etch::begin_box({
        .padding = etch::Padding::xy(6.0f, 2.0f),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = p.dark ? p.elevated : p.chrome,
        .border_color = p.border_strong,
        .border_width = 1.0f,
        .radius = etch::Corners::all(5.0f),
    });
    etch::text(keys, {
        .color = p.ink_secondary,
        .font_size_px = 10.0f,
        .font_id = fonts.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();
}

} // namespace prismt::panel_controls
