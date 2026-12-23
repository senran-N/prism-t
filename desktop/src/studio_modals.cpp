#include "studio_app.h"
#include "panel_controls.h"

#include <inlay/inlay_c.h>
#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace prismt {

namespace {

std::string modal_filename_utf8(std::string_view full_utf8) {
#ifdef _WIN32
    if (full_utf8.empty()) return {};
    const int wn = MultiByteToWideChar(CP_UTF8, 0, full_utf8.data(), static_cast<int>(full_utf8.size()), nullptr, 0);
    if (wn <= 0) return std::string(full_utf8);
    std::wstring w(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, full_utf8.data(), static_cast<int>(full_utf8.size()), w.data(), wn);
    const std::wstring fn = std::filesystem::path(w).filename().wstring();
    if (fn.empty()) return std::string(full_utf8);
    const int un = WideCharToMultiByte(CP_UTF8, 0, fn.data(), static_cast<int>(fn.size()), nullptr, 0, nullptr, nullptr);
    if (un <= 0) return std::string(full_utf8);
    std::string out(static_cast<size_t>(un), '\0');
    WideCharToMultiByte(CP_UTF8, 0, fn.data(), static_cast<int>(fn.size()), out.data(), un, nullptr, nullptr);
    return out;
#else
    return std::filesystem::path(full_utf8).filename().string();
#endif
}

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

etch::Str to_etch_str(const std::string& s) noexcept {
    return etch::Str{s.data(), static_cast<uint32_t>(s.size()), false};
}

etch::TextInputDesc modal_input_desc(
    uint32_t id,
    char* buf,
    uint32_t cap,
    etch::Str placeholder,
    const MangaPalette& p,
    const StudioFonts& fonts,
    float height_px = 31.0f) noexcept
{
    etch::TextInputDesc d = {};
    d.id = id;
    d.buffer = buf;
    d.capacity = cap;
    d.placeholder = placeholder;
    d.width = etch::Sizing::grow();
    d.height = etch::Sizing::fixed(height_px);
    d.padding = etch::Padding::xy(10.0f, 6.0f);
    d.font_size_px = 12.5f;
    d.font_id = fonts.sans;
    d.text_color = p.ink;
    d.placeholder_color = p.ink_muted;
    d.selection_color = p.selection;
    d.caret_color = p.impact;
    d.composition_color = p.primary;
    d.background = p.canvas;
    d.border_color = p.border_strong;
    d.hover_border_color = p.primary;
    d.focus_border_color = p.impact;
    d.border_width = 1.0f;
    d.focus_border_width = 1.75f;
    d.radius = etch::Corners::all(7.0f);
    d.focus_glow_blur = 6.0f;
    return d;
}

bool modal_chip(
    uint32_t id,
    etch::Str label,
    bool active,
    etch::Color accent,
    const MangaPalette& p,
    const StudioFonts& fonts,
    const char* tooltip = nullptr) noexcept
{
    const bool hov = etch::hovered(id);
    if (hov) etch::set_cursor(etch::Cursor::Hand);
    etch::begin_box({
        .id = id,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(26.0f),
        .padding = etch::Padding::xy(10.0f, 0.0f),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = active ? with_alpha(accent, p.dark ? 58u : 28u) : p.canvas,
        .border_color = active ? accent : (hov ? p.border_strong : p.border),
        .border_width = active ? 1.5f : 1.0f,
        .radius = etch::Corners::all(6.0f),
        .focusable = true,
        .continuous_corners = true,
        .hover_background = active ? with_alpha(accent, p.dark ? 76u : 40u) : p.subtle_tint,
    });
    etch::text(label, {
        .color = active ? (p.dark ? p.ink : accent) : p.ink_secondary,
        .font_size_px = 11.5f,
        .font_id = active ? fonts.bold : fonts.sans,
        .wrap = false,
    });
    etch::end_box();
    if (tooltip && tooltip[0] != '\0') {
        etch::set_tooltip(id, etch::str_cstr(tooltip));
    }
    return etch::clicked(id);
}

bool has_non_ascii(std::string_view s) noexcept {
    for (unsigned char c : s) {
        if (c >= 0x80u) return true;
    }
    return false;
}

uint32_t decode_utf8_cp(std::string_view s, size_t& pos) noexcept {
    if (pos >= s.size()) return 0u;
    const unsigned char c0 = static_cast<unsigned char>(s[pos]);
    if (c0 < 0x80u) {
        ++pos;
        return (c0 >= 'A' && c0 <= 'Z') ? static_cast<uint32_t>(c0 + ('a' - 'A')) : static_cast<uint32_t>(c0);
    }
    if ((c0 & 0xE0u) == 0xC0u && pos + 1u < s.size()) {
        const uint32_t cp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(s[pos + 1u]) & 0x3Fu);
        pos += 2u;
        return cp;
    }
    if ((c0 & 0xF0u) == 0xE0u && pos + 2u < s.size()) {
        const uint32_t cp = ((c0 & 0x0Fu) << 12) |
                            ((static_cast<unsigned char>(s[pos + 1u]) & 0x3Fu) << 6) |
                            (static_cast<unsigned char>(s[pos + 2u]) & 0x3Fu);
        pos += 3u;
        return cp;
    }
    if ((c0 & 0xF8u) == 0xF0u && pos + 3u < s.size()) {
        const uint32_t cp = ((c0 & 0x07u) << 18) |
                            ((static_cast<unsigned char>(s[pos + 1u]) & 0x3Fu) << 12) |
                            ((static_cast<unsigned char>(s[pos + 2u]) & 0x3Fu) << 6) |
                            (static_cast<unsigned char>(s[pos + 3u]) & 0x3Fu);
        pos += 4u;
        return cp;
    }
    ++pos;
    return c0;
}

