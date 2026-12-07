#include "studio_app.h"

#include <inlay/inlay_c.h>
#include <SDL3/SDL_keycode.h>

#include <algorithm>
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
    const StudioFonts& fonts) noexcept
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
    if (pres_pal.visible) {
        render_command_palette_(pres_pal.opacity);
    }

    const auto pres_imp = etch::presence(etch::id("prismt_pres_import"),
                                         state_.active_modal == ActiveModal::ImportTranslate,
                                         etch::SpringSpec::snappy());
    if (pres_imp.visible) {
        render_import_modal_(pres_imp.opacity);
    }

    const auto pres_set = etch::presence(etch::id("prismt_pres_settings"),
                                         state_.active_modal == ActiveModal::Settings,
                                         etch::SpringSpec::snappy());
    if (pres_set.visible) {
        render_settings_modal_(pres_set.opacity);
    }

    const auto pres_abt = etch::presence(etch::id("prismt_pres_about"),
                                         state_.active_modal == ActiveModal::About,
                                         etch::SpringSpec::snappy());
    if (pres_abt.visible) {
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
    card.border_color = palette_.dark ? palette_.primary : palette_.ink;
    card.border_width = 1.5f;
    card.radius = etch::Corners::all(12.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_comic_card_shadows(card, palette_, 1.5f);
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
            .border_color = sel ? palette_.primary : etch::Color::transparent(),
            .border_width = sel ? 1.0f : 0.0f,
            .radius = etch::Corners::all(7.0f),
            .continuous_corners = true,
        });

        etch::box({
            .width = etch::Sizing::fixed(3.0f),
            .height = etch::Sizing::fixed(16.0f),
            .background = sel ? palette_.impact : etch::Color::transparent(),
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
    auto& imp = state_.import_draft;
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
    card.border_color = palette_.dark ? palette_.primary : palette_.ink;
    card.border_width = 1.5f;
    card.radius = etch::Corners::all(12.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_comic_card_shadows(card, palette_, 1.5f);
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
    etch::text(tr(lang, "导入并翻译漫画", "IMPORT & TRANSLATE MANGA"), {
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
            {"Manga Pages & Archives", "png;jpg;jpeg;webp;bmp;cbz;zip"},
            {"All Files", "*"},
        };
        state_.pending_dialog = PendingDialogKind::ImportFiles;
        etch::open_file_dialog(ctx_, window_, kMangaFilters, nullptr,
                               static_cast<uint32_t>(PendingDialogKind::ImportFiles), true);
    }
    if (comic_button(etch::id("prismt_imp_pick_folder"), tr(lang, "选择文件夹...", "Choose Folder..."), icons_.folder,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 30.0f)) {
        open_folder_import_dialog_();
    }
    if (comic_button(etch::id("prismt_imp_pick_refs"), tr(lang, "无字参考版（可选）", "Ref Pages (Optional)"), icons_.layers,
                     ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 30.0f)) {
        static constexpr etch::FileDialogFilter kRefFilters[] = {
            {"Reference Images", "png;jpg;jpeg;webp"},
        };
        state_.pending_dialog = PendingDialogKind::ImportRefFiles;
        etch::open_file_dialog(ctx_, window_, kRefFilters, nullptr,
                               static_cast<uint32_t>(PendingDialogKind::ImportRefFiles), true);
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
        if (lang == UiLang::Zh) {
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

    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(120.0f), .gap = 4.0f});
    etch::text(tr(lang, "目标语言", "TARGET LANG"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_imp_lang"), imp.target_lang, sizeof(imp.target_lang),
                                      etch::str_lit("zh-CN"), palette_, fonts_));
    etch::end_box();
    etch::end_box();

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
    const bool can_submit = !imp.files.empty() && !imp.submitting;
    if (comic_button(etch::id("prismt_imp_submit"),
                     imp.submitting ? tr(lang, "正在上传...", "Uploading...") : tr(lang, "开始翻译任务", "Start Translation Job"),
                     icons_.play, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, !can_submit, 32.0f)) {
        if (state_.demo_mode) {
            close_modal();
            state_.jobs_drawer_open = true;
            trigger_demo_burst("開始!");
            push_toast_(tr_cstr(lang, "演示任务已入队", "Demo Job Queued"),
                        tr_cstr(lang, "连接 prismtd 服务后可运行真实 GPU 翻译管线", "Connect prismtd daemon to run real GPU pipeline"),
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

void StudioApp::render_settings_modal_(float opacity) {
    const UiLang lang = state_.ui_lang;
    auto& sd = state_.settings_draft;
    const uint32_t kBackdropId = etch::id("prismt_set_backdrop");
    const uint32_t kCardId = etch::id("prismt_set_card");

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
    card.width = etch::Sizing::fixed(std::min(650.0f, state_.viewport.x - 40.0f));
    card.height = etch::Sizing::fixed(std::min(680.0f, state_.viewport.y - 56.0f));
    card.background = palette_.surface;
    card.border_color = palette_.dark ? palette_.primary : palette_.ink;
    card.border_width = 1.5f;
    card.radius = etch::Corners::all(12.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_comic_card_shadows(card, palette_, 1.5f);
    etch::begin_box(card);

    etch::set_a11y_override({
        .element_id = kCardId,
        .role = etch::A11yRole::Dialog,
        .label = etch::str_lit("Studio and LLM Settings"),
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
    etch::icon({.icon_id = icons_.settings, .size_px = 16.0f, .color = palette_.primary});
    etch::text(tr(lang, "工作室与模型设置", "STUDIO, ENGINE & LLM SETTINGS"), {
        .color = palette_.ink,
        .font_size_px = 13.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.6f,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (comic_button(etch::id("prismt_set_x"), etch::Str{}, icons_.close, ComicBtnStyle::Ghost, palette_, fonts_, nullptr, state_.viewport, false, 26.0f)) {
        close_modal();
    }
    etch::end_box();

    etch::begin_box({
        .id = etch::id("prismt_set_body"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(16.0f),
        .gap = 12.0f,
        .background = palette_.surface,
        .clip_children = true,
        .scroll_y = true,
    });

    // 1. Interface Settings
    zed_section_header(tr(lang, "界面设置", "INTERFACE"),
                       tr(lang, "即时生效", "INSTANT"),
                       palette_, fonts_, palette_.primary);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 8.0f});
    etch::begin_box({.axis = etch::Axis::Row, .gap = 6.0f, .align_y = etch::AlignY::Center});
    etch::text(tr(lang, "语言", "Language"), {.color = palette_.ink_secondary, .font_size_px = 11.5f, .font_id = fonts_.bold});
    if (modal_chip(etch::id("prismt_set_lang_zh"), etch::str_lit("简体中文"),
                   state_.ui_lang == UiLang::Zh, palette_.primary, palette_, fonts_)) {
        set_language(UiLang::Zh, true);
    }
    if (modal_chip(etch::id("prismt_set_lang_en"), etch::str_lit("English"),
                   state_.ui_lang == UiLang::En, palette_.primary, palette_, fonts_)) {
        set_language(UiLang::En, true);
    }
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .gap = 6.0f, .align_y = etch::AlignY::Center});
    etch::text(tr(lang, "主题", "Theme"), {.color = palette_.ink_secondary, .font_size_px = 11.5f, .font_id = fonts_.bold});
    if (modal_chip(etch::id("prismt_set_th_light"), tr(lang, "浅色", "Light"),
                   !state_.dark_mode, palette_.primary, palette_, fonts_)) {
        if (state_.dark_mode) toggle_theme();
    }
    if (modal_chip(etch::id("prismt_set_th_dark"), tr(lang, "深色", "Dark"),
                   state_.dark_mode, palette_.primary, palette_, fonts_)) {
        if (!state_.dark_mode) toggle_theme();
    }
    etch::end_box();

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (etch::checkbox({
            .id = etch::id("prismt_set_vfx_chk"),
            .label = tr(lang, "界面动效", "Animations"),
            .checked = &state_.vfx_enabled,
            .box_size_px = 15.0f,
            .font_size_px = 12.0f,
            .accent = palette_.impact,
        })) {
        fx_.set_enabled(state_.vfx_enabled);
    }
    etch::end_box();

    // 2. Translation Model (LLM)
    const std::string key_meta = sd.bundle.llm_api_key_set
        ? (std::string(tr_cstr(lang, "已存密钥: ", "KEY: ")) + sd.bundle.llm_api_key_masked)
        : std::string(tr_cstr(lang, "未设密钥", "NO KEY"));
    zed_section_header(tr(lang, "翻译模型 (LLM)", "TRANSLATION MODEL (LLM)"),
                       to_etch_str(key_meta), palette_, fonts_, palette_.impact);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true, .row_gap = 5.0f});
    for (size_t i = 0u; i < kLlmProviderPresets.size(); ++i) {
        const auto& pr = kLlmProviderPresets[i];
        if (modal_chip(etch::id_index(etch::id("prismt_set_prov"), static_cast<uint32_t>(i)),
                       etch::str_cstr(pr.name),
                       sd.builtin_provider_idx == static_cast<int>(i), palette_.impact, palette_, fonts_)) {
            sd.builtin_provider_idx = static_cast<int>(i);
            sd.preset_idx = -1;
            copy_str_to_buf(pr.base_url, sd.llm_base_url, sizeof(sd.llm_base_url));
            copy_str_to_buf(pr.default_model, sd.llm_model, sizeof(sd.llm_model));
            sd.llm_vision = pr.supports_vision;
        }
    }
    etch::end_box();

    std::vector<size_t> extra_presets;
    extra_presets.reserve(sd.bundle.local_presets.size());
    for (size_t i = 0u; i < sd.bundle.local_presets.size(); ++i) {
        const auto& pr = sd.bundle.local_presets[i];
        bool is_builtin_dup = false;
        for (const auto& bp : kLlmProviderPresets) {
            if (pr.base_url == bp.base_url && pr.model_id == bp.default_model) {
                is_builtin_dup = true;
                break;
            }
        }
        if (!is_builtin_dup) {
            extra_presets.push_back(i);
        }
    }

    if (!extra_presets.empty()) {
        char extra_lbl[64] = {};
        if (lang == UiLang::Zh) {
            std::snprintf(extra_lbl, sizeof(extra_lbl),
                          sd.show_local_presets ? "收起已发现本地模型 (%zu)" : "展开已发现本地模型 (%zu)",
                          extra_presets.size());
        } else {
            std::snprintf(extra_lbl, sizeof(extra_lbl),
                          sd.show_local_presets ? "Hide Local Models (%zu)" : "Show Local Models (%zu)",
                          extra_presets.size());
        }
        if (modal_chip(etch::id("prismt_set_local_pre_tog"), etch::str_cstr(extra_lbl),
                       sd.show_local_presets, palette_.primary, palette_, fonts_)) {
            sd.show_local_presets = !sd.show_local_presets;
        }
        if (sd.show_local_presets) {
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true, .row_gap = 5.0f});
            for (size_t idx : extra_presets) {
                const auto& pr = sd.bundle.local_presets[idx];
                if (modal_chip(etch::id_index(etch::id("prismt_set_pre"), static_cast<uint32_t>(idx)),
                               to_etch_str(pr.display_name.empty() ? pr.model_id : pr.display_name),
                               sd.preset_idx == static_cast<int>(idx), palette_.primary, palette_, fonts_)) {
                    sd.preset_idx = static_cast<int>(idx);
                    sd.builtin_provider_idx = -1;
                    copy_str_to_buf(pr.base_url, sd.llm_base_url, sizeof(sd.llm_base_url));
                    copy_str_to_buf(pr.model_id, sd.llm_model, sizeof(sd.llm_model));
                    sd.llm_vision = pr.supports_vision;
                }
            }
            etch::end_box();
        }
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "接口地址 (Base URL)", "BASE URL"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_set_llm_url"), sd.llm_base_url, sizeof(sd.llm_base_url),
                                      etch::str_lit("https://api.openai.com/v1"), palette_, fonts_));
    etch::end_box();
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(210.0f), .gap = 4.0f});
    etch::text(tr(lang, "模型 ID", "MODEL ID"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_set_llm_mod"), sd.llm_model, sizeof(sd.llm_model),
                                      etch::str_lit("gpt-4.1-mini"), palette_, fonts_));
    etch::end_box();
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Bottom});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "API 密钥（留空则保留已存密钥）", "API KEY (LEAVE BLANK TO KEEP STORED)"),
               {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    const std::string stored_ph = std::string(tr_cstr(lang, "已保存：", "Stored: ")) + sd.bundle.llm_api_key_masked;
    auto key_d = modal_input_desc(etch::id("prismt_set_llm_key"), sd.llm_api_key, sizeof(sd.llm_api_key),
                                  sd.bundle.llm_api_key_set ? to_etch_str(stored_ph) : etch::str_lit("sk-..."),
                                  palette_, fonts_);
    key_d.password = true;
    etch::text_input(key_d);
    etch::end_box();
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(104.0f), .gap = 4.0f});
    etch::text(tr(lang, "目标语言", "TARGET LANG"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_set_lang"), sd.target_lang, sizeof(sd.target_lang),
                                      etch::str_lit("zh-CN"), palette_, fonts_));
    etch::end_box();
    etch::checkbox({
        .id = etch::id("prismt_set_clr_key"),
        .label = tr(lang, "清除密钥", "Clear Key"),
        .checked = &sd.clear_api_key,
        .box_size_px = 15.0f,
        .font_size_px = 11.5f,
        .accent = palette_.danger,
    });
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 6.0f});
    etch::text(tr(lang, "推理深度：", "REASONING:"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    for (size_t i = 0u; i < kReasoningEfforts.size(); ++i) {
        if (modal_chip(etch::id_index(etch::id("prismt_set_eff"), static_cast<uint32_t>(i)),
                       str_sv(tr_reasoning_effort(lang, kReasoningEfforts[i])), sd.reasoning_effort_idx == static_cast<int>(i),
                       palette_.primary, palette_, fonts_)) {
            sd.reasoning_effort_idx = static_cast<int>(i);
        }
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    float batch_f = static_cast<float>(sd.batch_size);
    if (etch::slider({
            .id = etch::id("prismt_set_batch"),
            .label = tr(lang, "批大小", "Batch"),
            .value = &batch_f,
            .min_value = 4.0f,
            .max_value = 64.0f,
            .step = 4.0f,
            .format = "%.0f",
            .width = etch::Sizing::fixed(160.0f),
            .height_px = 24.0f,
            .fill_color = palette_.primary,
            .text_color = palette_.ink_secondary,
            .track_color = palette_.chrome,
            .thumb_color = palette_.impact,
        })) {
        sd.batch_size = static_cast<int>(batch_f + 0.5f);
    }
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 14.0f, .wrap = true});
    etch::checkbox({.id = etch::id("prismt_set_vis"), .label = tr(lang, "视觉多模态翻译", "Vision Multimodal"), .checked = &sd.llm_vision, .box_size_px = 15.0f, .font_size_px = 12.0f, .accent = palette_.primary});
    etch::checkbox({.id = etch::id("prismt_set_pre"), .label = tr(lang, "源文预转录通道", "Source Prepass"), .checked = &sd.llm_prepass, .box_size_px = 15.0f, .font_size_px = 12.0f, .accent = palette_.primary});
    etch::checkbox({.id = etch::id("prismt_set_aud"), .label = tr(lang, "整页视觉二审", "Vision Audit"), .checked = &sd.llm_audit, .box_size_px = 15.0f, .font_size_px = 12.0f, .accent = palette_.impact});
    etch::end_box();

    if (sd.test_result.has_value()) {
        const auto& tres = *sd.test_result;
        const etch::Color col = tres.ok ? palette_.emerald : palette_.danger;
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::xy(10.0f, 8.0f),
            .gap = 8.0f,
            .align_y = etch::AlignY::Center,
            .background = with_alpha(col, palette_.dark ? 42u : 24u),
            .border_color = col,
            .border_width = 1.0f,
            .radius = etch::Corners::all(7.0f),
        });
        etch::icon({.icon_id = tres.ok ? icons_.check_circle : icons_.alert_circle, .size_px = 15.0f, .color = col});
        char res_buf[192] = {};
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

    // 3. Network Proxy
    zed_section_header(tr(lang, "网络代理", "NETWORK PROXY"),
                       tr(lang, "LLM / 模型下载 / 在线源", "LLM / MODELS / SOURCES"),
                       palette_, fonts_, palette_.cyan);

    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "HTTP / SOCKS5 代理地址（留空使用系统直连）", "HTTP / SOCKS5 PROXY URL (LEAVE BLANK FOR DIRECT)"),
               {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_set_proxy"), sd.proxy_url, sizeof(sd.proxy_url),
                                      etch::str_lit("http://127.0.0.1:7890  /  socks5://127.0.0.1:1080"), palette_, fonts_));
    etch::end_box();

    // 4. Engine & Visual Models
    zed_section_header(tr(lang, "引擎与视觉模型", "ENGINE & VISUAL MODELS"),
                       to_etch_str(state_.health.gpu_name.empty() ? state_.health.active_device : state_.health.gpu_name),
                       palette_, fonts_, palette_.cyan);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Bottom});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 5.0f});
    etch::text(tr(lang, "计算设备", "COMPUTE DEVICE"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::begin_box({.axis = etch::Axis::Row, .gap = 5.0f});
    for (size_t i = 0u; i < kDeviceOptions.size(); ++i) {
        if (modal_chip(etch::id_index(etch::id("prismt_set_dev"), static_cast<uint32_t>(i)),
                       str_sv(tr_device_option(lang, kDeviceOptions[i])), sd.device_idx == static_cast<int>(i),
                       palette_.cyan, palette_, fonts_)) {
            sd.device_idx = static_cast<int>(i);
        }
    }
    etch::end_box();
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(140.0f), .gap = 5.0f});
    char conc_lbl[32] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(conc_lbl, sizeof(conc_lbl), "并发页数: %d", sd.max_concurrency);
    } else {
        std::snprintf(conc_lbl, sizeof(conc_lbl), "CONCURRENCY: %d", sd.max_concurrency);
    }
    etch::text(etch::str_cstr(conc_lbl), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::begin_box({.axis = etch::Axis::Row, .gap = 6.0f});
    if (comic_button(etch::id("prismt_conc_dec"), etch::str_lit("-"), etch::kInvalidIcon, ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, sd.max_concurrency <= 1, 26.0f)) {
        sd.max_concurrency = std::max(1, sd.max_concurrency - 1);
    }
    if (comic_button(etch::id("prismt_conc_inc"), etch::str_lit("+"), etch::kInvalidIcon, ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, sd.max_concurrency >= 8, 26.0f)) {
        sd.max_concurrency = std::min(8, sd.max_concurrency + 1);
    }
    etch::end_box();
    etch::end_box();
    etch::end_box();

    {
        const auto& ss = state_.setup_status;
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(10.0f),
            .gap = 7.0f,
            .background = palette_.canvas,
            .border_color = (state_.setup_loaded && !ss.ready) ? palette_.amber : palette_.border,
            .border_width = 1.0f,
            .radius = etch::Corners::all(8.0f),
        });
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true});
        const bool eng_ok = ss.runtime_ready || state_.health.engine_connected;
        comic_badge(eng_ok ? tr(lang, "视觉引擎已就绪", "Runtime Ready") : tr(lang, "视觉引擎待安装", "Runtime Missing"),
                    with_alpha(eng_ok ? palette_.emerald : palette_.amber, 32u),
                    eng_ok ? palette_.emerald : palette_.amber,
                    with_alpha(eng_ok ? palette_.emerald : palette_.amber, 140u), fonts_);
        for (const auto& m : ss.models) {
            const etch::Color mc = m.ready ? palette_.emerald : palette_.amber;
            const std::string mlbl = (m.name.empty() ? m.id : m.name) + (m.ready ? " ✓" : "");
            comic_badge(to_etch_str(mlbl), with_alpha(mc, 26u), mc, with_alpha(mc, 120u), fonts_);
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (!ss.installing) {
            if (comic_button(etch::id("prismt_set_setup_go"),
                             ss.ready ? tr(lang, "检查 / 修复模型", "Verify / Repair") : tr(lang, "一键安装 / 补齐", "Install / Download"),
                             icons_.download, ss.ready ? ComicBtnStyle::Secondary : ComicBtnStyle::Accent,
                             palette_, fonts_, &fx_, state_.viewport, false, 26.0f)) {
                trigger_setup_install_();
            }
        }
        etch::end_box();

        if (ss.installing) {
            etch::text(ss.message.empty() ? tr(lang, "正在安装视觉引擎与模型权重...", "Installing visual runtime and models...") : to_etch_str(ss.message), {
                .color = palette_.ink_secondary,
                .font_size_px = 11.0f,
                .font_id = fonts_.mono,
                .wrap = true,
            });
            etch::progress_bar({
                .id = etch::id("prismt_set_setup_bar"),
                .fraction = static_cast<float>(std::clamp(ss.progress, 0.05, 1.0)),
                .width = etch::Sizing::grow(),
                .height = etch::Sizing::fixed(6.0f),
                .radius = etch::Corners::all(3.0f),
                .track_color = palette_.chrome,
                .fill_color = palette_.impact,
            });
        } else if (!ss.error.empty()) {
            etch::text(to_etch_str(ss.error), {
                .color = palette_.danger,
                .font_size_px = 10.5f,
                .font_id = fonts_.mono,
                .wrap = true,
            });
        }
        etch::end_box();
    }

    // 5. Collapsible Advanced Connection Settings (collapsed by default!)
    {
        const uint32_t kAdvToggleId = etch::id("prismt_set_adv_toggle");
        const bool hov = etch::hovered(kAdvToggleId);
        if (hov) etch::set_cursor(etch::Cursor::Hand);
        etch::begin_box({
            .id = kAdvToggleId,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(28.0f),
            .padding = etch::Padding::xy(8.0f, 0.0f),
            .gap = 6.0f,
            .align_y = etch::AlignY::Center,
            .background = hov ? palette_.subtle_tint : palette_.chrome,
            .border_color = palette_.border,
            .border_width = 1.0f,
            .radius = etch::Corners::all(7.0f),
            .focusable = true,
        });
        etch::icon({.icon_id = sd.show_advanced_connection ? icons_.chevron_down : icons_.chevron_right,
                    .size_px = 12.0f, .color = palette_.ink_muted});
        etch::text(tr(lang, "高级连接设置（远程服务与访问令牌）", "Advanced Connection Settings (Remote Service & Token)"), {
            .color = palette_.ink_secondary,
            .font_size_px = 11.0f,
            .font_id = fonts_.bold,
        });
        etch::end_box();
        if (etch::clicked(kAdvToggleId)) {
            sd.show_advanced_connection = !sd.show_advanced_connection;
        }

        if (sd.show_advanced_connection) {
            etch::begin_box({
                .axis = etch::Axis::Col,
                .width = etch::Sizing::grow(),
                .padding = etch::Padding::all(10.0f),
                .gap = 8.0f,
                .background = palette_.canvas,
                .border_color = palette_.border,
                .border_width = 1.0f,
                .radius = etch::Corners::all(8.0f),
            });
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f});
            etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
            etch::text(tr(lang, "服务地址", "SERVICE URL"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
            etch::text_input(modal_input_desc(etch::id("prismt_set_url"), sd.server_url, sizeof(sd.server_url),
                                              etch::str_lit("http://127.0.0.1:3090"), palette_, fonts_));
            etch::end_box();
            etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
            etch::text(tr(lang, "访问令牌", "ACCESS TOKEN"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
            auto tok_d = modal_input_desc(etch::id("prismt_set_tok"), sd.admin_token, sizeof(sd.admin_token),
                                          tr(lang, "自动从本地读取", "Auto-discovered locally"), palette_, fonts_);
            tok_d.password = true;
            etch::text_input(tok_d);
            etch::end_box();
            etch::end_box();

            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f});
            if (comic_button(etch::id("prismt_set_reconn"), tr(lang, "应用地址并重连", "Apply & Reconnect"), icons_.refresh,
                             ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 28.0f)) {
                state_.demo_mode = false;
                state_.server_url = sd.server_url;
                state_.admin_token = sd.admin_token;
                bridge_.set_endpoint(state_.server_url, state_.admin_token);
                bridge_.start(ctx_, !state_.headless_mode);
                bridge_.refresh_bootstrap();
                bridge_.fetch_settings();
                push_toast_(tr_cstr(lang, "服务地址已更新", "Service Endpoint Updated"), state_.server_url, ToastLevel::Info);
            }
            etch::end_box();
            etch::end_box();
        }
    }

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
    if (comic_button(etch::id("prismt_set_test"),
                     sd.testing ? tr(lang, "测试中...", "Testing LLM...") : tr(lang, "测试 LLM", "Test LLM"),
                     icons_.zap, ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, sd.testing, 32.0f)) {
        if (state_.demo_mode) {
            sd.test_result = TestLlmOutcome{.ok = true, .latency_ms = 248, .model = sd.llm_model[0] ? sd.llm_model : "gpt-4.1-mini", .reasoning_effort = "medium"};
            push_toast_(tr_cstr(lang, "演示 LLM 探测", "Demo LLM Probe"),
                        tr_cstr(lang, "模拟响应延迟 248 ms", "248 ms simulated latency"),
                        ToastLevel::Success);
        } else {
            sd.testing = true;
            bridge_.test_llm(sd.build_payload());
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
                     icons_.check, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, sd.saving, 32.0f)) {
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
    card.border_color = palette_.dark ? palette_.primary : palette_.ink;
    card.border_width = 1.5f;
    card.radius = etch::Corners::all(12.0f);
    card.clip_children = true;
    card.continuous_corners = true;
    card.hitbox_behavior = etch::HitboxBehavior::BlockMouse;
    apply_comic_card_shadows(card, palette_, 1.5f);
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
    etch::begin_box({
        .width = etch::Sizing::fixed(52.0f),
        .height = etch::Sizing::fixed(52.0f),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.subtle_tint,
        .border_color = palette_.dark ? palette_.primary : palette_.ink,
        .border_width = 1.5f,
        .radius = etch::Corners::all(12.0f),
        .continuous_corners = true,
        .shadows = {{.offset = {3.0f, 3.0f}, .blur_px = 0.0f, .color = palette_.offset_shadow}},
        .shadow_count = 1u,
    });
    etch::icon({.icon_id = icons_.prism_logo, .size_px = 28.0f, .color = palette_.primary});
    etch::end_box();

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
