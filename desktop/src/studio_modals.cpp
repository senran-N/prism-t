#include "studio_app.h"

#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace prismt {

namespace {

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

} // namespace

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
        e.kind = 0u;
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
        e.kind = 1u;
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
        e.kind = 2u;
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

// ============================================================================
// Modal Presence Dispatcher
// ============================================================================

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
}

// ============================================================================
// 1. Zed × Manga Command Palette (Ctrl+K / Ctrl+Shift+P)
// ============================================================================

void StudioApp::render_command_palette_(float opacity) {
    const UiLang lang = state_.ui_lang;
    const uint32_t kBackdropId = etch::id("prismt_pal_backdrop");
    const uint32_t kCardId = etch::id("prismt_pal_card");
    const uint32_t kInputId = etch::id("prismt_pal_input");

    etch::push_layer({.opacity = opacity});

    // Kawase BlurGlass backdrop scrim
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

    // Top search row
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

    // Build bilingual fuzzy-ranked command + works + pages list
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

    // Results list (exact integral row height: N*34 + (N-1)*2 + 12px padding -> zero half-clipped rows!)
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

    // Footer hints bar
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
        if (chosen.kind == 0u) {
            execute_command_id_(chosen.cmd_id);
        } else if (chosen.kind == 1u) {
            select_work_(chosen.entity_id, true);
            state_.left_dock_open = true;
            state_.left_tab = LeftDockTab::Pages;
        } else if (chosen.kind == 2u) {
            select_page_(chosen.entity_id);
        }
    } else if (etch::clicked(kBackdropId)) {
        close_modal();
    }
}