bool utf8_cp_subsequence(std::string_view pattern, std::string_view candidate) noexcept {
    size_t pi = 0u;
    size_t ci = 0u;
    while (pi < pattern.size()) {
        const uint32_t pcp = decode_utf8_cp(pattern, pi);
        bool found = false;
        while (ci < candidate.size()) {
            const uint32_t ccp = decode_utf8_cp(candidate, ci);
            if (ccp == pcp) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

etch::FuzzyMatchResult match_bilingual(std::string_view query,
                                       const std::string& zh_hay,
                                       const std::string& en_hay) noexcept
{
    if (query.empty()) return {true, 0, 0u};
    const etch::Str pat{query.data(), static_cast<uint32_t>(query.size()), false};
    const bool non_ascii = has_non_ascii(query);

    etch::FuzzyMatchResult best = {};
    auto try_one = [&](const std::string& hay) {
        if (non_ascii && !utf8_cp_subsequence(query, hay)) return;
        const auto fm = etch::fuzzy_match(pat, to_etch_str(hay));
        if (!fm.matched) return;
        if (!best.matched || fm.score > best.score) {
            best = fm;
        }
    };
    try_one(zh_hay);
    try_one(en_hay);
    return best;
}

}

std::vector<StudioApp::PaletteEntry> StudioApp::query_palette(std::string_view query) const {
    const UiLang lang = state_.ui_lang;
    const bool has_query = !query.empty();
    std::vector<PaletteEntry> entries;

    const auto& catalog = command_catalog();
    for (size_t i = 0u; i < catalog.size(); ++i) {
        const auto& cmd = catalog[i];
        if (cmd.palette_hidden) continue;

        const std::string zh_hay = std::string(cmd.category_zh) + " " + cmd.title_zh;
        const std::string en_hay = std::string(cmd.category_en) + " " + cmd.title_en;
        int32_t score = 100 - static_cast<int32_t>(i);
        if (has_query) {
            const auto fm = match_bilingual(query, zh_hay, en_hay);
            if (!fm.matched) continue;
            score = fm.score + 200;
        }

        PaletteEntry e;
        e.kind = PaletteEntryKind::Command;
        e.cmd_id = cmd.id;
        e.title_zh = cmd.title_zh;
        e.category_zh = cmd.category_zh;
        e.title_en = cmd.title_en;
        e.category_en = cmd.category_en;
        e.title = (lang == UiLang::Zh) ? e.title_zh : e.title_en;
        e.category = (lang == UiLang::Zh) ? e.category_zh : e.category_en;
        e.shortcut = format_shortcut_hint_(cmd.shortcut_mods, cmd.shortcut_keycode);
        e.icon_id = icons_.zap;
        e.score = score;
        entries.push_back(std::move(e));
    }

    for (const Work& w : state_.works) {
        int32_t score = 40;
        if (has_query) {
            const auto fm = match_bilingual(query, "作品 " + w.title, "Work " + w.title);
            if (!fm.matched) continue;
            score = fm.score + 120;
        }
        PaletteEntry e;
        e.kind = PaletteEntryKind::Work;
        e.entity_id = w.id;
        e.title_zh = w.title;
        e.category_zh = "作品";
        e.title_en = w.title;
        e.category_en = "Work";
        e.title = w.title;
        e.category = (lang == UiLang::Zh) ? e.category_zh : e.category_en;
        e.shortcut = (lang == UiLang::Zh) ? (std::to_string(w.page_count) + "页") : (std::to_string(w.page_count) + "p");
        e.icon_id = icons_.folder;
        e.score = score;
        entries.push_back(std::move(e));
    }

    for (const PageSummary& pg : state_.pages) {
        int32_t score = 20;
        if (has_query) {
            const auto fm = match_bilingual(query,
                                            "页面 " + pg.filename + " " + pg.chapter_title,
                                            "Page " + pg.filename + " " + pg.chapter_title);
            if (!fm.matched) continue;
            score = fm.score + 100;
        }
        PaletteEntry e;
        e.kind = PaletteEntryKind::Page;
        e.entity_id = pg.id;
        e.title_zh = pg.filename;
        e.category_zh = "页面";
        e.title_en = pg.filename;
        e.category_en = "Page";
        e.title = pg.filename;
        e.category = (lang == UiLang::Zh) ? e.category_zh : e.category_en;
        e.shortcut = "#" + std::to_string(pg.page_index + 1);
        e.icon_id = icons_.manga_page;
        e.score = score;
        entries.push_back(std::move(e));
    }

    if (has_query) {
        std::stable_sort(entries.begin(), entries.end(), [](const PaletteEntry& a, const PaletteEntry& b) {
            return a.score > b.score;
        });
    }
    return entries;
}

void StudioApp::render_modals_() {
    const auto pres_pal = etch::presence(etch::id("prismt_pres_palette"),
                                         state_.active_modal == ActiveModal::CommandPalette,
                                         etch::SpringSpec::snappy());
    if (state_.active_modal == ActiveModal::CommandPalette && pres_pal.visible) {
        render_command_palette_(pres_pal.opacity);
    }

    const auto pres_imp = etch::presence(etch::id("prismt_pres_import"),
                                         state_.active_modal == ActiveModal::ImportTranslate,
                                         etch::SpringSpec::snappy());
    if (state_.active_modal == ActiveModal::ImportTranslate && pres_imp.visible) {
        render_import_modal_(pres_imp.opacity);
    }

    const auto pres_set = etch::presence(etch::id("prismt_pres_settings"),
                                         state_.active_modal == ActiveModal::Settings,
                                         etch::SpringSpec::snappy());
    if (state_.active_modal == ActiveModal::Settings && pres_set.visible) {
        render_settings_modal_(pres_set.opacity);
    }

    const auto pres_abt = etch::presence(etch::id("prismt_pres_about"),
                                         state_.active_modal == ActiveModal::About,
                                         etch::SpringSpec::snappy());
    if (state_.active_modal == ActiveModal::About && pres_abt.visible) {
        render_about_modal_(pres_abt.opacity);
    }
}

void StudioApp::render_command_palette_(float opacity) {
    const UiLang lang = state_.ui_lang;
    const uint32_t kBackdropId = etch::id("prismt_pal_backdrop");
    const uint32_t kCardId = etch::id("prismt_pal_card");
    const uint32_t kInputId = etch::id("prismt_pal_input");

    etch::push_layer({.opacity = opacity});

    etch::begin_box({
        .id = kBackdropId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(state_.viewport.x),
        .height = etch::Sizing::fixed(state_.viewport.y),
        .padding = {.top = 68.0f},
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Top,
        .background = palette_.dark ? etch::Color::rgba8(6, 5, 18, 165) : etch::Color::rgba8(22, 18, 54, 96),
        .z_index = 180,
        .backdrop_blur = 10.0f,
        .hitbox_behavior = etch::HitboxBehavior::BlockMouse,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::all(0.0f),
    });

    etch::begin_focus_scope(etch::id("prismt_palette_focus_scope"), true);

    const float pop_s = 0.96f + 0.04f * opacity;
    etch::push_layer({.scale = {pop_s, pop_s}, .pivot_norm = {0.5f, 0.0f}});

    etch::BoxDesc card = {};
    card.id = kCardId;
    card.axis = etch::Axis::Col;
    card.width = etch::Sizing::fixed(std::min(580.0f, std::max(360.0f, state_.viewport.x - 48.0f)));
    card.height = etch::Sizing::fit(0.0f, std::min(500.0f, state_.viewport.y - 120.0f));
    card.background = palette_.surface;
    card.border_color = palette_.border_strong;
    card.border_width = 1.0f;
    card.radius = etch::Corners::all(13.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_studio_elevation(card, palette_, 1.5f);
    etch::begin_box(card);

    etch::set_a11y_override({
        .element_id = kCardId,
        .role = etch::A11yRole::Dialog,
        .label = etch::str_lit("Command Palette"),
        .add_states = etch::A11yState_Modal,
        .has_role = true,
        .has_label = true,
    });

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(12.0f, 10.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    if (state_.palette_state.focus_input_next) {
        etch::request_focus(kInputId);
        state_.palette_state.focus_input_next = false;
    }
    auto qd = modal_input_desc(kInputId, state_.palette_state.query, sizeof(state_.palette_state.query),
                               tr(lang, "输入命令、作品或页面（支持中英双语模糊搜索）...", "Type a command, manga work, or page..."),
                               palette_, fonts_, 34.0f);
    qd.background = palette_.surface;
    qd.leading_icon_id = icons_.search;
    qd.leading_icon_color = palette_.primary;
    qd.suppress_popup_keys = true;
    qd.escape_blurs = false;
    qd.clear_button = true;
    const auto qres = etch::text_input(qd);
    if (qres.changed) {
        state_.palette_state.selected_row = 0;
    }
    etch::end_box();

    const std::vector<PaletteEntry> entries = query_palette(state_.palette_state.query);

    if (!entries.empty()) {
        if (etch::consume_key_pressed(SDLK_DOWN, true)) {
            state_.palette_state.selected_row = (state_.palette_state.selected_row + 1) % static_cast<int>(entries.size());
        }
        if (etch::consume_key_pressed(SDLK_UP, true)) {
            state_.palette_state.selected_row = (state_.palette_state.selected_row - 1 + static_cast<int>(entries.size())) % static_cast<int>(entries.size());
        }
        state_.palette_state.selected_row = std::clamp(state_.palette_state.selected_row, 0, static_cast<int>(entries.size()) - 1);
    } else {
        state_.palette_state.selected_row = 0;
    }

    int triggered_idx = -1;
    if (!entries.empty() && (qres.submitted || etch::consume_key_pressed(SDLK_RETURN))) {
        triggered_idx = state_.palette_state.selected_row;
    }

    const size_t vis_rows = std::clamp<size_t>(entries.size(), 2u, 8u);
    const float list_h = static_cast<float>(vis_rows) * 34.0f + static_cast<float>(vis_rows - 1u) * 2.0f + 12.0f;
    etch::begin_box({
        .id = etch::id("prismt_pal_results"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(list_h),
        .padding = etch::Padding::all(6.0f),
        .gap = 2.0f,
        .background = palette_.surface,
        .clip_children = true,
        .scroll_y = true,
    });

    const size_t max_show = std::min<size_t>(entries.size(), 40u);
    for (size_t i = 0u; i < max_show; ++i) {
        const auto& e = entries[i];
        const bool sel = (static_cast<int>(i) == state_.palette_state.selected_row);
        const uint32_t rid = etch::id_index(etch::id("prismt_pal_row"), static_cast<uint32_t>(i));
        const bool hov = etch::hovered(rid);
        if (hov) {
            etch::set_cursor(etch::Cursor::Hand);
            state_.palette_state.selected_row = static_cast<int>(i);
        }

        etch::begin_box({
            .id = rid,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(34.0f),
            .padding = etch::Padding::xy(10.0f, 0.0f),
            .gap = 8.0f,
            .align_y = etch::AlignY::Center,
            .background = sel ? palette_.subtle_tint : etch::Color::transparent(),
            .border_color = sel ? with_alpha(palette_.primary, palette_.dark ? 130u : 110u) : etch::Color::transparent(),
            .border_width = sel ? 1.0f : 0.0f,
            .radius = etch::Corners::all(8.0f),
            .continuous_corners = true,
        });

        etch::box({
            .width = etch::Sizing::fixed(3.0f),
            .height = etch::Sizing::fixed(16.0f),
            .background = sel ? palette_.primary : etch::Color::transparent(),
            .radius = etch::Corners::all(1.5f),
        });
        etch::icon({.icon_id = e.icon_id, .size_px = 13.5f, .color = sel ? palette_.primary : palette_.ink_muted});
        comic_badge(to_etch_str(e.category), palette_.chrome, palette_.ink_muted, palette_.border, fonts_);
        etch::text(to_etch_str(e.title), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = sel ? fonts_.bold : fonts_.sans,
            .wrap = false,
            .ellipsis = true,
        });
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (!e.shortcut.empty()) {
            etch::begin_box({
                .padding = etch::Padding::xy(6.0f, 2.0f),
                .background = palette_.chrome,
                .border_color = palette_.border_strong,
                .border_width = 1.0f,
                .radius = etch::Corners::all(5.0f),
            });
            etch::text(to_etch_str(e.shortcut), {
                .color = palette_.ink_secondary,
                .font_size_px = 10.5f,
                .font_id = fonts_.mono,
                .wrap = false,
                .opentype_flags = etch::OpenTypeFlag_TabularNums,
            });
            etch::end_box();
        }
        etch::end_box();

        if (etch::clicked(rid)) {
            triggered_idx = static_cast<int>(i);
        }
    }

    if (entries.empty()) {
        etch::begin_box({
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(18.0f),
            .align_x = etch::AlignX::Center,
        });
        etch::text(tr(lang, "未找到匹配的命令、作品或页面", "No matching commands, works, or pages"), {
            .color = palette_.ink_muted,
            .font_size_px = 12.0f,
            .font_id = fonts_.sans,
        });
        etch::end_box();
    }
    etch::end_box();

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(26.0f),
        .padding = etch::Padding::xy(12.0f, 0.0f),
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 1.0f, 0.0f},
    });
    etch::text(tr(lang, "↑/↓ 选择 · Enter 执行 · Esc 关闭", "Up/Down Navigate · Enter Run · Esc Dismiss"), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    char cnt_buf[32] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%zu 项匹配", entries.size());
    } else {
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%zu matches", entries.size());
    }
    etch::text(etch::str_cstr(cnt_buf), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();

    etch::end_box();
    etch::pop_layer();
    etch::end_focus_scope();
    etch::end_box();
    etch::pop_layer();

    if (triggered_idx >= 0 && static_cast<size_t>(triggered_idx) < entries.size()) {
        const auto chosen = entries[static_cast<size_t>(triggered_idx)];
        close_modal();
        switch (chosen.kind) {
            case PaletteEntryKind::Command:
                execute_command_id_(chosen.cmd_id);
                break;
            case PaletteEntryKind::Work:
                select_work_(chosen.entity_id, true);
                state_.left_dock_open = true;
                state_.left_tab = LeftDockTab::Pages;
                break;
            case PaletteEntryKind::Page:
                select_page_(chosen.entity_id);
                break;
        }
    } else if (etch::clicked(kBackdropId)) {
        close_modal();
    }
}

void StudioApp::render_import_modal_(float opacity) {
    const UiLang lang = state_.ui_lang;
    auto& imp = state_.file_draft();
    const bool reading = state_.page == StudioPage::Read;
    const uint32_t kBackdropId = etch::id("prismt_imp_backdrop");
    const uint32_t kCardId = etch::id("prismt_imp_card");

    etch::push_layer({.opacity = opacity});
    etch::begin_box({
        .id = kBackdropId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(state_.viewport.x),
        .height = etch::Sizing::fixed(state_.viewport.y),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.dark ? etch::Color::rgba8(6, 5, 18, 170) : etch::Color::rgba8(22, 18, 54, 100),
        .z_index = 180,
        .backdrop_blur = 10.0f,
        .hitbox_behavior = etch::HitboxBehavior::BlockMouse,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::all(0.0f),
    });

    etch::begin_focus_scope(etch::id("prismt_imp_focus_scope"), true);

    etch::BoxDesc card = {};
    card.id = kCardId;
    card.axis = etch::Axis::Col;
    card.width = etch::Sizing::fixed(std::min(560.0f, state_.viewport.x - 40.0f));
    card.height = etch::Sizing::fit(0.0f, state_.viewport.y - 60.0f);
    card.background = palette_.surface;
    card.border_color = palette_.border_strong;
    card.border_width = 1.0f;
    card.radius = etch::Corners::all(13.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_studio_elevation(card, palette_, 1.5f);
    etch::begin_box(card);

    etch::set_a11y_override({
        .element_id = kCardId,
        .role = etch::A11yRole::Dialog,
        .label = etch::str_lit("Import and Translate Manga"),
        .add_states = etch::A11yState_Modal,
        .has_role = true,
        .has_label = true,
    });

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(44.0f),
        .padding = etch::Padding::xy(16.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::icon({.icon_id = icons_.upload, .size_px = 16.0f, .color = palette_.impact});
    etch::text(reading ? tr(lang, "打开本地漫画", "OPEN LOCAL COMIC")
                       : tr(lang, "导入并翻译漫画", "IMPORT & TRANSLATE MANGA"),
               {
                   .color = palette_.ink,
                   .font_size_px = 13.0f,
                   .font_id = fonts_.bold,
                   .letter_spacing = 0.6f,
               });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_imp_x"), etch::Str{}, icons_.close, ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 26.0f)) {
        close_modal();
    }
    etch::end_box();

    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(16.0f),
        .gap = 12.0f,
        .scroll_y = true,
    });

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 7.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 6.0f});
    if (comic_button(etch::id("prismt_imp_pick_files"), tr(lang, "选择图片 / CBZ...", "Choose Files / CBZ..."), icons_.file_text,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 30.0f)) {
        static constexpr etch::FileDialogFilter kMangaFilters[] = {
            {"Manga Pages & Archives", "png;jpg;jpeg;webp;bmp;gif;avif;cbz;zip"},
            {"All Files", "*"},
        };
        if (state_.pending_dialog == PendingDialogKind::None) {
            if (etch::open_file_dialog(ctx_, window_, kMangaFilters, nullptr, static_cast<uint32_t>(PendingDialogKind::ImportFiles), true))
                state_.pending_dialog = PendingDialogKind::ImportFiles;
            else push_toast_(tr_cstr(lang, "无法打开文件选择器", "Could not open file picker"), {}, ToastLevel::Error);
        }
    }
    if (comic_button(etch::id("prismt_imp_pick_folder"), tr(lang, "选择文件夹...", "Choose Folder..."), icons_.folder,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 30.0f)) {
        open_folder_import_dialog_();
    }
    if (!reading && comic_button(etch::id("prismt_imp_pick_refs"),
                                 tr(lang, "无字参考版（可选）", "Ref Pages (Optional)"), icons_.layers,
                                 ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 30.0f)) {
        static constexpr etch::FileDialogFilter kRefFilters[] = {
            {"Reference Images", "png;jpg;jpeg;webp;bmp;gif;avif"},
        };
        if (state_.pending_dialog == PendingDialogKind::None) {
            if (etch::open_file_dialog(ctx_, window_, kRefFilters, nullptr, static_cast<uint32_t>(PendingDialogKind::ImportRefFiles), true))
                state_.pending_dialog = PendingDialogKind::ImportRefFiles;
            else push_toast_(tr_cstr(lang, "无法打开文件选择器", "Could not open file picker"), {}, ToastLevel::Error);
        }
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (!imp.files.empty()) {
        if (comic_button(etch::id("prismt_imp_clr"), tr(lang, "清空", "Clear"), etch::kInvalidIcon,
                         ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 26.0f)) {
            imp.files.clear();
            imp.ref_files.clear();
        }
    }
    etch::end_box();

    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(10.0f),
        .gap = 5.0f,
        .background = palette_.canvas,
        .border_color = imp.files.empty() ? palette_.border : palette_.primary,
        .border_width = 1.0f,
        .radius = etch::Corners::all(8.0f),
    });
    if (imp.files.empty()) {
        etch::text(tr(lang, "尚未选择文件。请选择图片、文件夹或 CBZ 归档，或直接拖放至窗口。",
                      "No files selected. Pick images, a folder, or a CBZ archive, or drag-and-drop onto the window."), {
            .color = palette_.ink_muted,
            .font_size_px = 11.5f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
    } else {
        char fhdr[80] = {};
        if (reading) {
            std::snprintf(fhdr, sizeof(fhdr), tr_cstr(lang, "已选 %zu 个文件", "%zu file(s) selected"), imp.files.size());
        } else if (lang == UiLang::Zh) {
            std::snprintf(fhdr, sizeof(fhdr), "已选 %zu 个源文件 · %zu 个参考文件", imp.files.size(), imp.ref_files.size());
        } else {
            std::snprintf(fhdr, sizeof(fhdr), "%zu source file(s) · %zu reference file(s)", imp.files.size(), imp.ref_files.size());
        }
        etch::text(etch::str_cstr(fhdr), {
            .color = palette_.primary,
            .font_size_px = 11.0f,
            .font_id = fonts_.mono,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 4.0f});
        const size_t max_show = std::min<size_t>(imp.files.size(), 8u);
        for (size_t i = 0u; i < max_show; ++i) {
            const std::string fname = modal_filename_utf8(imp.files[i]);
            comic_badge(to_etch_str(fname), palette_.surface, palette_.ink, palette_.border_strong, fonts_);
        }
        if (imp.files.size() > max_show) {
            const std::string more_lbl = (lang == UiLang::Zh)
                ? ("另有 " + std::to_string(imp.files.size() - max_show) + " 个")
                : ("+" + std::to_string(imp.files.size() - max_show) + " more");
            comic_badge(to_etch_str(more_lbl),
                        palette_.subtle_tint, palette_.primary, palette_.primary, fonts_);
        }
        etch::end_box();
    }
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "作品名称", "WORK TITLE"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_imp_work"), imp.work_title, sizeof(imp.work_title),
                                      tr(lang, "例如：棱镜战线", "e.g. Prism Frontline"), palette_, fonts_));
    etch::end_box();
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "章节名称", "CHAPTER TITLE"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_imp_chap"), imp.chapter_title, sizeof(imp.chapter_title),
                                      tr(lang, "例如：第01话", "e.g. Chapter 01"), palette_, fonts_));
    etch::end_box();
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Bottom});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
    etch::text(tr(lang, "版式配置", "FORMAT PROFILE"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    etch::begin_box({.axis = etch::Axis::Row, .gap = 5.0f, .wrap = true});
    for (size_t i = 0u; i < kFormatProfiles.size(); ++i) {
        if (modal_chip(etch::id_index(etch::id("prismt_imp_prof"), static_cast<uint32_t>(i)),
                       str_sv(tr_format_profile(lang, kFormatProfiles[i])), imp.format_profile_idx == static_cast<int>(i),
                       palette_.primary, palette_, fonts_)) {
            imp.format_profile_idx = static_cast<int>(i);
        }
    }
    etch::end_box();
    etch::end_box();

    if (!reading) {
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(120.0f), .gap = 4.0f});
        etch::text(tr(lang, "目标语言", "TARGET LANG"),
                   {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
        etch::text_input(modal_input_desc(etch::id("prismt_imp_lang"), imp.target_lang, sizeof(imp.target_lang),
                                          etch::str_lit("zh-CN"), palette_, fonts_));
        etch::end_box();
    }
    etch::end_box();

    if (!reading)
        etch::checkbox({
            .id = etch::id("prismt_imp_analyze_only"),
            .label = tr(lang, "仅视觉分析（仅执行 Z0 去字修复与 OCR，不调用 LLM 接口）",
                        "Analyze Only (Optical Z0 restoration + OCR without calling LLM endpoint)"),
            .checked = &imp.analyze_only,
            .box_size_px = 16.0f,
            .font_size_px = 12.0f,
            .accent = palette_.primary,
        });
    etch::end_box();

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(16.0f, 12.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 1.0f, 0.0f},
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_imp_cancel"), tr(lang, "取消", "Cancel"), etch::kInvalidIcon,
                     ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, false, 32.0f)) {
        close_modal();
    }
    const bool can_submit = !imp.files.empty() && !imp.submitting && !book_request_;
    if (!state_.demo_mode &&
        comic_button(etch::id("imp_read"),
                     book_request_ ? tr(lang, "正在打开…", "Opening…") : tr(lang, "直接阅读", "Read now"),
                     icons_.manga_page, reading ? ComicBtnStyle::Primary : ComicBtnStyle::Secondary, palette_,
                     fonts_, nullptr, state_.viewport, !can_submit || !state_.daemon_online, 32.f)) {
        book_request_ = bridge_.open_book(imp.files, 0, {}, imp.work_title, imp.chapter_title,
                                          kFormatProfiles[imp.format_profile_idx]);
    }
    etch::set_tooltip(etch::id("imp_read"), tr(lang, "发送到当前服务临时阅读，不入库、不翻译",
                                               "Send to the connected server for temporary reading only"));
    if (!reading && comic_button(etch::id("prismt_imp_submit"),
                                 imp.submitting     ? tr(lang, "正在上传...", "Uploading...")
                                 : imp.analyze_only ? tr(lang, "导入并分析", "Import and analyze")
                                                    : tr(lang, "导入并翻译", "Import and translate"),
                                 icons_.play, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport,
                                 !can_submit, 32.0f)) {
        if (state_.demo_mode) {
            push_toast_(tr_cstr(lang, "演示模式", "Demo mode"),
                        tr_cstr(lang, "请在普通工作台导入本地文件。", "Open live Studio to import local files."),
                        ToastLevel::Info);
        } else {
            imp.submitting = true;
            const char* prof = kFormatProfiles[static_cast<size_t>(std::clamp(imp.format_profile_idx, 0, 3))];
            bridge_.start_translate_job(imp.files, imp.ref_files, imp.work_title, imp.chapter_title,
                                        prof, imp.target_lang, imp.analyze_only);
        }
    }
    etch::end_box();

    etch::end_box();
    etch::end_focus_scope();
    etch::end_box();
    etch::pop_layer();

    if (etch::clicked(kBackdropId)) {
        close_modal();
    }
}