// ============================================================================
// 2. Import & Translate Manga Modal (Ctrl+O)
// ============================================================================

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

    // Header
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

    // Body
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::all(16.0f),
        .gap = 12.0f,
        .scroll_y = true,
    });

    // File pickers row
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .align_y = etch::AlignY::Center});
    if (comic_button(etch::id("prismt_imp_pick_files"), tr(lang, "选择漫画页 / CBZ...", "Choose Pages / CBZ..."), icons_.folder,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 30.0f)) {
        static constexpr etch::FileDialogFilter kMangaFilters[] = {
            {"Manga Pages & Archives", "png;jpg;jpeg;webp;cbz;zip"},
            {"All Files", "*"},
        };
        state_.pending_dialog = PendingDialogKind::ImportFiles;
        etch::open_file_dialog(ctx_, window_, kMangaFilters, nullptr,
                               static_cast<uint32_t>(PendingDialogKind::ImportFiles), true);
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

    // Selected files preview box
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
        etch::text(tr(lang, "尚未选择文件。请选择 PNG/JPG/WebP/CBZ，或直接拖放至窗口。",
                      "No files selected. Pick PNG/JPG/WebP/CBZ files or drag-and-drop them onto the window."), {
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
            const std::string fname = std::filesystem::path(imp.files[i]).filename().string();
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

    // Work Title & Chapter Title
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

    // Format Profile + Target Lang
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

    // Analyze-only toggle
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

    // Footer buttons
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

// ============================================================================
// 3. Studio, Engine & LLM Settings Modal (Ctrl+,)
// ============================================================================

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

    // Header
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

    // Scrollable settings body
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

    // 0. Studio UI Language & Theme section
    zed_section_header(tr(lang, "工作台界面", "STUDIO INTERFACE"),
                       tr(lang, "实时切换", "INSTANT SWITCH"),
                       palette_, fonts_, palette_.primary);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center});
    etch::text(tr(lang, "界面语言 / UI Language", "UI Language / 界面语言"), {
        .color = palette_.ink_secondary,
        .font_size_px = 11.5f,
        .font_id = fonts_.bold,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    etch::begin_box({
        .axis = etch::Axis::Row,
        .padding = etch::Padding::all(3.0f),
        .gap = 4.0f,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(8.0f),
    });
    if (modal_chip(etch::id("prismt_set_lang_zh"), etch::str_lit("简体中文"),
                   state_.ui_lang == UiLang::Zh, palette_.primary, palette_, fonts_)) {
        set_language(UiLang::Zh, true);
    }
    if (modal_chip(etch::id("prismt_set_lang_en"), etch::str_lit("English"),
                   state_.ui_lang == UiLang::En, palette_.primary, palette_, fonts_)) {
        set_language(UiLang::En, true);
    }
    etch::end_box();
    etch::end_box();

    // 1. Daemon Control Plane section
    const etch::Str ctrl_status = state_.demo_mode
        ? tr(lang, "演示模式", "DEMO MODE")
        : (state_.daemon_online ? tr(lang, "已连接", "CONNECTED") : tr(lang, "未连接", "OFFLINE"));
    const etch::Color ctrl_col = state_.demo_mode
        ? palette_.primary
        : (state_.daemon_online ? palette_.emerald : palette_.amber);
    zed_section_header(tr(lang, "控制平面 (prismtd)", "CONTROL PLANE (prismtd)"),
                       ctrl_status, palette_, fonts_, ctrl_col);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "服务地址 (DAEMON URL)", "DAEMON URL"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_set_url"), sd.server_url, sizeof(sd.server_url),
                                      etch::str_lit("http://127.0.0.1:3090"), palette_, fonts_));
    etch::end_box();
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "管理员令牌 (X-Prism-Token)", "ADMIN TOKEN (X-Prism-Token)"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    auto tok_d = modal_input_desc(etch::id("prismt_set_tok"), sd.admin_token, sizeof(sd.admin_token),
                                  tr(lang, "默认从 data/admin.key 自动读取", "Auto-discovered from data/admin.key"), palette_, fonts_);
    tok_d.password = true;
    etch::text_input(tok_d);
    etch::end_box();
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f});
    if (comic_button(etch::id("prismt_set_reconn"), tr(lang, "应用地址并重连", "Apply Endpoint & Reconnect"), icons_.refresh,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 28.0f)) {
        state_.demo_mode = false;
        state_.server_url = sd.server_url;
        state_.admin_token = sd.admin_token;
        bridge_.set_endpoint(state_.server_url, state_.admin_token);
        bridge_.start(ctx_, !state_.headless_mode);
        bridge_.refresh_bootstrap();
        bridge_.fetch_settings();
        push_toast_(tr_cstr(lang, "端点地址已更新", "Endpoint Updated"), state_.server_url, ToastLevel::Info);
    }
    if (comic_button(etch::id("prismt_set_launch"), tr(lang, "启动 prismtd", "Launch prismtd"), icons_.play,
                     ComicBtnStyle::Accent, palette_, fonts_, &fx_, state_.viewport, false, 28.0f)) {
        launch_daemon_now_();
    }
    etch::end_box();

    // 2. Compute Engine & Device
    zed_section_header(tr(lang, "光学算子引擎", "OPTICAL COMPUTE ENGINE"),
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

    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(135.0f), .gap = 5.0f});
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

    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::fixed(110.0f), .gap = 4.0f});
    etch::text(tr(lang, "目标语言", "TARGET LANG"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
    etch::text_input(modal_input_desc(etch::id("prismt_set_lang"), sd.target_lang, sizeof(sd.target_lang),
                                      etch::str_lit("zh-CN"), palette_, fonts_, 28.0f));
    etch::end_box();
    etch::end_box();

    // 3. LLM Narrative Compiler section
    const std::string key_meta = sd.bundle.llm_api_key_set
        ? (std::string(tr_cstr(lang, "已存密钥: ", "KEY: ")) + sd.bundle.llm_api_key_masked)
        : std::string(tr_cstr(lang, "未设密钥", "NO KEY"));
    zed_section_header(tr(lang, "叙事编译器 (OpenAI 兼容 LLM)", "NARRATIVE COMPILER (OPENAI-COMPATIBLE LLM)"),
                       to_etch_str(key_meta), palette_, fonts_, palette_.impact);

    // Local presets chips when available
    if (!sd.bundle.local_presets.empty()) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true, .row_gap = 5.0f});
        for (size_t i = 0u; i < sd.bundle.local_presets.size(); ++i) {
            const auto& pr = sd.bundle.local_presets[i];
            if (modal_chip(etch::id_index(etch::id("prismt_set_pre"), static_cast<uint32_t>(i)),
                           to_etch_str(pr.display_name.empty() ? pr.model_id : pr.display_name),
                           sd.preset_idx == static_cast<int>(i), palette_.impact, palette_, fonts_)) {
                sd.preset_idx = static_cast<int>(i);
                copy_str_to_buf(pr.base_url, sd.llm_base_url, sizeof(sd.llm_base_url));
                copy_str_to_buf(pr.model_id, sd.llm_model, sizeof(sd.llm_model));
                sd.llm_vision = pr.supports_vision;
            }
        }
        etch::end_box();
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f});
    etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 4.0f});
    etch::text(tr(lang, "LLM 接口地址 (Base URL)", "LLM BASE URL"), {.color = palette_.ink_muted, .font_size_px = 10.0f, .font_id = fonts_.mono});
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
    etch::checkbox({
        .id = etch::id("prismt_set_clr_key"),
        .label = tr(lang, "清除密钥", "Clear Key"),
        .checked = &sd.clear_api_key,
        .box_size_px = 15.0f,
        .font_size_px = 11.5f,
        .accent = palette_.danger,
    });
    etch::end_box();

    // Reasoning effort + batch size
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10.0f, .align_y = etch::AlignY::Center});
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

    // Vision / Prepass / Audit toggles
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 14.0f, .wrap = true});
    etch::checkbox({.id = etch::id("prismt_set_vis"), .label = tr(lang, "视觉多模态翻译", "Vision Multimodal"), .checked = &sd.llm_vision, .box_size_px = 15.0f, .font_size_px = 12.0f, .accent = palette_.primary});
    etch::checkbox({.id = etch::id("prismt_set_pre"), .label = tr(lang, "源文预转录通道", "Source Prepass"), .checked = &sd.llm_prepass, .box_size_px = 15.0f, .font_size_px = 12.0f, .accent = palette_.primary});
    etch::checkbox({.id = etch::id("prismt_set_aud"), .label = tr(lang, "整页视觉二审", "Vision Audit"), .checked = &sd.llm_audit, .box_size_px = 15.0f, .font_size_px = 12.0f, .accent = palette_.impact});
    etch::end_box();

    // Live LLM Test result banner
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

    etch::end_box();

    // Footer actions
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
                        tr_cstr(lang, "连接 prismtd 服务后可持久化至 settings.json", "Connect prismtd daemon to persist settings.json"),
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

} // namespace prismt