void StudioApp::render_model_picker_() {
    auto& sd = state_.settings_draft;
    auto& list = sd.catalog;
    const auto lang = state_.ui_lang;
    const auto list_id = etch::id("models_results");
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10, .align_y = etch::AlignY::Center});
    auto search = modal_input_desc(etch::id("models_query"), list.query, sizeof(list.query),
                                   tr(lang, "搜索模型名称…", "Search model IDs…"), palette_, fonts_, 34);
    search.clear_button = true;
    search.leading_icon_id = icons_.search;
    search.background = palette_.surface;
    const auto edited = etch::text_input(search);
    if (edited.changed || !list.indexed) {
        list.matches.clear();
        for (uint32_t i = 0; i < list.ids.size(); ++i)
            if (panel_controls::contains_case_insensitive(list.ids[i], list.query)) list.matches.push_back(i);
        list.indexed = true;
        etch::virtual_list_scroll_to_row(list_id, 0, 32.f);
    }
    auto count = std::to_string(list.matches.size()) + " / " + std::to_string(list.ids.size());
    etch::text(to_etch_str(count), {.color = palette_.ink_secondary, .font_size_px = 12, .font_id = fonts_.mono});
    etch::end_box();
    if (list.matches.empty()) {
        etch::text(tr(lang, "没有匹配的模型", "No matching models"), {.color = palette_.ink_muted, .font_size_px = 13});
        return;
    }
    const auto rows = etch::begin_virtual_list({.id = list_id, .item_count = uint32_t(list.matches.size()),
        .item_height_px = 32, .height = etch::Sizing::fixed(float(std::min<size_t>(5, list.matches.size())) * 32),
        .background = palette_.surface, .radius = etch::Corners::all(7)});
    for (auto i = rows.first_index; i < rows.end_index; ++i) {
        const auto index = list.matches[i];
        const auto& value = list.ids[index];
        const auto id = etch::id_index(etch::id("model_option"), index);
        const bool active = value == sd.llm_model;
        const bool too_long = value.size() >= sizeof(sd.llm_model);
        etch::begin_box({.id = id, .width = etch::Sizing::grow(), .height = etch::Sizing::fixed(32),
                         .padding = etch::Padding::xy(10, 0), .gap = 6, .align_y = etch::AlignY::Center,
                         .background = active || etch::hovered(id) ? palette_.subtle_tint : palette_.surface,
                         .border_color = palette_.impact, .border_width = etch::focused(id) ? 1.5f : 0.f,
                         .radius = etch::Corners::all(6), .focusable = !too_long});
        if (active) etch::icon({.icon_id = icons_.check, .size_px = 14, .color = palette_.primary});
        etch::text(to_etch_str(value), {.color = too_long ? palette_.ink_muted : active ? palette_.primary : palette_.ink,
                                      .font_size_px = 13, .font_id = fonts_.mono, .wrap = false, .ellipsis = true});
        if (etch::button_behavior(id, to_etch_str(value), too_long)) {
            copy_str_to_buf(value, sd.llm_model, sizeof(sd.llm_model));
            sd.reset_probe();
            list.open = false;
            etch::request_focus(etch::id("prismt_set_llm_mod"));
        }
        etch::end_box();
        etch::set_tooltip(id, too_long ? tr(lang, "模型 ID 过长", "Model ID too long") : to_etch_str(value));
    }
    etch::end_virtual_list();
}

void StudioApp::render_settings_modal_(float opacity) {
    const UiLang lang = state_.ui_lang;
    auto& sd = state_.settings_draft;
    const uint32_t kBackdropId = etch::id("prismt_set_backdrop");
    const uint32_t kCardId = etch::id("prismt_set_card");

    const bool eng_ok = state_.health.engine_connected;
    auto format_gpu_summary = [&]() -> std::string {
        const std::string& gname = state_.health.gpu_name;
        if (!gname.empty()) {
            const bool has_unit = (gname.find("GB") != std::string::npos) || (gname.find("MB") != std::string::npos);
            if (!has_unit && state_.health.vram_total_mb > 0) {
                char buf[96] = {};
                std::snprintf(buf, sizeof(buf), "%s · %.1f GB",
                              gname.c_str(), static_cast<double>(state_.health.vram_total_mb) / 1024.0);
                return std::string(buf);
            }
            return gname;
        }
        if (!state_.health.active_device.empty()) {
            return state_.health.active_device;
        }
        return std::string(tr_device_option(lang, state_.health.device));
    };
    const std::string gpu_summary = format_gpu_summary();

    auto begin_settings_card = [&](etch::Str title, etch::Str meta, etch::Color accent, etch::Color border_override = {}) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::xy(17.0f, 14.0f),
            .gap = 11.0f,
            .background = palette_.canvas,
            .border_color = (border_override.a > 0u) ? border_override : palette_.border,
            .border_width = 1.0f,
            .radius = etch::Corners::all(10.0f),
            .continuous_corners = true,
        });
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .gap = 7.0f,
            .align_y = etch::AlignY::Center,
        });
        etch::box({
            .width = etch::Sizing::fixed(3.0f),
            .height = etch::Sizing::fixed(13.0f),
            .background = accent,
            .radius = etch::Corners::all(1.5f),
        });
        etch::text(title, {
            .color = palette_.ink,
            .font_size_px = 14.0f,
            .font_id = fonts_.bold,
            .letter_spacing = 0.25f,
            .wrap = false,
        });
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (meta.chars && meta.length > 0u) {
            etch::text(meta, {
                .color = palette_.ink_muted,
                .font_size_px = 10.5f,
                .font_id = fonts_.mono,
                .wrap = false,
                .ellipsis = true,
                .opentype_flags = etch::OpenTypeFlag_TabularNums,
            });
        }
        etch::end_box();
    };

    auto card_divider = [&]() {
        etch::box({
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(1.0f),
            .background = palette_.border,
        });
    };

    const etch::Color switch_off_bg = palette_.dark
        ? etch::Color::rgb_hex(0x2B2752)
        : etch::Color::rgb_hex(0xDCD9EE);
    const etch::Color switch_thumb = palette_.dark
        ? etch::Color::rgb_hex(0xF5F4FF)
        : etch::Color::white();

    auto render_pipeline_option = [&](uint32_t sw_id, etch::Str label, etch::Str hint, bool* value, etch::Color accent) {
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .gap = 12.0f,
            .align_y = etch::AlignY::Center,
        });
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .gap = 2.0f,
        });
        etch::text(label, {
            .color = palette_.ink,
            .font_size_px = 14.0f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        etch::text(hint, {
            .color = palette_.ink_secondary,
            .font_size_px = 12.5f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();
        etch::toggle_switch({
            .id = sw_id,
            .value = value,
            .track_width_px = 36.0f,
            .track_height_px = 20.0f,
            .on_color = accent,
            .off_color = switch_off_bg,
            .thumb_color = switch_thumb,
            .border_color = palette_.border_strong,
            .border_width = 1.0f,
        });
        etch::end_box();
    };

    etch::push_layer({.opacity = opacity});
    etch::begin_box({
        .id = kBackdropId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(state_.viewport.x),
        .height = etch::Sizing::fixed(state_.viewport.y),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.dark ? etch::Color::rgba8(6, 5, 18, 170) : etch::Color::rgba8(22, 18, 54, 100),
        .z_index = 180,
        .backdrop_blur = 10.0f,
        .hitbox_behavior = etch::HitboxBehavior::BlockMouse,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::all(0.0f),
    });

    etch::begin_focus_scope(etch::id("prismt_set_focus_scope"), true);

    etch::BoxDesc card = {};
    card.id = kCardId;
    card.axis = etch::Axis::Col;
    card.width = etch::Sizing::fixed(std::min(904.0f, std::max(540.0f, state_.viewport.x - 40.0f)));
    card.height = etch::Sizing::fixed(std::min(712.0f, std::max(420.0f, state_.viewport.y - 56.0f)));
    card.background = palette_.surface;
    card.border_color = palette_.border_strong;
    card.border_width = 1.0f;
    card.radius = etch::Corners::all(13.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_studio_elevation(card, palette_, 1.5f);
    etch::begin_box(card);

    etch::set_a11y_override({
        .element_id = kCardId,
        .role = etch::A11yRole::Dialog,
        .label = etch::str_lit("Studio and LLM Settings"),
        .add_states = etch::A11yState_Modal,
        .has_role = true,
        .has_label = true,
    });

    // Header bar (44 px)
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(44.0f),
        .padding = etch::Padding::xy(16.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::icon({.icon_id = icons_.settings, .size_px = 16.0f, .color = palette_.primary});
    etch::text(tr(lang, "设置", "SETTINGS"), {
        .color = palette_.ink,
        .font_size_px = 13.5f,
        .font_id = fonts_.bold,
        .letter_spacing = (lang == UiLang::En) ? 0.8f : 0.4f,
        .wrap = false,
    });
    if (lang == UiLang::Zh) {
        etch::text(etch::str_lit("/ SETTINGS"), {
            .color = palette_.ink_muted,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .letter_spacing = 0.6f,
            .wrap = false,
        });
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_set_x"), etch::Str{}, icons_.close, ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 26.0f)) {
        close_modal();
    }
    etch::end_box();

    // Main split row: left vertical category rail + spacious right content pane
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .clip_children = true,
    });

    // Left navigation rail (168 px fixed)
    etch::begin_box({
        .id = etch::id("prismt_set_rail"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(168.0f),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(10.0f),
        .gap = 4.0f,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 1.0f, 0.0f, 0.0f},
    });

    struct SettingsNavSpec {
        SettingsTab tab;
        uint32_t id;
        uint16_t icon;
        const char* zh;
        const char* en;
    };
    const std::array<SettingsNavSpec, 4> nav_items = {{
        {SettingsTab::Model,       etch::id("prismt_set_nav_model"),   icons_.sparkles, "翻译与模型", "Model & AI"},
        {SettingsTab::Performance, etch::id("prismt_set_nav_perf"),    icons_.zap,      "性能与并发", "Performance"},
        {SettingsTab::General,     etch::id("prismt_set_nav_general"), icons_.sliders,  "外观与常规", "Appearance"},
        {SettingsTab::Network,     etch::id("prismt_set_nav_network"), icons_.globe,    "网络与服务", "Network"},
    }};

    for (const auto& item : nav_items) {
        const bool active = (sd.active_tab == item.tab);
        const bool hov = etch::hovered(item.id);
        if (hov) etch::set_cursor(etch::Cursor::Hand);

        etch::begin_box({
            .id = item.id,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(38.0f),
            .padding = etch::Padding::xy(9.0f, 0.0f),
            .gap = 8.0f,
            .align_y = etch::AlignY::Center,
            .background = active ? palette_.surface : etch::Color::transparent(),
            .border_color = active ? palette_.border_strong : etch::Color::transparent(),
            .border_width = active ? 1.0f : 0.0f,
            .radius = etch::Corners::all(8.0f),
            .focusable = true,
            .continuous_corners = true,
            .hover_background = active ? palette_.surface : palette_.subtle_tint,
        });
        etch::box({
            .width = etch::Sizing::fixed(3.0f),
            .height = etch::Sizing::fixed(18.0f),
            .background = active ? palette_.impact : etch::Color::transparent(),
            .radius = etch::Corners::all(1.5f),
        });
        etch::icon({
            .icon_id = item.icon,
            .size_px = 14.5f,
            .color = active ? palette_.primary : (hov ? palette_.ink : palette_.ink_muted),
        });
        etch::text(etch::str_cstr((lang == UiLang::Zh) ? item.zh : item.en), {
            .color = active ? palette_.ink : palette_.ink_secondary,
            .font_size_px = 12.5f,
            .font_id = active ? fonts_.bold : fonts_.sans,
            .wrap = false,
            .ellipsis = true,
        });
        etch::end_box();

        if (etch::clicked(item.id)) {
            sd.active_tab = item.tab;
        }
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::grow()});

    // Subtle bottom connection & hardware status card on left rail
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(10.0f, 9.0f),
        .gap = 5.0f,
        .background = palette_.surface,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(8.0f),
        .continuous_corners = true,
    });
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
    etch::box({
        .width = etch::Sizing::fixed(7.0f),
        .height = etch::Sizing::fixed(7.0f),
        .background = eng_ok ? palette_.emerald : palette_.amber,
        .radius = etch::Corners::all(999.0f),
    });
    etch::text(eng_ok ? tr(lang, "本地引擎已就绪", "Engine Ready")
                      : tr(lang, "本地引擎未连接", "Engine Offline"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .wrap = false,
        .ellipsis = true,
    });
    etch::end_box();
    if (!gpu_summary.empty()) {
        etch::text(to_etch_str(gpu_summary), {
            .color = palette_.ink_muted,
            .font_size_px = 10.0f,
            .font_id = fonts_.mono,
            .wrap = false,
            .ellipsis = true,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .align_y = etch::AlignY::Center});
    const bool llm_ok = state_.health.llm_configured || sd.bundle.llm_configured || (sd.llm_base_url[0] != '\0');
    etch::box({
        .width = etch::Sizing::fixed(6.0f),
        .height = etch::Sizing::fixed(6.0f),
        .background = llm_ok ? palette_.primary : palette_.ink_muted,
        .radius = etch::Corners::all(999.0f),
    });
    etch::text(llm_ok ? tr(lang, "LLM 已配置", "LLM Ready")
                      : tr(lang, "LLM 未配置", "No LLM Set"), {
        .color = palette_.ink_secondary,
        .font_size_px = 10.0f,
        .font_id = fonts_.mono,
        .wrap = false,
        .ellipsis = true,
    });
    etch::end_box();
    etch::end_box(); // end status card

    etch::end_box(); // end left rail

    // Right content pane (scrollable, spacious)
    etch::begin_box({
        .id = etch::id_index(etch::id("prismt_set_body"), static_cast<uint32_t>(sd.active_tab)),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::xy(18.0f, 14.0f),
        .gap = 11.0f,
        .background = palette_.surface,
        .clip_children = true,
        .scroll_y = true,
    });

    if (sd.active_tab == SettingsTab::Model && !sd.loaded && !state_.demo_mode) {
        begin_settings_card(tr(lang, "模型服务", "Model provider"), {}, palette_.primary);
        etch::text(sd.load_request ? tr(lang, "正在读取服务配置…", "Loading connection settings…") :
                        tr(lang, "无法读取设置，请检查工作台服务连接和管理令牌。", "Check the Studio connection and admin token."),
                   {.color = palette_.ink_secondary, .font_size_px = 14, .font_id = fonts_.sans, .wrap = true});
        if (!sd.load_request && comic_button(etch::id("settings_retry"), tr(lang, "重新读取", "Retry"),
                                           icons_.refresh, ComicBtnStyle::Secondary, palette_, fonts_))
            sd.load_request = bridge_.fetch_settings();
        etch::end_box();
    } else if (sd.active_tab == SettingsTab::Model) {
        auto& catalog = sd.catalog;
        const auto field_row = [&](etch::Str label) {
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10,
                             .align_y = etch::AlignY::Center});
            etch::begin_box({.width = etch::Sizing::fixed(84)});
            etch::text(label, {.color = palette_.ink_secondary, .font_size_px = 13, .font_id = fonts_.bold, .wrap = false});
            etch::end_box();
        };
        begin_settings_card(tr(lang, "模型服务", "Model provider"),
            state_.demo_mode ? tr(lang, "演示模式 · 离线", "Demo · offline") : tr(lang, "OpenAI 兼容", "OpenAI compatible"), palette_.primary);
        if (!sd.bundle.local_presets.empty()) {
            field_row(tr(lang, "快速配置", "Preset"));
            std::vector<etch::Str> labels;
            labels.reserve(sd.bundle.local_presets.size());
            int selected = -1;
            for (const auto& pr : sd.bundle.local_presets) {
                if (pr.base_url == sd.llm_base_url && pr.model_id == sd.llm_model)
                    selected = int(labels.size());
                labels.push_back(to_etch_str(pr.display_name.empty() ? pr.model_id : pr.display_name));
            }
            if (etch::combo_box({.id = etch::id("model_preset"), .label = tr(lang, "选择预设（可选）", "Choose a preset (optional)"),
                                 .selected_index = &selected, .items = labels, .height_px = 34,
                                 .background = palette_.surface, .hover_bg = palette_.subtle_tint,
                                 .text_color = palette_.ink, .border_color = palette_.border_strong,
                                 .focus_border_color = palette_.impact}) && selected >= 0) {
                const auto& pr = sd.bundle.local_presets[selected];
                sd.connection_changed();
                if (pr.base_url != sd.llm_base_url) sd.llm_api_key[0] = 0;
                sd.clear_api_key = false;
                sd.preset_idx = selected;
                copy_str_to_buf(pr.base_url, sd.llm_base_url, sizeof(sd.llm_base_url));
                copy_str_to_buf(pr.model_id, sd.llm_model, sizeof(sd.llm_model));
                sd.llm_vision = pr.supports_vision;
            }
            etch::end_box();
        }
        field_row(tr(lang, "接口地址", "Base URL"));
        auto url = modal_input_desc(etch::id("prismt_set_llm_url"), sd.llm_base_url, sizeof(sd.llm_base_url),
                                    etch::str_lit("https://api.openai.com/v1"), palette_, fonts_, 36);
        url.background = palette_.surface;
        if (etch::text_input(url).changed) {
            sd.connection_changed();
            sd.llm_api_key[0] = 0;
            sd.clear_api_key = false;
            sd.preset_idx = -1;
        }
        etch::end_box();
        field_row(tr(lang, "API 密钥", "API key"));
        const bool stored = sd.bundle.llm_api_key_set && sd.bundle.settings.llm_base_url == sd.llm_base_url;
        const bool preset_key = sd.preset_idx >= 0 && size_t(sd.preset_idx) < sd.bundle.local_presets.size() &&
                                sd.bundle.local_presets[sd.preset_idx].has_api_key;
        const auto saved = std::string(tr_cstr(lang, "已保存 · ", "Saved · ")) + sd.bundle.llm_api_key_masked;
        auto key = modal_input_desc(etch::id("prismt_set_llm_key"), sd.llm_api_key, sizeof(sd.llm_api_key),
            sd.clear_api_key ? tr(lang, "保存后移除密钥", "Key will be removed on save") :
            preset_key ? tr(lang, "使用本地预设的密钥", "Use the local preset key") :
            stored ? to_etch_str(saved) : tr(lang, "输入密钥，无需认证可留空", "Leave blank for a local server without authentication"),
            palette_, fonts_, 36);
        key.background = palette_.surface;
        key.password = true;
        if (etch::text_input(key).changed) {
            sd.clear_api_key = false;
            sd.connection_changed();
        }
        if (stored || sd.clear_api_key || preset_key) {
            if (comic_button(etch::id("prismt_set_clr_key"), sd.clear_api_key ? tr(lang, "撤销", "Undo") : tr(lang, "清除", "Clear"),
                             icons_.close, ComicBtnStyle::Ghost, palette_, fonts_)) {
                sd.clear_api_key = !sd.clear_api_key;
                sd.llm_api_key[0] = 0;
                sd.connection_changed();
            }
        }
        etch::end_box();
        card_divider();
        field_row(tr(lang, "模型 ID", "Model ID"));
        auto model = modal_input_desc(etch::id("prismt_set_llm_mod"), sd.llm_model, sizeof(sd.llm_model),
                                      tr(lang, "手动输入或从列表选择", "Type an ID or pick a model"), palette_, fonts_, 36);
        model.background = palette_.surface;
        if (etch::text_input(model).changed) sd.reset_probe();
        if (catalog.loaded && !catalog.ids.empty()) {
            if (comic_button(etch::id("models_toggle"), catalog.open ? tr(lang, "收起", "Hide") : tr(lang, "选择", "Choose"),
                             icons_.search, ComicBtnStyle::Ghost, palette_, fonts_)) catalog.open = !catalog.open;
        }
        const auto fetch_id = etch::id("models_fetch");
        const auto fetch_label = catalog.request ? tr(lang, "获取中…", "Loading…") :
                                 catalog.loaded ? tr(lang, "刷新", "Refresh") : tr(lang, "获取模型", "Fetch models");
        if (comic_button(fetch_id, fetch_label, icons_.refresh, ComicBtnStyle::Primary, palette_, fonts_, nullptr,
                         state_.viewport, state_.demo_mode || !sd.loaded || !sd.llm_base_url[0] || catalog.request || sd.saving, 34)) {
            catalog.error.clear();
            auto draft = sd.build_payload();
            draft.set("llm_base_url", std::string(sd.llm_base_url));
            catalog.request = bridge_.list_models(draft);
        }
        etch::set_tooltip(fetch_id, state_.demo_mode ? tr(lang, "演示模式不连接服务商", "Demo mode stays offline") :
                          tr(lang, "使用上方地址和密钥查询，无需先保存", "Use this endpoint and key without saving"));
        etch::end_box();
        if (!catalog.error.empty() || (catalog.loaded && catalog.ids.empty())) {
            std::string message;
            if (catalog.error.empty()) message = tr_cstr(lang, "服务商没有返回可用模型。", "The provider returned no models. ");
            else message = catalog.error + "  ";
            message += tr_cstr(lang, "也可以直接填写模型 ID。", "You can enter the model ID manually.");
            etch::text(to_etch_str(message), {.color = catalog.error.empty() ? palette_.ink_secondary : palette_.danger,
                .font_size_px = 13, .font_id = fonts_.sans, .wrap = true});
        }
        if (catalog.open && !catalog.ids.empty()) render_model_picker_();
        etch::end_box();

        // Card 2: Pipeline options
        begin_settings_card(tr(lang, "翻译选项", "Translation options"),
                            etch::Str{}, palette_.primary);
        render_pipeline_option(
            etch::id("prismt_set_vis"),
            tr(lang, "结合画面翻译", "Use visual context"),
            tr(lang, "将气泡截图和整页画面发送给支持图片的模型。",
               "Send bubble crops and full-page context to vision-capable models for richer fidelity"),
            &sd.llm_vision, palette_.primary);
        card_divider();
        render_pipeline_option(
            etch::id("prismt_set_pre"),
            tr(lang, "先用视觉模型识别原文", "Transcribe before translation"),
            tr(lang, "翻译前复查原文，减少手写字和复杂字体的漏识别。",
               "Transcribe source lines with a vision model before running chapter localization"),
            &sd.llm_prepass, palette_.primary);
        card_divider();
        render_pipeline_option(
            etch::id("prismt_set_aud"),
            tr(lang, "译后整页校对", "Review the translated page"),
            tr(lang, "成稿后结合整页画面复查气泡对应关系、人称称谓与漏翻项",
               "Run a full-page visual verification pass to catch omissions and speaker mismatches"),
            &sd.llm_audit, palette_.impact);
        card_divider();
        render_pipeline_option(
            etch::id("prismt_set_preserve_art"),
            tr(lang, "保护画面装饰文字", "Preserve Art & Decorative Text"),
            tr(lang, "保留服饰印花、纹身、背景招牌等纯装饰文字，不破坏原画构图",
               "Leave tattoos, clothing prints, and decorative in-art lettering untouched"),
            &sd.preserve_art_text, palette_.cyan);
        etch::end_box(); // end Card 2

        if (sd.test_result.has_value()) {
            const auto& tres = *sd.test_result;
            const etch::Color col = tres.ok ? palette_.emerald : palette_.danger;
            etch::begin_box({
                .axis = etch::Axis::Row,
                .width = etch::Sizing::grow(),
                .padding = etch::Padding::xy(12.0f, 9.0f),
                .gap = 8.0f,
                .align_y = etch::AlignY::Center,
                .background = with_alpha(col, palette_.dark ? 42u : 22u),
                .border_color = col,
                .border_width = 1.0f,
                .radius = etch::Corners::all(8.0f),
            });
            etch::icon({.icon_id = tres.ok ? icons_.check_circle : icons_.alert_circle, .size_px = 15.0f, .color = col});
            char res_buf[224] = {};
            if (tres.ok) {
                if (lang == UiLang::Zh) {
                    std::snprintf(res_buf, sizeof(res_buf), "已连接 %s · 耗时 %lld ms（推理: %s）",
                                  tres.model.c_str(), static_cast<long long>(tres.latency_ms),
                                  tres.reasoning_effort.empty() ? "omit" : tres.reasoning_effort.c_str());
                } else {
                    std::snprintf(res_buf, sizeof(res_buf), "Connected to %s in %lld ms (effort: %s)",
                                  tres.model.c_str(), static_cast<long long>(tres.latency_ms),
                                  tres.reasoning_effort.empty() ? "omit" : tres.reasoning_effort.c_str());
                }
            } else {
                std::snprintf(res_buf, sizeof(res_buf), "%s%s",
                              tr_cstr(lang, "LLM 连通性测试失败：", "LLM Probe Error: "),
                              tres.error.c_str());
            }
            etch::text(etch::str_cstr(res_buf), {
                .color = palette_.ink,
                .font_size_px = 11.5f,
                .font_id = fonts_.mono,
                .wrap = true,
                .opentype_flags = etch::OpenTypeFlag_TabularNums,
            });
            etch::end_box();
        }
    } else if (sd.active_tab == SettingsTab::Performance) {
        // Tab 1: Performance & Concurrency
        // Card 1: Compute Device
        begin_settings_card(tr(lang, "计算加速设备", "COMPUTE DEVICE"),
                            tr(lang, "硬件检测", "DETECTED"), palette_.cyan);
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 7.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 6.0f});
        for (size_t i = 0u; i < kDeviceOptions.size(); ++i) {
            if (modal_chip(etch::id_index(etch::id("prismt_set_dev"), static_cast<uint32_t>(i)),
                           str_sv(tr_device_option(lang, kDeviceOptions[i])), sd.device_idx == static_cast<int>(i),
                           palette_.cyan, palette_, fonts_)) {
                sd.device_idx = static_cast<int>(i);
            }
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (!gpu_summary.empty()) {
            comic_badge(to_etch_str(gpu_summary),
                        with_alpha(palette_.cyan, palette_.dark ? 42u : 22u),
                        palette_.dark ? palette_.cyan : palette_.ink,
                        with_alpha(palette_.cyan, 120u), fonts_);
        }
        etch::end_box();
        etch::text(tr(lang, "自动模式优先启用 CUDA / DirectML 加速；切换设备后会自动平滑重启本地视觉引擎",
                      "Auto selects CUDA or DirectML when available; changing device restarts the local visual engine"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box(); // end Card 1

        // Card 2: Concurrency & Throughput
        begin_settings_card(tr(lang, "并发与吞吐控制", "CONCURRENCY & THROUGHPUT"),
                            tr(lang, "显存与限流调优", "TUNING"), palette_.primary);

        // 2a. Local visual concurrency (max_concurrency 1-8)
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 5.0f});
        etch::text(tr(lang, "本地视觉并发页数", "Local Visual Concurrency"), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        {
            char val_buf[24] = {};
            std::snprintf(val_buf, sizeof(val_buf), (lang == UiLang::Zh) ? "%d 页" : "%d pg", sd.max_concurrency);
            comic_badge(etch::str_cstr(val_buf), palette_.subtle_tint, palette_.primary, palette_.border_strong, fonts_);
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (comic_button(etch::id("prismt_conc_dec"), etch::str_lit("-"), etch::kInvalidIcon,
                         ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, sd.max_concurrency <= 1, 26.0f)) {
            sd.max_concurrency = std::max(1, sd.max_concurrency - 1);
        }
        if (comic_button(etch::id("prismt_conc_inc"), etch::str_lit("+"), etch::kInvalidIcon,
                         ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, sd.max_concurrency >= 8, 26.0f)) {
            sd.max_concurrency = std::min(8, sd.max_concurrency + 1);
        }
        etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});
        static constexpr std::array<int, 4> kLocalConcPresets = {1, 2, 4, 8};
        for (size_t i = 0u; i < kLocalConcPresets.size(); ++i) {
            char pb[8] = {};
            std::snprintf(pb, sizeof(pb), "%d", kLocalConcPresets[i]);
            if (modal_chip(etch::id_index(etch::id("prismt_conc_pre"), static_cast<uint32_t>(i)),
                           etch::str_cstr(pb), sd.max_concurrency == kLocalConcPresets[i],
                           palette_.primary, palette_, fonts_)) {
                sd.max_concurrency = kLocalConcPresets[i];
            }
        }
        etch::end_box();
        etch::text(tr(lang, "多页任务同时分析/去字的页数；6GB 显存推荐 1~2，12GB+ 可开 3~4",
                      "Pages analyzed and inpainted simultaneously; 1-2 for 6GB VRAM, 3-4 for 12GB+"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();

        card_divider();

        // 2b. LLM max concurrency (llm_max_concurrency 1-16)
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 5.0f});
        etch::text(tr(lang, "LLM 并发请求数", "LLM Max Concurrency"), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        {
            char val_buf[24] = {};
            std::snprintf(val_buf, sizeof(val_buf), (lang == UiLang::Zh) ? "%d 路" : "%d req", sd.llm_max_concurrency);
            comic_badge(etch::str_cstr(val_buf), palette_.subtle_tint, palette_.impact, palette_.border_strong, fonts_);
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (comic_button(etch::id("prismt_llm_conc_dec"), etch::str_lit("-"), etch::kInvalidIcon,
                         ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, sd.llm_max_concurrency <= 1, 26.0f)) {
            sd.llm_max_concurrency = std::max(1, sd.llm_max_concurrency - 1);
        }
        if (comic_button(etch::id("prismt_llm_conc_inc"), etch::str_lit("+"), etch::kInvalidIcon,
                         ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, sd.llm_max_concurrency >= 16, 26.0f)) {
            sd.llm_max_concurrency = std::min(16, sd.llm_max_concurrency + 1);
        }
        etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});
        static constexpr std::array<int, 5> kLlmConcPresets = {1, 2, 4, 8, 12};
        for (size_t i = 0u; i < kLlmConcPresets.size(); ++i) {
            char pb[8] = {};
            std::snprintf(pb, sizeof(pb), "%d", kLlmConcPresets[i]);
            if (modal_chip(etch::id_index(etch::id("prismt_llm_conc_pre"), static_cast<uint32_t>(i)),
                           etch::str_cstr(pb), sd.llm_max_concurrency == kLlmConcPresets[i],
                           palette_.impact, palette_, fonts_)) {
                sd.llm_max_concurrency = kLlmConcPresets[i];
            }
        }
        etch::end_box();
        etch::text(tr(lang, "整话翻译时并发调用 LLM 接口的上限；遇 API 限流可调低",
                      "Maximum concurrent LLM API calls across a chapter window; lower if rate-limited"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();

        card_divider();

        // 2c. Batch size
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 12.0f, .align_y = etch::AlignY::Center});
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 3.0f});
        etch::begin_box({.axis = etch::Axis::Row, .gap = 6.0f, .align_y = etch::AlignY::Center});
        etch::text(tr(lang, "单批气泡合并上限", "Bubble Batch Size"), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        {
            char bb[24] = {};
            std::snprintf(bb, sizeof(bb), (lang == UiLang::Zh) ? "%d 气泡" : "%d max", sd.batch_size);
            comic_badge(etch::str_cstr(bb), palette_.surface, palette_.ink_secondary, palette_.border_strong, fonts_);
        }
        etch::end_box();
        etch::text(tr(lang, "单次请求最多合并的气泡数", "Maximum bubbles merged into one LLM request"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();
        float batch_f = static_cast<float>(std::clamp(sd.batch_size, 1, 64));
        if (etch::slider({
                .id = etch::id("prismt_set_batch"),
                .label = tr(lang, "批大小", "Batch"),
                .value = &batch_f,
                .min_value = 1.0f,
                .max_value = 64.0f,
                .step = 1.0f,
                .format = "%.0f",
                .width = etch::Sizing::fixed(206.0f),
                .height_px = 24.0f,
                .fill_color = palette_.primary,
                .text_color = palette_.ink_secondary,
                .track_color = palette_.chrome,
                .thumb_color = palette_.impact,
            })) {
            sd.batch_size = static_cast<int>(batch_f + 0.5f);
        }
        etch::end_box();

        card_divider();

        // 2d. LLM timeout (llm_timeout_seconds 30-600s + quick chips)
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 6.0f});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 12.0f, .align_y = etch::AlignY::Center});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
        etch::text(tr(lang, "LLM 请求超时", "LLM Request Timeout"), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        {
            char tb[24] = {};
            std::snprintf(tb, sizeof(tb), "%d s", sd.timeout_s);
            comic_badge(etch::str_cstr(tb), palette_.surface, palette_.ink_secondary, palette_.border_strong, fonts_);
        }
        etch::end_box();
        float timeout_f = static_cast<float>(std::clamp(sd.timeout_s, 30, 600));
        if (etch::slider({
                .id = etch::id("prismt_set_timeout"),
                .label = tr(lang, "秒 (s)", "Seconds"),
                .value = &timeout_f,
                .min_value = 30.0f,
                .max_value = 600.0f,
                .step = 15.0f,
                .format = "%.0f",
                .width = etch::Sizing::fixed(206.0f),
                .height_px = 24.0f,
                .fill_color = palette_.primary,
                .text_color = palette_.ink_secondary,
                .track_color = palette_.chrome,
                .thumb_color = palette_.impact,
            })) {
            sd.timeout_s = static_cast<int>(timeout_f + 0.5f);
        }
        etch::end_box();
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true});
        etch::text(tr(lang, "快捷预设：", "Presets:"), {.color = palette_.ink_muted, .font_size_px = 11.0f, .font_id = fonts_.sans});
        static constexpr std::array<int, 4> kTimeoutPresets = {60, 120, 300, 600};
        for (size_t i = 0u; i < kTimeoutPresets.size(); ++i) {
            char tpb[16] = {};
            std::snprintf(tpb, sizeof(tpb), "%ds", kTimeoutPresets[i]);
            if (modal_chip(etch::id_index(etch::id("prismt_set_timeout_pre"), static_cast<uint32_t>(i)),
                           etch::str_cstr(tpb), sd.timeout_s == kTimeoutPresets[i],
                           palette_.primary, palette_, fonts_)) {
                sd.timeout_s = kTimeoutPresets[i];
            }
        }
        etch::end_box();
        etch::end_box();

        card_divider();

        // 2e. Reasoning effort
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 5.0f});
        etch::text(tr(lang, "模型推理深度", "Reasoning Effort"), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        for (size_t i = 0u; i < kReasoningEfforts.size(); ++i) {
            if (modal_chip(etch::id_index(etch::id("prismt_set_eff"), static_cast<uint32_t>(i)),
                           str_sv(tr_reasoning_effort(lang, kReasoningEfforts[i])),
                           sd.reasoning_effort_idx == static_cast<int>(i),
                           palette_.primary, palette_, fonts_)) {
                sd.reasoning_effort_idx = static_cast<int>(i);
            }
        }
        etch::end_box();
        etch::text(tr(lang, "仅推理模型生效，开启会明显增加单页耗时",
                      "Applies to reasoning models only; enabling significantly increases page latency"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();

        card_divider();

        // 2f. Translation memory cache size
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 5.0f});
        etch::text(tr(lang, "翻译记忆缓存", "Translation Cache"), {
            .color = palette_.ink,
            .font_size_px = 12.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        const auto& tc = state_.health.translation_cache;
        if (tc.capacity > 0 || tc.entries > 0 || tc.hits > 0 || tc.misses > 0) {
            char cstats[64] = {};
            std::snprintf(cstats, sizeof(cstats), "%d/%d · %lld/%lld",
                          tc.entries, tc.capacity,
                          static_cast<long long>(tc.hits),
                          static_cast<long long>(tc.misses));
            comic_badge(etch::str_cstr(cstats), with_alpha(palette_.cyan, 24u), palette_.cyan,
                        with_alpha(palette_.cyan, 110u), fonts_);
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        static constexpr std::array<int, 5> kCachePresets = {0, 128, 512, 1024, 2048};
        for (size_t i = 0u; i < kCachePresets.size(); ++i) {
            const int cap = kCachePresets[i];
            char cbuf[16] = {};
            etch::Str label = {};
            if (cap == 0) {
                label = tr(lang, "关闭", "Off");
            } else {
                std::snprintf(cbuf, sizeof(cbuf), "%d", cap);
                label = etch::str_cstr(cbuf);
            }
            if (modal_chip(etch::id_index(etch::id("prismt_set_tcache"), static_cast<uint32_t>(i)),
                           label, sd.translation_cache_size == cap,
                           palette_.primary, palette_, fonts_)) {
                sd.translation_cache_size = cap;
            }
        }
        etch::end_box();
        etch::text(tr(lang, "缓存重复台词的翻译与备选译文结果，减少模型重复调用并降低成本",
                      "Caches translations and alternatives for repeated phrasing to reduce redundant LLM calls"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();

        etch::end_box(); // end Card 2

        // Card 3: Visual Runtime & Local Models
        {
            const auto& ss = state_.setup_status;
            char mcnt[32] = {};
            if (!ss.models.empty()) {
                std::snprintf(mcnt, sizeof(mcnt), "%d / %zu", ss.ready_model_count(), ss.models.size());
            }
            const etch::Color card_border = (state_.setup_loaded && !ss.ready) ? palette_.amber : palette_.border;
            begin_settings_card(tr(lang, "视觉引擎与本地模型", "VISUAL RUNTIME & MODELS"),
                                etch::str_cstr(mcnt), palette_.emerald, card_border);

            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 5.0f});
            comic_badge(ss.runtime_ready ? tr(lang, "视觉引擎已就绪", "Runtime Ready") : tr(lang, "视觉引擎待安装", "Runtime Missing"),
                        with_alpha(ss.runtime_ready ? palette_.emerald : palette_.amber, 30u),
                        ss.runtime_ready ? palette_.emerald : palette_.amber,
                        with_alpha(ss.runtime_ready ? palette_.emerald : palette_.amber, 130u), fonts_);
            for (const auto& m : ss.models) {
                const etch::Color mc = m.ready ? palette_.emerald : palette_.amber;
                const std::string mlbl = (m.name.empty() ? m.id : m.name) + (m.ready ? " ✓" : "");
                comic_badge(to_etch_str(mlbl), with_alpha(mc, 24u), mc, with_alpha(mc, 120u), fonts_);
            }
            etch::end_box();

            render_setup_controls_(true);
            etch::end_box(); // end Card 3
        }
    } else if (sd.active_tab == SettingsTab::General) {
        // Tab 2: Appearance & General
        begin_settings_card(tr(lang, "界面与主题", "INTERFACE"),
                            tr(lang, "即时生效", "INSTANT"), palette_.primary);

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center});
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 2.0f});
        etch::text(tr(lang, "界面语言", "Interface Language"), {.color = palette_.ink, .font_size_px = 12.5f, .font_id = fonts_.bold});
        etch::text(tr(lang, "切换工作台菜单、提示与检查器显示语言", "Switch menus, tooltips, and inspector labels"),
                   {.color = palette_.ink_muted, .font_size_px = 11.0f, .font_id = fonts_.sans});
        etch::end_box();
        if (modal_chip(etch::id("prismt_set_lang_zh"), etch::str_lit("简体中文"),
                       state_.ui_lang == UiLang::Zh, palette_.primary, palette_, fonts_)) {
            set_language(UiLang::Zh, true);
        }
        if (modal_chip(etch::id("prismt_set_lang_en"), etch::str_lit("English"),
                       state_.ui_lang == UiLang::En, palette_.primary, palette_, fonts_)) {
            set_language(UiLang::En, true);
        }
        etch::end_box();

        card_divider();

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center});
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 2.0f});
        etch::text(tr(lang, "配色主题", "Color Theme"), {.color = palette_.ink, .font_size_px = 12.5f, .font_id = fonts_.bold});
        etch::text(tr(lang, "明亮漫画纸面或深靛夜间模式", "Crisp Sakuga Paper light or Midnight Ink dark theme"),
                   {.color = palette_.ink_muted, .font_size_px = 11.0f, .font_id = fonts_.sans});
        etch::end_box();
        if (modal_chip(etch::id("prismt_set_th_light"), tr(lang, "浅色", "Light"),
                       !state_.dark_mode, palette_.primary, palette_, fonts_)) {
            if (state_.dark_mode) toggle_theme();
        }
        if (modal_chip(etch::id("prismt_set_th_dark"), tr(lang, "深色", "Dark"),
                       state_.dark_mode, palette_.primary, palette_, fonts_)) {
            if (!state_.dark_mode) toggle_theme();
        }
        etch::end_box();

        card_divider();

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 12.0f, .align_y = etch::AlignY::Center});
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 2.0f});
        etch::text(tr(lang, "界面动效", "Animations & VFX"), {.color = palette_.ink, .font_size_px = 12.5f, .font_id = fonts_.bold});
        etch::text(tr(lang, "开启按钮微交互反馈、提交动效与平滑过渡（自动遵循系统减少动态效果设置）",
                      "Enable micro-interactions, commit burst VFX, and smooth spring transitions"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();
        if (etch::toggle_switch({
                .id = etch::id("prismt_set_vfx_chk"),
                .value = &state_.vfx_enabled,
                .track_width_px = 36.0f,
                .track_height_px = 20.0f,
                .on_color = palette_.impact,
                .off_color = switch_off_bg,
                .thumb_color = switch_thumb,
                .border_color = palette_.border_strong,
                .border_width = 1.0f,
            })) {
            fx_.set_enabled(state_.vfx_enabled);
        }
        etch::end_box();

        etch::end_box(); // end Card 1

        // Card 2: Default translation preferences
        begin_settings_card(tr(lang, "默认翻译偏好", "DEFAULTS"),
                            tr(lang, "BCP-47", "BCP-47"), palette_.impact);
        etch::text(tr(lang, "默认目标语言", "DEFAULT TARGET LANGUAGE"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});

        struct TargetLangPreset {
            const char* code;
            const char* zh_label;
            const char* en_label;
        };
        static constexpr std::array<TargetLangPreset, 5> kTargetLangPresets = {{
            {"zh-CN", "zh-CN · 简中", "zh-CN"},
            {"en",    "en · 英文",    "en"},
            {"zh-TW", "zh-TW · 繁中", "zh-TW"},
            {"ja",    "ja · 日文",    "ja"},
            {"ko",    "ko · 韩文",    "ko"},
        }};
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true, .row_gap = 6.0f});
        for (size_t i = 0u; i < kTargetLangPresets.size(); ++i) {
            const auto& tp = kTargetLangPresets[i];
            const bool active = (std::string_view(sd.target_lang) == tp.code);
            if (modal_chip(etch::id_index(etch::id("prismt_set_tlang_pre"), static_cast<uint32_t>(i)),
                           etch::str_cstr((lang == UiLang::Zh) ? tp.zh_label : tp.en_label),
                           active, palette_.primary, palette_, fonts_)) {
                copy_str_to_buf(tp.code, sd.target_lang, sizeof(sd.target_lang));
            }
        }
        etch::end_box();

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center});
        auto tlang_d = modal_input_desc(etch::id("prismt_set_lang"), sd.target_lang, sizeof(sd.target_lang),
                                        etch::str_lit("zh-CN"), palette_, fonts_);
        tlang_d.width = etch::Sizing::fixed(200.0f);
        tlang_d.background = palette_.surface;
        etch::text_input(tlang_d);
        etch::text(tr(lang, "支持直接输入任意目标语言代码（如 fr、es、de）", "Or enter any custom BCP-47 language code"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();

        card_divider();

        // Translation Style
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 6.0f});
        etch::text(tr(lang, "默认翻译风格", "TRANSLATION STYLE"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true, .row_gap = 6.0f});
        for (size_t i = 0u; i < kTranslationStyles.size(); ++i) {
            if (modal_chip(etch::id_index(etch::id("prismt_set_tstyle"), static_cast<uint32_t>(i)),
                           str_sv(tr_translation_style(lang, kTranslationStyles[i])),
                           sd.translation_style_idx == static_cast<int>(i),
                           palette_.primary, palette_, fonts_)) {
                sd.translation_style_idx = static_cast<int>(i);
            }
        }
        etch::end_box();
        etch::end_box();

        card_divider();

        // Translation Context / Work Brief
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::text(tr(lang, "全局翻译语境 / 作品背景", "TRANSLATION CONTEXT / WORK BRIEF"),
                   {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
        auto tctx_d = modal_input_desc(etch::id("prismt_set_tctx"), sd.translation_context, sizeof(sd.translation_context),
                                       tr(lang, "例如：校园喜剧、保留日式敬语、避免现代网络流行语...",
                                          "e.g. Slice-of-life comedy, keep honorifics, avoid modern slang..."),
                                       palette_, fonts_);
        tctx_d.height = etch::Sizing::fixed(64.0f);
        tctx_d.multiline = true;
        tctx_d.word_wrap = true;
        tctx_d.background = palette_.surface;
        etch::text_input(tctx_d);
        etch::text(tr(lang, "注入翻译与润色提示词作为全局背景说明，帮助保持语气与术语一致",
                      "Injected as background guidance into translation and refinement prompts to keep tone consistent"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();

        etch::end_box(); // end Card 2
    } else {
        // Tab 3: Network & Service
        begin_settings_card(tr(lang, "出站网络代理", "NETWORK PROXY"),
                            tr(lang, "HTTP / SOCKS5", "HTTP / SOCKS5"), palette_.cyan);
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::text(tr(lang, "HTTP / SOCKS5 代理地址", "HTTP / SOCKS5 PROXY URL"),
                   {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
        auto proxy_d = modal_input_desc(etch::id("prismt_set_proxy"), sd.proxy_url, sizeof(sd.proxy_url),
                                        etch::str_lit("http://127.0.0.1:7890  /  socks5://127.0.0.1:1080"), palette_, fonts_);
        proxy_d.background = palette_.surface;
        if (etch::text_input(proxy_d).changed) sd.connection_changed();
        etch::text(tr(lang, "作用于 LLM 接口、模型权重下载与在线漫画源；留空直连",
                      "Applies to LLM requests, model weight downloads, and online comic sources; leave blank for direct"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box();
        etch::end_box(); // end Card 1

        // Card 2: Local / Remote Backend Service Connection
        const etch::Str svc_meta = state_.demo_mode
            ? tr(lang, "演示模式", "DEMO MODE")
            : (state_.daemon_online ? tr(lang, "已连接", "CONNECTED") : tr(lang, "未连接", "OFFLINE"));
        begin_settings_card(tr(lang, "后台服务连接", "LOCAL / REMOTE SERVICE"),
                            svc_meta, palette_.primary);

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f});
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
        etch::text(tr(lang, "服务地址", "SERVICE URL"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
        auto surl_d = modal_input_desc(etch::id("prismt_set_url"), sd.server_url, sizeof(sd.server_url),
                                       etch::str_lit("http://127.0.0.1:3090"), palette_, fonts_);
        surl_d.background = palette_.surface;
        if (etch::text_input(surl_d).changed) sd.admin_token[0] = 0;
        etch::end_box();
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
        etch::text(tr(lang, "访问令牌", "ACCESS TOKEN"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
        auto tok_d = modal_input_desc(etch::id("prismt_set_tok"), sd.admin_token, sizeof(sd.admin_token),
                                      is_local_server_url(sd.server_url)
                                          ? tr(lang, "自动从本地读取", "Use local token")
                                          : tr(lang, "输入此服务的令牌", "Enter server token"), palette_, fonts_);
        tok_d.background = palette_.surface;
        tok_d.password = true;
        etch::text_input(tok_d);
        etch::end_box();
        etch::end_box();

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center});
        if (comic_button(etch::id("prismt_set_reconn"), tr(lang, "应用地址并重连", "Apply & Reconnect"),
                         icons_.refresh, ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false,
                         30.0f)) {
            if (state_.demo_mode || state_.server_url != sd.server_url || state_.admin_token != sd.admin_token) {
                stop_search_();
                state_.reading = {};
                state_.source_draft = {};
                state_.sources.clear();
                state_.daemon_online = false;
                state_.daemon_launching = state_.daemon_launch_failed = false;
                book_request_ = reader_chapter_request_ = 0;
                clear_page_view_();
                state_.clear_preview();
                state_.selected_page_id = state_.selected_work_id = 0;
                state_.pages.clear();
                state_.works.clear();
                state_.library_loaded = state_.library_refresh_failed = false;
                state_.imported_fonts.clear();
                state_.jobs_version = 0;
                state_.jobs.clear();
                state_.active_job.reset();
                state_.last_active_job_id.clear();
                state_.last_active_job_status.clear();
                state_.stats = {};
                state_.personas = {};
                for (auto& [key, draft] : state_.bubble_drafts) {
                    if (draft.submitted && key.library == state_.draft_library()) draft.finish(false);
                }
                state_.sse_connected = false;
                state_.checking_update = false;
                state_.exports_in_flight = 0;
                state_.import_draft.submitting = false;
                state_.setup_loaded = false;
                state_.setup_status = {};
                state_.health = {};
                sd.saving = sd.loaded = false;
                sd.llm_api_key[0] = 0;
                sd.llm_base_url[0] = 0;
                sd.llm_model[0] = 0;
                sd.preset_idx = -1;
                sd.bundle = {};
                sd.connection_changed();
                state_.page_writes.clear();
                state_.vision = {};
                state_.retranslate_request = 0;
            }
            state_.demo_mode = false;
            state_.server_url = sd.server_url;
            state_.admin_token = sd.admin_token;
            refresh_local_token_if_needed_();
            bridge_.set_endpoint(state_.server_url, state_.admin_token);
            bridge_.start(ctx_, !state_.headless_mode);
            bridge_.refresh_bootstrap();
            sd.loaded = false;
            sd.load_request = bridge_.fetch_settings();
            push_toast_(tr_cstr(lang, "服务地址已更新", "Service Endpoint Updated"), state_.server_url, ToastLevel::Info);
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (!sd.bundle.settings_file.empty()) {
            const std::string cfg_lbl = std::string(tr_cstr(lang, "配置：", "Config: ")) + sd.bundle.settings_file;
            etch::text(to_etch_str(cfg_lbl), {
                .color = palette_.ink_muted,
                .font_size_px = 10.5f,
                .font_id = fonts_.mono,
                .wrap = false,
                .ellipsis = true,
            });
        }
        etch::end_box();

        etch::text(tr(lang, "默认自动连接本机 prismtd 服务；如需接入局域网或远程 GPU 主机，可在此修改地址与访问令牌",
                      "Connects to local prismtd automatically; override URL and token here to attach to a remote GPU host"), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = true,
        });
        etch::end_box(); // end Card 2
    }

    etch::end_box(); // end right content pane
    etch::end_box(); // end split row

    // Footer bar (52 px fixed height)
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(52.0f),
        .padding = etch::Padding::xy(16.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 1.0f, 0.0f},
    });
    if (comic_button(etch::id("prismt_set_test"),
                     sd.test_request ? tr(lang, "测试中...", "Testing LLM...") : tr(lang, "测试 LLM", "Test LLM"),
                     icons_.zap, ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, sd.test_request || !sd.loaded || !sd.llm_model[0] || !sd.llm_base_url[0], 32.0f)) {
        sd.active_tab = SettingsTab::Model;
        if (state_.demo_mode) {
            sd.test_result = TestLlmOutcome{.ok = true, .latency_ms = 248, .model = sd.llm_model[0] ? sd.llm_model : "gpt-4.1-mini", .reasoning_effort = "omit"};
            push_toast_(tr_cstr(lang, "演示 LLM 探测", "Demo LLM Probe"),
                        tr_cstr(lang, "模拟响应延迟 248 ms", "248 ms simulated latency"),
                        ToastLevel::Success);
        } else {
            sd.test_request = bridge_.test_llm(sd.build_payload());
        }
    }
    if (comic_button(etch::id("prismt_set_about"), tr(lang, "关于与检查更新", "About & Updates"), icons_.info,
                     ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 32.0f)) {
        open_modal(ActiveModal::About);
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_set_cancel"), tr(lang, "关闭", "Close"), etch::kInvalidIcon,
                     ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 32.0f)) {
        close_modal();
    }
    if (comic_button(etch::id("prismt_set_save"),
                     sd.saving ? tr(lang, "保存中...", "Saving...") : tr(lang, "保存并应用", "Save & Apply"),
                     icons_.check, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, sd.saving || !sd.loaded, 32.0f)) {
        if (state_.demo_mode) {
            close_modal();
            push_toast_(tr_cstr(lang, "设置已保存（演示）", "Settings Saved (Demo)"),
                        tr_cstr(lang, "已更新演示工作台配置", "Updated demo workspace settings"),
                        ToastLevel::Success);
        } else {
            sd.saving = true;
            bridge_.save_settings(sd.build_payload());
        }
    }
    etch::end_box();

    etch::end_box();
    etch::end_focus_scope();
    etch::end_box();
    etch::pop_layer();

    if (etch::clicked(kBackdropId)) {
        close_modal();
    }
}

void StudioApp::render_about_modal_(float opacity) {
    const UiLang lang = state_.ui_lang;
    const uint32_t kBackdropId = etch::id("prismt_abt_backdrop");
    const uint32_t kCardId = etch::id("prismt_abt_card");

    etch::push_layer({.opacity = opacity});
    etch::begin_box({
        .id = kBackdropId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(state_.viewport.x),
        .height = etch::Sizing::fixed(state_.viewport.y),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.dark ? etch::Color::rgba8(6, 5, 18, 170) : etch::Color::rgba8(22, 18, 54, 100),
        .z_index = 180,
        .backdrop_blur = 10.0f,
        .hitbox_behavior = etch::HitboxBehavior::BlockMouse,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::all(0.0f),
    });

    etch::begin_focus_scope(etch::id("prismt_abt_focus_scope"), true);

    etch::BoxDesc card = {};
    card.id = kCardId;
    card.axis = etch::Axis::Col;
    card.width = etch::Sizing::fixed(std::min(560.0f, state_.viewport.x - 40.0f));
    card.height = etch::Sizing::fit(0.0f, state_.viewport.y - 60.0f);
    card.background = palette_.surface;
    card.border_color = palette_.border_strong;
    card.border_width = 1.0f;
    card.radius = etch::Corners::all(13.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_studio_elevation(card, palette_, 1.5f);
    etch::begin_box(card);

    etch::set_a11y_override({
        .element_id = kCardId,
        .role = etch::A11yRole::Dialog,
        .label = etch::str_lit("About Prism-T"),
        .add_states = etch::A11yState_Modal,
        .has_role = true,
        .has_label = true,
    });

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(44.0f),
        .padding = etch::Padding::xy(16.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::icon({.icon_id = icons_.info, .size_px = 16.0f, .color = palette_.primary});
    etch::text(tr(lang, "关于 Prism-T", "ABOUT PRISM-T"), {
        .color = palette_.ink,
        .font_size_px = 13.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.6f,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_abt_x"), etch::Str{}, icons_.close, ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 26.0f)) {
        close_modal();
    }
    etch::end_box();

    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(18.0f),
        .gap = 14.0f,
        .scroll_y = true,
    });

    // Brand Identity Header
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 14.0f, .align_y = etch::AlignY::Center});
    icons_.draw_logo(52.0f);

    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::begin_box({.axis = etch::Axis::Row, .gap = 8.0f, .align_y = etch::AlignY::Center});
    etch::text(etch::str_lit("Prism-T"), {
        .color = palette_.ink,
        .font_size_px = 18.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.4f,
    });
    comic_badge(etch::str_lit("v" PRISMT_APP_VERSION),
                with_alpha(palette_.primary, palette_.dark ? 48u : 24u),
                palette_.primary, palette_.primary, fonts_);
    comic_badge(etch::str_lit("GPL-3.0"), palette_.chrome, palette_.ink_muted, palette_.border_strong, fonts_);
    etch::end_box();
    etch::text(tr(lang, "无损原画漫画与条漫本地化工作台（非掩膜像素 L_inf == 0 严格保留）",
                  "Bit-exact manga & webtoon localization studio (L_inf == 0 unmasked preservation)"), {
        .color = palette_.ink_secondary,
        .font_size_px = 12.0f,
        .font_id = fonts_.sans,
        .wrap = true,
    });
    etch::end_box();
    etch::end_box();

    // Updates & Official Links Card
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(12.0f),
        .gap = 10.0f,
        .background = palette_.canvas,
        .border_color = palette_.border_strong,
        .border_width = 1.0f,
        .radius = etch::Corners::all(10.0f),
    });
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .align_y = etch::AlignY::Center});
    etch::text(tr(lang, "更新与官方链接", "UPDATES & OFFICIAL LINKS"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.4f,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_abt_check_upd"),
                     state_.checking_update ? tr(lang, "检查中...", "Checking...") : tr(lang, "检查更新", "Check for Updates"),
                     icons_.refresh, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, state_.checking_update, 28.0f)) {
        trigger_update_check_(false);
    }
    etch::end_box();

    if (state_.checking_update) {
        etch::text(tr(lang, "正在连接 GitHub Releases 检查最新版本...", "Checking GitHub Releases for latest version..."), {
            .color = palette_.ink_muted,
            .font_size_px = 11.5f,
            .font_id = fonts_.mono,
        });
    } else if (state_.update_check.checked) {
        const auto& uc = state_.update_check;
        if (!uc.error.empty()) {
            etch::text(tr(lang, "当前处于离线状态或无法访问更新接口，您可以直接打开下方发布页查看最新版本。",
                          "Unable to reach update server right now. Open Releases below to check manually."), {
                .color = palette_.ink_muted,
                .font_size_px = 11.5f,
                .font_id = fonts_.sans,
                .wrap = true,
            });
        } else if (uc.update_available) {
            etch::begin_box({
                .axis = etch::Axis::Row,
                .width = etch::Sizing::grow(),
                .padding = etch::Padding::xy(10.0f, 7.0f),
                .gap = 8.0f,
                .align_y = etch::AlignY::Center,
                .background = with_alpha(palette_.impact, palette_.dark ? 44u : 24u),
                .border_color = palette_.impact,
                .border_width = 1.0f,
                .radius = etch::Corners::all(7.0f),
            });
            const std::string upd_msg = (lang == UiLang::Zh)
                ? ("发现新版本 " + uc.latest_version)
                : ("New version available: " + uc.latest_version);
            etch::text(to_etch_str(upd_msg), {
                .color = palette_.ink,
                .font_size_px = 12.0f,
                .font_id = fonts_.bold,
            });
            etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
            if (comic_button(etch::id("prismt_abt_dl_upd"), tr(lang, "前往下载", "Download"), icons_.download,
                             ComicBtnStyle::Accent, palette_, fonts_, &fx_, state_.viewport, false, 26.0f)) {
                const std::string& target = !uc.download_url.empty() ? uc.download_url
                                          : (!uc.release_url.empty() ? uc.release_url : std::string(PRISMT_RELEASES_URL));
                etch::open_url(to_etch_str(target));
            }
            etch::end_box();
        } else {
            etch::begin_box({.axis = etch::Axis::Row, .gap = 6.0f, .align_y = etch::AlignY::Center});
            etch::icon({.icon_id = icons_.check_circle, .size_px = 14.0f, .color = palette_.emerald});
            etch::text(tr(lang, "当前已是最新版本 v" PRISMT_APP_VERSION, "You are up to date (v" PRISMT_APP_VERSION ")"), {
                .color = palette_.emerald,
                .font_size_px = 12.0f,
                .font_id = fonts_.bold,
            });
            etch::end_box();
        }
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .wrap = true, .row_gap = 6.0f});
    if (comic_button(etch::id("prismt_abt_releases"), tr(lang, "发布与更新页 (Releases)", "Releases"), icons_.external_link,
                     ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, false, 29.0f)) {
        etch::open_url(etch::str_lit(PRISMT_RELEASES_URL));
    }
    if (comic_button(etch::id("prismt_abt_repo"), tr(lang, "项目主页 (GitHub)", "GitHub"), icons_.globe,
                     ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, false, 29.0f)) {
        etch::open_url(etch::str_lit(PRISMT_REPO_URL));
    }
    if (comic_button(etch::id("prismt_abt_issues"), tr(lang, "问题反馈 (Issues)", "Issues"), icons_.alert_circle,
                     ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 29.0f)) {
        etch::open_url(etch::str_lit(PRISMT_ISSUES_URL));
    }
    etch::end_box();
    etch::end_box();

    // Technology Stack & Open-Source Credits Card (Official attribution for Etch & Inlay!)
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(12.0f),
        .gap = 8.0f,
        .background = palette_.canvas,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(10.0f),
    });
    etch::text(tr(lang, "技术栈与开源致谢", "TECHNOLOGY & OPEN-SOURCE CREDITS"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.4f,
    });

    auto credit_row = [&](const char* name, const char* desc_zh, const char* desc_en) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .align_y = etch::AlignY::Center});
        etch::text(etch::str_cstr(name), {
            .color = palette_.primary,
            .font_size_px = 11.5f,
            .font_id = fonts_.mono,
            .wrap = false,
        });
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        etch::text(etch::str_cstr(tr_cstr(lang, desc_zh, desc_en)), {
            .color = palette_.ink_secondary,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = false,
        });
        etch::end_box();
    };

    credit_row("Etch " ETCH_VERSION_STRING, "原生 GPU 界面引擎", "Native GPU UI Engine");
    credit_row("Inlay " INLAY_VERSION_STRING, "富文本与声明式面板组件", "Rich Document & Surface Components");
    credit_row("SDL3 · HarfBuzz · SQLite", "跨平台窗口、字体整形与本地存储", "Windowing, Text Shaping & Storage");

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f), .background = palette_.border});

    etch::text(tr(lang, "视觉模型致谢：Comic Text Detector · AnimeMangaInpainting (LaMa) · manga-ocr-nar-small (CC BY-NC-SA 4.0)",
                  "Visual Models: Comic Text Detector · AnimeMangaInpainting (LaMa) · manga-ocr-nar-small (CC BY-NC-SA 4.0)"), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.sans,
        .wrap = true,
    });
    etch::end_box();

    // Keyboard Shortcuts Quick Reference Card
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(12.0f),
        .gap = 8.0f,
        .background = palette_.canvas,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(10.0f),
    });
    etch::text(tr(lang, "常用快捷键速查", "KEYBOARD SHORTCUTS"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.4f,
    });
    auto shortcut_row = [&](const char* keys, const char* desc_zh, const char* desc_en) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .align_y = etch::AlignY::Center});
        etch::text(etch::str_cstr(tr_cstr(lang, desc_zh, desc_en)), {
            .color = palette_.ink_secondary,
            .font_size_px = 11.0f,
            .font_id = fonts_.sans,
            .wrap = false,
        });
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        panel_controls::keycap_badge(etch::str_cstr(keys), palette_, fonts_);
        etch::end_box();
    };
    shortcut_row("1 / 2 / 3 / 4 / 5", "切换视图：成图 / 原图 / 底图 / 斜切 / 差异", "Views: Final / Raw / Clean / Split / Diff");
    shortcut_row("B / F / Z / N / 0", "气泡框 / 阅读流 / 放大镜 / 新建框 / 适应视口", "Boxes / Flow / Loupe / New Box / Fit");
    shortcut_row("[ / ] / R", "上一页 / 下一页 / 沉浸阅读器", "Prev Page / Next Page / Reader");
    shortcut_row("Ctrl+Enter", "提交本页气泡草稿并重渲 Z1", "Commit page bubble drafts & re-render Z1");
    shortcut_row("Ctrl+Z / Ctrl+Shift+Z", "撤销 / 重做页面编辑", "Undo / Redo page edits");
    shortcut_row("Ctrl+K / Ctrl+O / Ctrl+,", "命令面板 / 导入漫画 / 打开设置", "Command Palette / Import / Settings");
    shortcut_row("Ctrl+Shift+L / G", "切换深浅主题 / 切换中英文界面", "Toggle Theme / Toggle Language");
    etch::end_box();

    etch::end_box();

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(16.0f, 11.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 1.0f, 0.0f},
    });
    etch::text(etch::str_lit("Copyright (C) 2026 Prism-T Contributors"), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_abt_close"), tr(lang, "关闭", "Close"), etch::kInvalidIcon,
                     ComicBtnStyle::Primary, palette_, fonts_, nullptr, state_.viewport, false, 30.0f)) {
        close_modal();
    }
    etch::end_box();

    etch::end_box();
    etch::end_focus_scope();
    etch::end_box();
    etch::pop_layer();

    if (etch::clicked(kBackdropId)) {
        close_modal();
    }
}

}
