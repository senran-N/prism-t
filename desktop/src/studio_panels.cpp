#include "studio_app.h"

#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace prismt {

namespace {

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

etch::Str to_etch_str(const std::string& s) noexcept {
    return etch::Str{s.data(), static_cast<uint32_t>(s.size()), false};
}

bool contains_case_insensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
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
        if (ok) return true;
    }
    return false;
}

bool compact_chip(
    uint32_t id,
    etch::Str label,
    uint16_t icon_id,
    bool active,
    etch::Color active_accent,
    const MangaPalette& p,
    const StudioFonts& fonts,
    float height_px = 24.0f,
    const char* tooltip = nullptr) noexcept
{
    const bool hov = etch::hovered(id);
    if (hov) etch::set_cursor(etch::Cursor::Hand);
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
        .border_color = active ? accent : (hov ? p.border_strong : p.border),
        .border_width = active ? 1.25f : 1.0f,
        .radius = etch::Corners::all(6.0f),
        .focusable = true,
        .continuous_corners = true,
        .hover_background = active ? with_alpha(accent, p.dark ? 72u : 42u) : p.subtle_tint,
        .press_scale = 0.96f,
        .transition = etch::SpringSpec::snappy(),
    });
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
    return etch::clicked(id);
}

bool mini_icon_btn(uint32_t id, uint16_t icon_id, etch::Color col, const MangaPalette& p, const char* tooltip = nullptr) noexcept {
    const bool hov = etch::hovered(id);
    if (hov) etch::set_cursor(etch::Cursor::Hand);
    etch::begin_box({
        .id = id,
        .width = etch::Sizing::fixed(22.0f),
        .height = etch::Sizing::fixed(22.0f),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = hov ? p.subtle_tint : etch::Color::transparent(),
        .radius = etch::Corners::all(5.0f),
    });
    etch::icon({.icon_id = icon_id, .size_px = 12.5f, .color = hov ? col : p.ink_muted});
    etch::end_box();
    if (tooltip) etch::set_tooltip(id, etch::str_cstr(tooltip));
    return etch::clicked(id);
}

etch::TextInputDesc styled_input_desc(
    uint32_t id,
    char* buf,
    uint32_t cap,
    etch::Str placeholder,
    const MangaPalette& p,
    const StudioFonts& fonts,
    float height_px = 30.0f) noexcept
{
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
    d.focus_border_color = p.impact;
    d.border_width = 1.0f;
    d.focus_border_width = 1.75f;
    d.radius = etch::Corners::all(7.0f);
    d.focus_glow_blur = 6.0f;
    return d;
}

} // namespace

// ============================================================================
// Left Dock (Works / Pages / Sources)
// ============================================================================

void StudioApp::render_left_dock_() {
    const uint32_t kLeftDockId = etch::id("prismt_left_dock");
    etch::begin_box({
        .id = kLeftDockId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.surface,
        .clip_children = true,
    });
    etch::set_a11y_override({
        .element_id = kLeftDockId,
        .role = etch::A11yRole::Region,
        .label = etch::str_lit("Works and Pages Catalog Dock"),
        .has_role = true,
        .has_label = true,
    });

    // Top gliding pill tab bar
    const UiLang lang = state_.ui_lang;
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(38.0f),
        .padding = etch::Padding::xy(8.0f, 0.0f),
        .gap = 4.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    const uint32_t kHero = etch::id("prismt_left_tab_hero");
    if (comic_pill_tab(etch::id("prismt_ltab_works"), kHero, tr(lang, "作品", "Works"), icons_.folder,
                       state_.left_tab == LeftDockTab::Works, palette_, fonts_)) {
        state_.left_tab = LeftDockTab::Works;
    }
    if (comic_pill_tab(etch::id("prismt_ltab_pages"), kHero, tr(lang, "页面", "Pages"), icons_.manga_page,
                       state_.left_tab == LeftDockTab::Pages, palette_, fonts_)) {
        state_.left_tab = LeftDockTab::Pages;
    }
    if (comic_pill_tab(etch::id("prismt_ltab_sources"), kHero, tr(lang, "在线源", "Sources"), icons_.globe,
                       state_.left_tab == LeftDockTab::Sources, palette_, fonts_)) {
        state_.left_tab = LeftDockTab::Sources;
    }
    etch::end_box();

    switch (state_.left_tab) {
        case LeftDockTab::Works:   render_works_tab_(); break;
        case LeftDockTab::Pages:   render_pages_tab_(); break;
        case LeftDockTab::Sources: render_sources_tab_(); break;
    }

    etch::end_box();
}

void StudioApp::render_works_tab_() {
    const UiLang lang = state_.ui_lang;
    // Filter + Import action header
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(10.0f, 10.0f),
        .gap = 8.0f,
        .background = palette_.surface,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });

    auto search_desc = styled_input_desc(
        etch::id("prismt_works_filter"), state_.works_filter, sizeof(state_.works_filter),
        tr(lang, "筛选漫画作品...", "Filter manga works..."), palette_, fonts_, 29.0f);
    search_desc.leading_icon_id = icons_.search;
    search_desc.leading_icon_color = palette_.ink_muted;
    search_desc.clear_button = true;
    etch::text_input(search_desc);

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .gap = 6.0f,
        .align_y = etch::AlignY::Center,
    });
    if (comic_button(etch::id("prismt_btn_import_manga"), tr(lang, "导入漫画", "Import Manga"), icons_.plus,
                     ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, false, 30.0f, etch::str_lit("Ctrl+O"))) {
        open_modal(ActiveModal::ImportTranslate);
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (mini_icon_btn(etch::id("prismt_btn_refresh_works"), icons_.refresh, palette_.primary, palette_,
                      tr_cstr(lang, "刷新作品库", "Refresh catalog"))) {
        if (!state_.demo_mode) bridge_.refresh_bootstrap();
    }
    etch::end_box();
    etch::end_box();

    // Scrollable work cards
    etch::begin_box({
        .id = etch::id("prismt_works_scroll"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(10.0f),
        .gap = 8.0f,
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
    });

    const std::string_view filt(state_.works_filter);
    int visible_count = 0;
    for (const Work& w : state_.works) {
        if (!contains_case_insensitive(w.title, filt)) continue;
        ++visible_count;

        const bool active = (w.id == state_.selected_work_id);
        const uint32_t card_id = etch::id_index(etch::id("prismt_work_card"), static_cast<uint32_t>(w.id));
        const bool hov = etch::hovered(card_id);
        if (hov) etch::set_cursor(etch::Cursor::Hand);

        etch::BoxDesc card = {};
        card.id = card_id;
        card.axis = etch::Axis::Row;
        card.width = etch::Sizing::grow();
        card.height = etch::Sizing::fit();
        card.padding = etch::Padding::xy(10.0f, 9.0f);
        card.gap = 9.0f;
        card.align_y = etch::AlignY::Center;
        card.background = active ? palette_.surface : (hov ? palette_.elevated : palette_.surface);
        card.border_color = active ? (palette_.dark ? palette_.primary : palette_.ink)
                                   : (hov ? palette_.border_strong : palette_.border);
        card.border_width = active ? 1.5f : 1.0f;
        card.radius = etch::Corners::all(9.0f);
        card.continuous_corners = true;
        card.focusable = true;
        if (active) {
            apply_comic_card_shadows(card, palette_, 0.9f);
        }
        etch::begin_box(card);

        // Sakuga magenta left stripe on active work card
        etch::box({
            .width = etch::Sizing::fixed(3.5f),
            .height = etch::Sizing::fixed(36.0f),
            .background = active ? palette_.impact : palette_.border,
            .radius = etch::Corners::all(2.0f),
        });

        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .gap = 4.0f,
            .shrink_width = true,
        });

        // Inline rename input OR bold work title
        if (state_.work_rename.work_id == w.id) {
            const uint32_t ren_id = etch::id("prismt_work_rename_input");
            if (state_.work_rename.focus_next) {
                etch::request_focus(ren_id);
                state_.work_rename.focus_next = false;
            }
            auto rdesc = styled_input_desc(ren_id, state_.work_rename.title_buf, sizeof(state_.work_rename.title_buf),
                                           tr(lang, "输入新作品名...", "New title..."), palette_, fonts_, 26.0f);
            rdesc.submit_on_enter = true;
            const auto rres = etch::text_input(rdesc);
            if (rres.submitted && state_.work_rename.title_buf[0] != '\0') {
                const std::string new_title = state_.work_rename.title_buf;
                if (state_.demo_mode) {
                    for (auto& mw : state_.works) {
                        if (mw.id == w.id) mw.title = new_title;
                    }
                    push_toast_(tr_cstr(lang, "已重命名（演示）", "Work Renamed (Demo)"), new_title, ToastLevel::Success);
                } else {
                    bridge_.rename_work(w.id, new_title);
                }
                state_.work_rename.work_id = 0;
            }
        } else {
            etch::text(to_etch_str(w.title), {
                .color = palette_.ink,
                .font_size_px = 12.5f,
                .font_id = active ? fonts_.bold : fonts_.sans,
                .wrap = false,
                .ellipsis = true,
            });
        }

        // Metadata badges row (pages, chapters, review count)
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .gap = 6.0f,
            .align_y = etch::AlignY::Center,
        });
        char meta_buf[48] = {};
        if (lang == UiLang::Zh) {
            std::snprintf(meta_buf, sizeof(meta_buf), "%d页 · %d话 · %s",
                          w.page_count, std::max(1, w.chapter_count),
                          w.target_lang.empty() ? "zh-CN" : w.target_lang.c_str());
        } else {
            std::snprintf(meta_buf, sizeof(meta_buf), "%dp · %dch · %s",
                          w.page_count, std::max(1, w.chapter_count),
                          w.target_lang.empty() ? "zh-CN" : w.target_lang.c_str());
        }
        etch::text(etch::str_cstr(meta_buf), {
            .color = palette_.ink_muted,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (w.review_count > 0) {
            char rev_buf[24] = {};
            if (lang == UiLang::Zh) {
                std::snprintf(rev_buf, sizeof(rev_buf), "%d 待审", w.review_count);
            } else {
                std::snprintf(rev_buf, sizeof(rev_buf), "%d rev", w.review_count);
            }
            comic_badge(etch::str_cstr(rev_buf),
                        with_alpha(palette_.amber, palette_.dark ? 44u : 28u),
                        palette_.amber, with_alpha(palette_.amber, 160u), fonts_);
        }
        etch::end_box();
        etch::end_box();

        // Quick Rename / Delete buttons on hover or active
        if (hov || active) {
            etch::begin_box({.axis = etch::Axis::Col, .gap = 2.0f});
            if (mini_icon_btn(etch::id_index(etch::id("prismt_wk_ren"), static_cast<uint32_t>(w.id)),
                              icons_.edit, palette_.primary, palette_, tr_cstr(lang, "重命名作品", "Rename work"))) {
                state_.work_rename.work_id = w.id;
                copy_str_to_buf(w.title, state_.work_rename.title_buf, sizeof(state_.work_rename.title_buf));
                state_.work_rename.focus_next = true;
            }
            if (mini_icon_btn(etch::id_index(etch::id("prismt_wk_del"), static_cast<uint32_t>(w.id)),
                              icons_.trash, palette_.danger, palette_, tr_cstr(lang, "删除作品", "Delete work"))) {
                if (state_.demo_mode) {
                    push_toast_(tr_cstr(lang, "演示数据受保护", "Demo Protected"),
                                tr_cstr(lang, "连接 prismtd 控制平面后可删除作品", "Connect prismtd daemon to delete catalog works"),
                                ToastLevel::Info);
                } else {
                    bridge_.delete_work(w.id);
                }
            }
            etch::end_box();
        }

        etch::end_box();

        if (etch::clicked(card_id) && state_.work_rename.work_id != w.id) {
            select_work_(w.id, /*auto_load_first_page=*/true);
            state_.left_tab = LeftDockTab::Pages;
        }
    }

    if (visible_count == 0) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(18.0f),
            .gap = 6.0f,
            .align_x = etch::AlignX::Center,
        });
        etch::icon({.icon_id = icons_.folder, .size_px = 24.0f, .color = palette_.ink_muted});
        etch::text(tr(lang, "未找到匹配作品", "No works match filter"), {
            .color = palette_.ink_muted,
            .font_size_px = 12.0f,
            .font_id = fonts_.sans,
        });
        etch::end_box();
    }

    etch::end_box();
}

void StudioApp::render_pages_tab_() {
    const UiLang lang = state_.ui_lang;
    // Filter header: All / Review chips
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(10.0f, 8.0f),
        .gap = 6.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.surface,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    if (compact_chip(etch::id("prismt_pg_all"), tr(lang, "全部页面", "All Pages"), etch::kInvalidIcon,
                     !state_.pages_review_only, palette_.primary, palette_, fonts_)) {
        if (state_.pages_review_only) {
            state_.pages_review_only = false;
            if (!state_.demo_mode && state_.selected_work_id > 0) {
                bridge_.fetch_pages(state_.selected_work_id, false);
            }
        }
    }
    if (compact_chip(etch::id("prismt_pg_rev"), tr(lang, "待复核", "Needs Review"), icons_.alert_triangle,
                     state_.pages_review_only, palette_.amber, palette_, fonts_)) {
        if (!state_.pages_review_only) {
            state_.pages_review_only = true;
            if (!state_.demo_mode && state_.selected_work_id > 0) {
                bridge_.fetch_pages(state_.selected_work_id, true);
            }
        }
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    char cnt_buf[24] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%zu 页", state_.pages.size());
    } else {
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%zu p", state_.pages.size());
    }
    etch::text(etch::str_cstr(cnt_buf), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();

    // Scrollable page list
    etch::begin_box({
        .id = etch::id("prismt_pages_scroll"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(10.0f),
        .gap = 7.0f,
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
    });

    int shown = 0;
    for (size_t i = 0u; i < state_.pages.size(); ++i) {
        const PageSummary& pg = state_.pages[i];
        if (state_.pages_review_only && !pg.needs_review) continue;
        ++shown;

        const bool active = (pg.id == state_.selected_page_id);
        const uint32_t row_id = etch::id_index(etch::id("prismt_page_row"), static_cast<uint32_t>(pg.id));
        const bool hov = etch::hovered(row_id);
        if (hov) etch::set_cursor(etch::Cursor::Hand);

        etch::BoxDesc card = {};
        card.id = row_id;
        card.axis = etch::Axis::Row;
        card.width = etch::Sizing::grow();
        card.height = etch::Sizing::fit();
        card.padding = etch::Padding::xy(8.0f, 7.0f);
        card.gap = 9.0f;
        card.align_y = etch::AlignY::Center;
        card.background = palette_.surface;
        card.border_color = active ? (palette_.dark ? palette_.impact : palette_.ink)
                                   : (hov ? palette_.border_strong : palette_.border);
        card.border_width = active ? 1.5f : 1.0f;
        card.radius = etch::Corners::all(8.0f);
        card.continuous_corners = true;
        card.focusable = true;
        if (active) {
            apply_comic_card_shadows(card, palette_, 0.8f);
        }
        etch::begin_box(card);

        // Inked thumbnail (InlayImageLoader GPU texture if cached, else crisp manga page sheet)
        InlayImageResult thumb = {};
        const bool has_thumb = inlay_panels_.resolve_thumb("page:" + std::to_string(pg.id), &thumb) && thumb.texture != nullptr;
        etch::begin_box({
            .width = etch::Sizing::fixed(36.0f),
            .height = etch::Sizing::fixed(48.0f),
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .background = palette_.chrome,
            .border_color = active ? palette_.impact : palette_.border_strong,
            .border_width = 1.0f,
            .radius = etch::Corners::all(5.0f),
            .clip_children = true,
        });
        if (has_thumb) {
            etch::image({
                .texture = thumb.texture,
                .width = etch::Sizing::grow(),
                .height = etch::Sizing::grow(),
                .radius = etch::Corners::all(4.0f),
                .fit = etch::ImageFit::Cover,
                .source_size = {thumb.width_px, thumb.height_px},
            });
        } else {
            char idx_buf[16] = {};
            std::snprintf(idx_buf, sizeof(idx_buf), "#%d", pg.page_index + 1);
            etch::text(etch::str_cstr(idx_buf), {
                .color = active ? palette_.impact : palette_.ink_secondary,
                .font_size_px = 11.0f,
                .font_id = fonts_.mono,
                .wrap = false,
                .opentype_flags = etch::OpenTypeFlag_TabularNums,
            });
        }
        etch::end_box();

        // Page filename, chapter, status & L_inf == 0 seal
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .gap = 3.0f,
            .shrink_width = true,
        });
        etch::text(to_etch_str(pg.filename), {
            .color = palette_.ink,
            .font_size_px = 12.0f,
            .font_id = active ? fonts_.bold : fonts_.sans,
            .wrap = false,
            .ellipsis = true,
        });
        if (!pg.chapter_title.empty()) {
            etch::text(to_etch_str(pg.chapter_title), {
                .color = palette_.ink_muted,
                .font_size_px = 10.5f,
                .font_id = fonts_.sans,
                .wrap = false,
                .ellipsis = true,
            });
        }
        etch::begin_box({.axis = etch::Axis::Row, .gap = 5.0f, .align_y = etch::AlignY::Center});
        char nb_buf[24] = {};
        if (lang == UiLang::Zh) {
            std::snprintf(nb_buf, sizeof(nb_buf), "%d 节点", pg.total_nodes);
        } else {
            std::snprintf(nb_buf, sizeof(nb_buf), "%d nodes", pg.total_nodes);
        }
        etch::text(etch::str_cstr(nb_buf), {
            .color = palette_.ink_secondary,
            .font_size_px = 10.0f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        if (pg.needs_review) {
            comic_badge(tr(lang, "待审", "REV"), with_alpha(palette_.amber, 36u), palette_.amber, with_alpha(palette_.amber, 160u), fonts_);
        } else if (pg.bit_exact_unmasked_ratio >= 0.9999) {
            comic_badge(etch::str_lit("L∞=0"), with_alpha(palette_.cyan, 30u), palette_.cyan, with_alpha(palette_.cyan, 140u), fonts_);
        }
        etch::end_box();
        etch::end_box();

        if (hov) {
            if (mini_icon_btn(etch::id_index(etch::id("prismt_pg_del"), static_cast<uint32_t>(pg.id)),
                              icons_.trash, palette_.danger, palette_, tr_cstr(lang, "删除页面", "Delete page"))) {
                if (!state_.demo_mode) bridge_.delete_page(pg.id);
                else push_toast_(tr_cstr(lang, "演示数据受保护", "Demo Protected"),
                                 tr_cstr(lang, "连接 prismtd 控制平面后可删除页面", "Connect prismtd to delete pages"),
                                 ToastLevel::Info);
            }
        }

        etch::end_box();

        if (etch::clicked(row_id)) {
            select_page_(pg.id);
        }
    }

    if (shown == 0) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(18.0f),
            .gap = 6.0f,
            .align_x = etch::AlignX::Center,
        });
        etch::text(tr(lang, "当前视图暂无页面", "No pages in current view"), {
            .color = palette_.ink_muted,
            .font_size_px = 12.0f,
            .font_id = fonts_.sans,
        });
        etch::end_box();
    }

    etch::end_box();
}

void StudioApp::render_sources_tab_() {
    const UiLang lang = state_.ui_lang;
    auto& sd = state_.source_draft;
    etch::begin_box({
        .id = etch::id("prismt_sources_scroll"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(10.0f),
        .gap = 9.0f,
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
    });

    // Quick-probe source selector card
    etch::BoxDesc probe_card = {};
    probe_card.axis = etch::Axis::Col;
    probe_card.width = etch::Sizing::grow();
    probe_card.padding = etch::Padding::all(10.0f);
    probe_card.gap = 8.0f;
    probe_card.background = palette_.surface;
    probe_card.border_color = palette_.border_strong;
    probe_card.border_width = 1.0f;
    probe_card.radius = etch::Corners::all(9.0f);
    etch::begin_box(probe_card);

    etch::text(tr(lang, "在线漫画源探测", "ONLINE COMIC PROBE"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });

    etch::begin_box({.axis = etch::Axis::Row, .gap = 5.0f, .wrap = true});
    const etch::Str kind_labels[3] = {
        etch::str_lit("MangaDex"),
        etch::str_lit("OPDS"),
        tr(lang, "直链 URL", "Direct URL"),
    };
    for (int i = 0; i < 3; ++i) {
        if (compact_chip(etch::id_index(etch::id("prismt_src_k"), static_cast<uint32_t>(i)),
                         kind_labels[i], etch::kInvalidIcon,
                         sd.kind_idx == i, palette_.primary, palette_, fonts_)) {
            sd.kind_idx = i;
        }
    }
    etch::end_box();

    if (sd.kind_idx == 0) {
        auto qd = styled_input_desc(etch::id("prismt_src_query"), sd.query, sizeof(sd.query),
                                    tr(lang, "搜索 MangaDex 作品名...", "Search MangaDex title..."), palette_, fonts_, 28.0f);
        qd.submit_on_enter = true;
        if (etch::text_input(qd).submitted) {
            trigger_source_probe_();
        }
    } else {
        auto ud = styled_input_desc(etch::id("prismt_src_url"), sd.url, sizeof(sd.url),
                                    tr(lang, "https://... OPDS / 图集 / CBZ", "https://... OPDS / Gallery / CBZ"), palette_, fonts_, 28.0f);
        ud.submit_on_enter = true;
        if (etch::text_input(ud).submitted) {
            trigger_source_probe_();
        }
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
    if (comic_button(etch::id("prismt_src_probe_btn"),
                     sd.probing ? tr(lang, "探测中...", "Probing...") : tr(lang, "探测", "Probe"),
                     icons_.search, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, sd.probing, 28.0f)) {
        trigger_source_probe_();
    }
    etch::checkbox({
        .id = etch::id("prismt_src_datasaver"),
        .label = tr(lang, "省流图源", "Data Saver"),
        .checked = &sd.data_saver,
        .box_size_px = 15.0f,
        .font_size_px = 11.5f,
        .accent = palette_.primary,
    });
    etch::end_box();
    etch::end_box();

    // Probe results: Comics or Chapters
    if (!sd.result.comics.empty()) {
        zed_section_header(tr(lang, "搜索结果", "SEARCH RESULTS"),
                           tr(lang, "点击查看章节", "CLICK FOR CHAPTERS"), palette_, fonts_, palette_.cyan);
        for (size_t i = 0u; i < sd.result.comics.size(); ++i) {
            const auto& cm = sd.result.comics[i];
            const uint32_t cid = etch::id_index(etch::id("prismt_src_cm"), static_cast<uint32_t>(i));
            if (etch::hovered(cid)) etch::set_cursor(etch::Cursor::Hand);
            etch::begin_box({
                .id = cid,
                .axis = etch::Axis::Col,
                .width = etch::Sizing::grow(),
                .padding = etch::Padding::xy(9.0f, 7.0f),
                .gap = 3.0f,
                .background = palette_.surface,
                .border_color = etch::hovered(cid) ? palette_.primary : palette_.border,
                .border_width = 1.0f,
                .radius = etch::Corners::all(7.0f),
            });
            etch::text(to_etch_str(cm.title), {
                .color = palette_.ink,
                .font_size_px = 12.0f,
                .font_id = fonts_.bold,
                .wrap = false,
                .ellipsis = true,
            });
            etch::text(to_etch_str(cm.source_kind + " · " + cm.format_profile), {
                .color = palette_.ink_muted,
                .font_size_px = 10.5f,
                .font_id = fonts_.mono,
                .wrap = false,
            });
            etch::end_box();
            if (etch::clicked(cid)) {
                sd.selected_manga_id = cm.id;
                sd.selected_manga_title = cm.title;
                trigger_source_probe_(cm.id);
            }
        }
    }

    if (!sd.result.chapters.empty()) {
        zed_section_header(tr(lang, "章节列表", "CHAPTERS"), to_etch_str(std::to_string(sd.result.chapters.size())), palette_, fonts_, palette_.impact);
        for (size_t i = 0u; i < sd.result.chapters.size(); ++i) {
            const auto& ch = sd.result.chapters[i];
            etch::begin_box({
                .axis = etch::Axis::Row,
                .width = etch::Sizing::grow(),
                .padding = etch::Padding::xy(9.0f, 7.0f),
                .gap = 6.0f,
                .align_y = etch::AlignY::Center,
                .background = palette_.surface,
                .border_color = palette_.border,
                .border_width = 1.0f,
                .radius = etch::Corners::all(7.0f),
            });
            etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 2.0f, .shrink_width = true});
            const std::string ch_lbl = !ch.title.empty() ? ch.title : ("Ch." + ch.chapter_num);
            etch::text(to_etch_str(ch_lbl), {
                .color = palette_.ink,
                .font_size_px = 11.5f,
                .font_id = fonts_.bold,
                .wrap = false,
                .ellipsis = true,
            });
            char ch_meta[48] = {};
            if (lang == UiLang::Zh) {
                std::snprintf(ch_meta, sizeof(ch_meta), "%d页 · %s", ch.page_count, ch.language.c_str());
            } else {
                std::snprintf(ch_meta, sizeof(ch_meta), "%dp · %s", ch.page_count, ch.language.c_str());
            }
            etch::text(etch::str_cstr(ch_meta), {
                .color = palette_.ink_muted,
                .font_size_px = 10.0f,
                .font_id = fonts_.mono,
                .wrap = false,
                .opentype_flags = etch::OpenTypeFlag_TabularNums,
            });
            etch::end_box();
            if (comic_button(etch::id_index(etch::id("prismt_ch_tr"), static_cast<uint32_t>(i)),
                             tr(lang, "翻译", "Translate"), icons_.sparkles, ComicBtnStyle::Accent,
                             palette_, fonts_, &fx_, state_.viewport, false, 26.0f)) {
                start_source_chapter_translate_(ch);
            }
            etch::end_box();
        }
    }

    // Saved Sources section
    zed_section_header(tr(lang, "已保存图源", "SAVED SOURCES"), to_etch_str(std::to_string(state_.sources.size())), palette_, fonts_, palette_.primary);
    for (const ComicSource& cs : state_.sources) {
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::xy(9.0f, 7.0f),
            .gap = 6.0f,
            .align_y = etch::AlignY::Center,
            .background = palette_.surface,
            .border_color = palette_.border,
            .border_width = 1.0f,
            .radius = etch::Corners::all(7.0f),
        });
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 2.0f, .shrink_width = true});
        etch::text(to_etch_str(cs.name), {
            .color = palette_.ink,
            .font_size_px = 11.5f,
            .font_id = fonts_.bold,
            .wrap = false,
            .ellipsis = true,
        });
        etch::text(to_etch_str(cs.kind + " · " + cs.base_url), {
            .color = palette_.ink_muted,
            .font_size_px = 10.0f,
            .font_id = fonts_.mono,
            .wrap = false,
            .ellipsis = true,
        });
        etch::end_box();
        if (mini_icon_btn(etch::id_index(etch::id("prismt_src_del"), static_cast<uint32_t>(cs.id)),
                          icons_.trash, palette_.danger, palette_, tr_cstr(lang, "删除已存图源", "Delete saved source"))) {
            if (!state_.demo_mode) bridge_.delete_source(cs.id);
        }
        etch::end_box();
    }

    // Add Source inline form
    if (compact_chip(etch::id("prismt_src_add_toggle"),
                     sd.show_add_source ? tr(lang, "收起添加表单", "Hide Add Source") : tr(lang, "添加图源", "Add Saved Source"),
                     icons_.plus, sd.show_add_source, palette_.primary, palette_, fonts_)) {
        sd.show_add_source = !sd.show_add_source;
    }
    if (sd.show_add_source) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(9.0f),
            .gap = 6.0f,
            .background = palette_.surface,
            .border_color = palette_.border_strong,
            .border_width = 1.0f,
            .radius = etch::Corners::all(8.0f),
        });
        etch::text_input(styled_input_desc(etch::id("prismt_ns_name"), sd.new_src_name, sizeof(sd.new_src_name),
                                           tr(lang, "图源名称（如 本地 Komga）", "Source name (e.g. Local Komga)"), palette_, fonts_, 28.0f));
        etch::text_input(styled_input_desc(etch::id("prismt_ns_url"), sd.new_src_url, sizeof(sd.new_src_url),
                                           tr(lang, "基础地址 Base URL", "Base URL"), palette_, fonts_, 28.0f));
        if (comic_button(etch::id("prismt_ns_save"), tr(lang, "保存图源", "Save Source"), icons_.check,
                         ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 27.0f)) {
            if (sd.new_src_name[0] != '\0' && sd.new_src_url[0] != '\0') {
                ComicSource ns;
                ns.name = sd.new_src_name;
                ns.base_url = sd.new_src_url;
                ns.kind = kSavedSourceKinds[static_cast<size_t>(std::clamp(sd.new_src_kind_idx, 0, 2))];
                if (state_.demo_mode) {
                    ns.id = static_cast<int64_t>(state_.sources.size()) + 10;
                    state_.sources.push_back(ns);
                    push_toast_(tr_cstr(lang, "图源已保存（演示）", "Source Saved (Demo)"), ns.name, ToastLevel::Success);
                } else {
                    bridge_.create_source(ns);
                }
                sd.new_src_name[0] = '\0';
                sd.new_src_url[0] = '\0';
                sd.show_add_source = false;
            }
        }
        etch::end_box();
    }

    etch::end_box();
}

// ============================================================================
// Stage Toolbar (38px) & Welcome Stage
// ============================================================================

void StudioApp::render_stage_toolbar_() {
    const UiLang lang = state_.ui_lang;
    const uint32_t kBarId = etch::id("prismt_stage_toolbar");
    const etch::Rect prev_b = etch::element_bounds(kBarId);
    const float bar_w = (prev_b.w > 100.0f)
        ? prev_b.w
        : (state_.viewport.x - (state_.left_dock_open ? state_.left_dock_width : 0.0f)
                             - (state_.right_dock_open ? state_.right_dock_width : 0.0f));
    const bool wide = (bar_w >= 880.0f);

    etch::begin_box({
        .id = kBarId,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(38.0f),
        .padding = etch::Padding::xy(8.0f, 0.0f),
        .gap = 5.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.surface,
        .border_color = palette_.border,
        .clip_children = true,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::set_a11y_override({
        .element_id = kBarId,
        .role = etch::A11yRole::Toolbar,
        .label = etch::str_lit("Manga Stage Toolbar"),
        .has_role = true,
        .has_label = true,
    });

    // View mode gliding pill tabs
    const uint32_t kModeHero = etch::id("prismt_stage_mode_hero");
    if (comic_pill_tab(etch::id("prismt_vm_final"), kModeHero, tr(lang, "成图", "Final"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::Final, palette_, fonts_)) {
        set_view_mode(StageViewMode::Final);
    }
    if (comic_pill_tab(etch::id("prismt_vm_raw"), kModeHero, tr(lang, "原图", "Raw"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::Raw, palette_, fonts_)) {
        set_view_mode(StageViewMode::Raw);
    }
    if (comic_pill_tab(etch::id("prismt_vm_split"), kModeHero, tr(lang, "斜切对比", "Split"), icons_.slash_split,
                       state_.view_mode == StageViewMode::Split, palette_, fonts_)) {
        set_view_mode(StageViewMode::Split);
    }
    if (comic_pill_tab(etch::id("prismt_vm_diff"), kModeHero, tr(lang, "像素差异", "Diff"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::OpticalDiff, palette_, fonts_)) {
        set_view_mode(StageViewMode::OpticalDiff);
    }

    if (state_.view_mode == StageViewMode::Split) {
        if (compact_chip(etch::id("prismt_slash_deg"), etch::str_lit("10°"), etch::kInvalidIcon,
                         state_.slash_diagonal, palette_.impact, palette_, fonts_, 24.0f,
                         tr_cstr(lang, "切换 10° 作画斜切刀刃", "Toggle 10° Sakuga diagonal blade"))) {
            state_.slash_diagonal = !state_.slash_diagonal;
        }
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    // Overlay toggle chips (compact icon + optional label when wide)
    if (compact_chip(etch::id("prismt_ov_boxes"), wide ? tr(lang, "气泡框", "Boxes") : etch::Str{}, icons_.layout_grid,
                     state_.show_boxes, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "显示/隐藏气泡框 (B)", "Toggle Bubble Boxes (B)"))) {
        state_.show_boxes = !state_.show_boxes;
    }
    if (compact_chip(etch::id("prismt_ov_flow"), wide ? tr(lang, "阅读流", "Flow") : etch::Str{}, icons_.flow_dag,
                     state_.show_flow_dag, palette_.impact, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "显示/隐藏阅读顺序流 DAG (F)", "Toggle Reading-Order Flow DAG (F)"))) {
        state_.show_flow_dag = !state_.show_flow_dag;
    }
    if (compact_chip(etch::id("prismt_ov_loupe"), wide ? tr(lang, "放大镜", "Loupe") : etch::Str{}, icons_.loupe,
                     state_.loupe_enabled, palette_.cyan, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "开启/关闭光学像素放大镜 (Z)", "Toggle Optical Pixel Loupe (Z)"))) {
        state_.loupe_enabled = !state_.loupe_enabled;
    }
    if (compact_chip(etch::id("prismt_ov_draw"), wide ? tr(lang, "画新框", "New Box") : etch::Str{}, icons_.crosshair,
                     state_.tool == CanvasTool::DrawBox, palette_.amber, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "手动框选新建文本框 (N)", "Draw Manual Text Box (N)"))) {
        state_.tool = (state_.tool == CanvasTool::DrawBox) ? CanvasTool::Select : CanvasTool::DrawBox;
    }

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});

    // Zoom controls
    if (mini_icon_btn(etch::id("prismt_zm_out"), icons_.minus, palette_.ink, palette_, tr_cstr(lang, "缩小", "Zoom out"))) {
        canvas_.zoom_by(0.84f);
    }
    char z_buf[16] = {};
    std::snprintf(z_buf, sizeof(z_buf), "%.0f%%", state_.last_canvas_zoom * 100.0f);
    if (compact_chip(etch::id("prismt_zm_fit"), etch::str_cstr(z_buf), etch::kInvalidIcon,
                     false, palette_.primary, palette_, fonts_, 24.0f, tr_cstr(lang, "适应视口 (0)", "Fit page to viewport (0)"))) {
        canvas_.reset_fit();
    }
    if (mini_icon_btn(etch::id("prismt_zm_in"), icons_.plus, palette_.ink, palette_, tr_cstr(lang, "放大", "Zoom in"))) {
        canvas_.zoom_by(1.18f);
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    // Page Stepper (< 1 / N >)
    if (mini_icon_btn(etch::id("prismt_pg_prev"), icons_.chevron_left, palette_.ink, palette_, tr_cstr(lang, "上一页 ([)", "Previous page ([)"))) {
        step_page_(-1);
    }
    int cur_page_num = 0;
    for (size_t i = 0u; i < state_.pages.size(); ++i) {
        if (state_.pages[i].id == state_.selected_page_id) {
            cur_page_num = static_cast<int>(i) + 1;
            break;
        }
    }
    char step_buf[24] = {};
    std::snprintf(step_buf, sizeof(step_buf), "%d/%zu", cur_page_num, state_.pages.size());
    etch::text(etch::str_cstr(step_buf), {
        .color = palette_.ink_secondary,
        .font_size_px = 11.0f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    if (mini_icon_btn(etch::id("prismt_pg_next"), icons_.chevron_right, palette_.ink, palette_, tr_cstr(lang, "下一页 (])", "Next page (])"))) {
        step_page_(+1);
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    // Stage quick actions: Retranslate, PSD, CBZ
    if (compact_chip(etch::id("prismt_act_retrans"), wide ? tr(lang, "重译本页", "Retranslate") : etch::Str{}, icons_.sparkles,
                     state_.busy_retranslate, palette_.impact, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "使用 LLM 重新翻译当前页", "Retranslate active page with LLM"))) {
        retranslate_active_page_();
    }
    if (compact_chip(etch::id("prismt_act_psd"),
                     wide ? tr(lang, "导出 PSD", "Export PSD") : tr(lang, "导出 PSD", "PSD"),
                     icons_.download, false, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "导出分层 Photoshop (.psd)", "Export layered Photoshop (.psd)"))) {
        start_export_dialog_(PendingDialogKind::SavePsd);
    }
    if (compact_chip(etch::id("prismt_act_cbz"),
                     wide ? tr(lang, "导出 CBZ", "Export CBZ") : tr(lang, "导出 CBZ", "CBZ"),
                     etch::kInvalidIcon, false, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "导出整部作品归档 (.cbz)", "Export work archive (.cbz)"))) {
        start_export_dialog_(PendingDialogKind::SaveCbz);
    }

    etch::end_box();
}

void StudioApp::render_welcome_stage_() {
    const UiLang lang = state_.ui_lang;
    const uint32_t kWelId = etch::id("prismt_welcome_stage");
    etch::begin_box({
        .id = kWelId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.canvas,
        .clip_children = true,
    });

    const etch::Rect b = etch::element_bounds(kWelId);
    if (b.w > 20.0f && b.h > 20.0f) {
        fx_.render_paper_halftone(ctx_, {0.0f, 0.0f, b.w, b.h}, {0.0f, 0.0f}, 1.0f, palette_.dark);
    }

    etch::BoxDesc card = {};
    card.axis = etch::Axis::Col;
    card.width = etch::Sizing::fixed(440.0f);
    card.padding = etch::Padding::all(28.0f);
    card.gap = 12.0f;
    card.align_x = etch::AlignX::Center;
    card.background = palette_.surface;
    card.border_color = palette_.dark ? palette_.primary : palette_.ink;
    card.border_width = 1.5f;
    card.radius = etch::Corners::all(14.0f);
    card.continuous_corners = true;
    apply_comic_card_shadows(card, palette_, 1.5f);
    etch::begin_box(card);

    etch::icon({.icon_id = icons_.prism_logo, .size_px = 36.0f, .color = palette_.primary});
    etch::text(tr(lang, "PRISM-T 光学嵌字工作台", "PRISM-T OPTICAL TYPESET STUDIO"), {
        .color = palette_.ink,
        .font_size_px = 16.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.7f,
        .wrap = false,
    });
    etch::text(tr(lang, "拖放 PNG / JPG / CBZ 到窗口任意处、导入漫画章节，或加载交互式光学演示。",
                  "Drop PNG / JPG / CBZ anywhere, import a manga chapter, or launch the interactive optical demo."), {
        .color = palette_.ink_secondary,
        .font_size_px = 12.5f,
        .font_id = fonts_.sans,
        .wrap = true,
        .align_x = etch::AlignX::Center,
    });

    etch::begin_box({.axis = etch::Axis::Row, .padding = {.top = 6.0f}, .gap = 10.0f});
    if (comic_button(etch::id("prismt_wel_import"), tr(lang, "导入漫画", "Import Manga"), icons_.upload,
                     ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, false, 32.0f)) {
        open_modal(ActiveModal::ImportTranslate);
    }
    if (comic_button(etch::id("prismt_wel_demo"), tr(lang, "加载演示页", "Load Demo Page"), icons_.sparkles,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 32.0f)) {
        load_demo_workspace();
        trigger_demo_burst("起動!");
    }
    etch::end_box();

    if (!state_.daemon_online && !state_.demo_mode) {
        if (comic_button(etch::id("prismt_wel_launch"), tr(lang, "启动本地 prismtd 服务", "Launch Local prismtd Daemon"), icons_.play,
                         ComicBtnStyle::Accent, palette_, fonts_, &fx_, state_.viewport, false, 30.0f)) {
            launch_daemon_now_();
        }
    }
    etch::end_box();
    etch::end_box();
}

// ============================================================================
// Right Inspector Dock (Bubble / Narrative / Telemetry)
// ============================================================================

void StudioApp::render_right_dock_() {
    const uint32_t kRightDockId = etch::id("prismt_right_dock");
    etch::begin_box({
        .id = kRightDockId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.surface,
        .clip_children = true,
    });
    etch::set_a11y_override({
        .element_id = kRightDockId,
        .role = etch::A11yRole::Region,
        .label = etch::str_lit("Right Inspector Dock"),
        .has_role = true,
        .has_label = true,
    });

    // Top gliding pill tab bar
    const UiLang lang = state_.ui_lang;
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(38.0f),
        .padding = etch::Padding::xy(8.0f, 0.0f),
        .gap = 4.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    const uint32_t kHero = etch::id("prismt_right_tab_hero");
    const int rev_cnt = state_.active_dom ? state_.active_dom->metrics.needs_review_nodes : -1;
    if (comic_pill_tab(etch::id("prismt_rtab_bubble"), kHero, tr(lang, "气泡编辑", "Bubble"), icons_.edit,
                       state_.right_tab == RightDockTab::Bubble, palette_, fonts_, rev_cnt > 0 ? rev_cnt : -1)) {
        state_.right_tab = RightDockTab::Bubble;
    }
    if (comic_pill_tab(etch::id("prismt_rtab_narrative"), kHero, tr(lang, "叙事档案", "Narrative"), icons_.file_text,
                       state_.right_tab == RightDockTab::Narrative, palette_, fonts_)) {
        state_.right_tab = RightDockTab::Narrative;
    }
    if (comic_pill_tab(etch::id("prismt_rtab_telemetry"), kHero, tr(lang, "光学遥测", "Telemetry"), icons_.shield_exact,
                       state_.right_tab == RightDockTab::Telemetry, palette_, fonts_)) {
        state_.right_tab = RightDockTab::Telemetry;
    }
    etch::end_box();

    switch (state_.right_tab) {
        case RightDockTab::Bubble:    render_bubble_tab_(); break;
        case RightDockTab::Narrative: render_narrative_tab_(); break;
        case RightDockTab::Telemetry: render_telemetry_tab_(); break;
    }

    etch::end_box();
}

void StudioApp::render_bubble_tab_() {
    const UiLang lang = state_.ui_lang;
    etch::begin_box({
        .id = etch::id("prismt_bubble_scroll"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(11.0f),
        .gap = 10.0f,
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
    });

    if (!state_.active_dom || state_.active_dom->nodes.empty()) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(20.0f),
            .gap = 6.0f,
            .align_x = etch::AlignX::Center,
        });
        etch::text(tr(lang, "当前页暂无文本气泡", "No text bubbles on active page"), {
            .color = palette_.ink_muted,
            .font_size_px = 12.0f,
            .font_id = fonts_.sans,
        });
        etch::text(tr(lang, "按 N 键可在画布上手动框选新建文本框。", "Press N to draw a manual text box."), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.mono,
        });
        etch::end_box();
        etch::end_box();
        return;
    }

    // Reading-order node selector chips
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 5.0f});
    for (size_t i = 0u; i < state_.active_dom->nodes.size(); ++i) {
        const TextNodeView& n = state_.active_dom->nodes[i];
        const bool sel = (static_cast<int>(i) == state_.selected_node_idx);
        char lbl[24] = {};
        std::snprintf(lbl, sizeof(lbl), "#%d%s", display_reading_order(*state_.active_dom, i),
                      n.uncertainty.needs_review ? " !" : "");
        const etch::Color accent = n.uncertainty.needs_review ? palette_.amber : palette_.impact;
        if (compact_chip(etch::id_index(etch::id("prismt_nchip"), static_cast<uint32_t>(i)),
                         etch::str_cstr(lbl), etch::kInvalidIcon, sel, accent, palette_, fonts_, 24.0f)) {
            select_node_(static_cast<int>(i));
        }
    }
    etch::end_box();

    const TextNodeView* node = current_node_();
    if (!node) {
        etch::end_box();
        return;
    }

    // Node classification & restoration badges card
    etch::BoxDesc meta_card = {};
    meta_card.axis = etch::Axis::Col;
    meta_card.width = etch::Sizing::grow();
    meta_card.padding = etch::Padding::all(10.0f);
    meta_card.gap = 6.0f;
    meta_card.background = palette_.surface;
    meta_card.border_color = palette_.dark ? palette_.border_strong : palette_.ink;
    meta_card.border_width = 1.25f;
    meta_card.radius = etch::Corners::all(9.0f);
    meta_card.continuous_corners = true;
    apply_comic_card_shadows(meta_card, palette_, 0.75f);
    etch::begin_box(meta_card);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 4.0f});
    comic_badge(str_sv(tr_bubble_kind(lang, node->bubble_kind)), palette_.subtle_tint, palette_.primary, palette_.border_strong, fonts_);
    comic_badge(str_sv(tr_fusion_mode(lang, node->fusion_mode)), with_alpha(palette_.cyan, 26u), palette_.cyan, with_alpha(palette_.cyan, 140u), fonts_);
    if (!node->restoration_path.empty()) {
        comic_badge(str_sv(short_restoration_label(node->restoration_path)), palette_.chrome, palette_.ink_secondary, palette_.border, fonts_);
    }
    if (node->uncertainty.needs_review) {
        comic_badge(tr(lang, "待复核", "NEEDS REVIEW"), with_alpha(palette_.amber, 34u), palette_.amber, palette_.amber, fonts_, icons_.alert_triangle);
    }
    etch::end_box();

    if (!node->uncertainty.reasons.empty()) {
        std::string reasons_str = tr_cstr(lang, "复核提示：", "Review: ");
        for (size_t r = 0u; r < node->uncertainty.reasons.size(); ++r) {
            if (r > 0u) reasons_str += ", ";
            reasons_str += node->uncertainty.reasons[r];
        }
        etch::text(to_etch_str(reasons_str), {
            .color = palette_.amber,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = true,
        });
    }

    // Source OCR box
    etch::text(tr(lang, "源文 OCR", "SOURCE OCR"), {
        .color = palette_.ink_muted,
        .font_size_px = 10.0f,
        .font_id = fonts_.mono,
        .letter_spacing = 0.5f,
    });
    etch::begin_box({
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(9.0f, 7.0f),
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(6.0f),
    });
    const std::string src_txt = !node->source_text.empty()
        ? node->source_text
        : (!node->ocr_text.empty() ? node->ocr_text : tr_cstr(lang, "（空 OCR）", "(empty OCR)"));
    etch::text(to_etch_str(src_txt), {
        .color = palette_.ink,
        .font_size_px = 12.5f,
        .font_id = fonts_.sans,
        .wrap = true,
        .id = etch::id("prismt_bubble_source_txt"),
        .selectable = true,
    });
    etch::end_box();

    // Target Translation Editor + SDF Budget Bar
    const int cur_chars = count_utf8_codepoints(state_.node_draft.target_text);
    const int budget_max = node->char_budget_max > 0 ? node->char_budget_max : 24;
    const float budget_frac = std::clamp(static_cast<float>(cur_chars) / static_cast<float>(budget_max), 0.0f, 1.0f);
    const etch::Color budget_col = (cur_chars > budget_max) ? palette_.danger
                                 : ((cur_chars >= budget_max - 2) ? palette_.amber : palette_.emerald);

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .align_y = etch::AlignY::Center});
    etch::text(tr(lang, "译文排版 (Z1)", "LOCALIZED TEXT (Z1)"), {
        .color = palette_.ink,
        .font_size_px = 10.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    char bud_buf[40] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(bud_buf, sizeof(bud_buf), "%d / %d 字", cur_chars, budget_max);
    } else {
        std::snprintf(bud_buf, sizeof(bud_buf), "%d / %d chars", cur_chars, budget_max);
    }
    etch::text(etch::str_cstr(bud_buf), {
        .color = budget_col,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();

    auto td = styled_input_desc(
        etch::id("prismt_bubble_target_input"),
        state_.node_draft.target_text,
        sizeof(state_.node_draft.target_text),
        tr(lang, "输入本地化漫画台词...", "Enter localized manga dialogue..."),
        palette_, fonts_, 76.0f);
    td.multiline = true;
    td.word_wrap = true;
    td.font_size_px = 13.0f;
    if (etch::text_input(td).changed) {
        state_.node_draft.dirty = true;
    }

    etch::progress_bar({
        .id = etch::id("prismt_sdf_budget_bar"),
        .fraction = budget_frac,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(5.0f),
        .radius = etch::Corners::all(3.0f),
        .track_color = palette_.chrome,
        .fill_color = budget_col,
    });
    etch::end_box();

    // Typography & Optical Styling Card
    etch::BoxDesc style_card = {};
    style_card.axis = etch::Axis::Col;
    style_card.width = etch::Sizing::grow();
    style_card.padding = etch::Padding::all(10.0f);
    style_card.gap = 8.0f;
    style_card.background = palette_.surface;
    style_card.border_color = palette_.border_strong;
    style_card.border_width = 1.0f;
    style_card.radius = etch::Corners::all(9.0f);
    etch::begin_box(style_card);

    etch::text(tr(lang, "排版与墨色样式", "TYPESETTING & INK STYLE"), {
        .color = palette_.ink,
        .font_size_px = 10.5f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });

    // Orientation + Track row (strictly schema-aligned primary / aside)
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true});
    if (compact_chip(etch::id("prismt_ori_v"), tr(lang, "竖排", "Vertical"), etch::kInvalidIcon,
                     state_.node_draft.orientation_idx == 0, palette_.primary, palette_, fonts_)) {
        state_.node_draft.orientation_idx = 0;
        state_.node_draft.dirty = true;
    }
    if (compact_chip(etch::id("prismt_ori_h"), tr(lang, "横排", "Horizontal"), etch::kInvalidIcon,
                     state_.node_draft.orientation_idx == 1, palette_.primary, palette_, fonts_)) {
        state_.node_draft.orientation_idx = 1;
        state_.node_draft.dirty = true;
    }
    etch::box({.width = etch::Sizing::fixed(6.0f), .height = etch::Sizing::fixed(1.0f)});
    if (compact_chip(etch::id("prismt_trk_dlg"), tr(lang, "主轨", "Primary"), etch::kInvalidIcon,
                     state_.node_draft.track_idx == 0, palette_.impact, palette_, fonts_)) {
        state_.node_draft.track_idx = 0;
        state_.node_draft.dirty = true;
    }
    if (compact_chip(etch::id("prismt_trk_asd"), tr(lang, "旁注", "Aside"), etch::kInvalidIcon,
                     state_.node_draft.track_idx == 1, palette_.impact, palette_, fonts_)) {
        state_.node_draft.track_idx = 1;
        state_.node_draft.dirty = true;
    }
    etch::end_box();

    // Font category chips
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 5.0f});
    for (size_t f = 0u; f < kFontCategories.size(); ++f) {
        if (compact_chip(etch::id_index(etch::id("prismt_fcat"), static_cast<uint32_t>(f)),
                         tr_font_category(lang, f), etch::kInvalidIcon,
                         state_.node_draft.font_category_idx == static_cast<int>(f), palette_.primary, palette_, fonts_)) {
            state_.node_draft.font_category_idx = static_cast<int>(f);
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();

    // Outline width & blend alpha sliders
    if (etch::slider({
            .id = etch::id("prismt_sl_outline"),
            .label = tr(lang, "描边光晕", "Outline Halo"),
            .value = &state_.node_draft.outline_width,
            .min_value = 0.0f,
            .max_value = 8.0f,
            .step = 0.25f,
            .format = "%.1f px",
            .height_px = 24.0f,
            .fill_color = palette_.primary,
            .text_color = palette_.ink_secondary,
            .track_color = palette_.chrome,
            .thumb_color = palette_.impact,
        })) {
        state_.node_draft.dirty = true;
    }
    if (etch::slider({
            .id = etch::id("prismt_sl_alpha"),
            .label = tr(lang, "墨色不透明度", "Ink Opacity"),
            .value = &state_.node_draft.blend_alpha,
            .min_value = 0.15f,
            .max_value = 1.0f,
            .step = 0.05f,
            .format = "%.2f",
            .height_px = 24.0f,
            .fill_color = palette_.cyan,
            .text_color = palette_.ink_secondary,
            .track_color = palette_.chrome,
            .thumb_color = palette_.primary,
        })) {
        state_.node_draft.dirty = true;
    }

    // Ink & Outline color preset swatches
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
    etch::text(tr(lang, "墨色", "Ink"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    for (size_t c = 0u; c < kFgColorPresets.size(); ++c) {
        const auto& sw = kFgColorPresets[c];
        const uint32_t sw_id = etch::id_index(etch::id("prismt_fg_sw"), static_cast<uint32_t>(c));
        const bool sel = (state_.node_draft.fg_color_preset == static_cast<int>(c));
        if (etch::hovered(sw_id)) etch::set_cursor(etch::Cursor::Hand);
        etch::begin_box({
            .id = sw_id,
            .width = etch::Sizing::fixed(20.0f),
            .height = etch::Sizing::fixed(20.0f),
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .background = etch::Color::rgba8(static_cast<uint8_t>(sw.rgba[0]), static_cast<uint8_t>(sw.rgba[1]),
                                             static_cast<uint8_t>(sw.rgba[2]), static_cast<uint8_t>(sw.rgba[3])),
            .border_color = sel ? palette_.impact : palette_.border_strong,
            .border_width = sel ? 2.0f : 1.0f,
            .radius = etch::Corners::all(10.0f),
        });
        if (sel) {
            const bool light_sw = (sw.rgba[0] + sw.rgba[1] + sw.rgba[2]) > 450;
            etch::icon({.icon_id = icons_.check, .size_px = 11.0f, .color = light_sw ? palette_.ink : etch::Color::white()});
        }
        etch::end_box();
        etch::set_tooltip(sw_id, etch::str_cstr(tr_cstr(lang, sw.name_zh, sw.name_en)));
        if (etch::clicked(sw_id)) {
            state_.node_draft.fg_color_preset = static_cast<int>(c);
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();
    etch::end_box();

    // Primary Commit & Action Buttons
    if (comic_button(etch::id("prismt_btn_commit_z1"),
                     state_.busy_rerender ? tr(lang, "正在重渲 Z1...", "Rendering Z1...") : tr(lang, "提交并重渲", "Commit & Re-Render"),
                     icons_.spark_vfx, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport,
                     state_.busy_rerender, 34.0f, etch::str_lit("Ctrl+Enter"))) {
        commit_node_edit_(false);
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true});
    if (comic_button(etch::id("prismt_btn_vision_ocr"),
                     state_.busy_translate_box ? tr(lang, "识字中...", "Scanning...") : tr(lang, "视觉识字", "Vision OCR"),
                     icons_.eye, ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport,
                     state_.busy_translate_box, 29.0f)) {
        vision_ocr_selected_node_();
    }
    if (comic_button(etch::id("prismt_btn_mark_rev"), tr(lang, "标记已审", "Reviewed"), icons_.check,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport,
                     state_.busy_rerender, 29.0f)) {
        commit_node_edit_(true);
    }
    if (comic_button(etch::id("prismt_btn_del_node"), tr(lang, "删除", "Delete"), icons_.trash,
                     ComicBtnStyle::Danger, palette_, fonts_, &fx_, state_.viewport,
                     state_.busy_rerender, 29.0f)) {
        delete_selected_node_();
    }
    etch::end_box();

    etch::end_box();
}

void StudioApp::render_narrative_tab_() {
    const UiLang lang = state_.ui_lang;
    auto& pd = state_.personas_draft;
    const uint32_t kNarrPaneId = etch::id("prismt_narrative_pane");
    etch::begin_box({
        .id = kNarrPaneId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.surface,
        .clip_children = true,
    });

    // Quick-add controls bar for Glossary & Personas
    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(10.0f, 8.0f),
        .gap = 6.0f,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
    if (compact_chip(etch::id("prismt_add_gloss_tog"), tr(lang, "添加术语", "Glossary"), icons_.plus,
                     pd.glossary_form_open, palette_.primary, palette_, fonts_)) {
        pd.glossary_form_open = !pd.glossary_form_open;
        if (pd.glossary_form_open) pd.char_form_open = false;
    }
    if (compact_chip(etch::id("prismt_add_char_tog"), tr(lang, "添加角色", "Persona"), icons_.users,
                     pd.char_form_open, palette_.impact, palette_, fonts_)) {
        pd.char_form_open = !pd.char_form_open;
        if (pd.char_form_open) pd.glossary_form_open = false;
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    char lex_buf[48] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(lex_buf, sizeof(lex_buf), "%zu 角色 · %zu 术语",
                      state_.personas.characters.size(), state_.personas.glossary.size());
    } else {
        std::snprintf(lex_buf, sizeof(lex_buf), "%zu ch · %zu terms",
                      state_.personas.characters.size(), state_.personas.glossary.size());
    }
    etch::text(etch::str_cstr(lex_buf), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();

    if (pd.glossary_form_open) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::text_input(styled_input_desc(etch::id("prismt_gl_src"), pd.glossary_src, sizeof(pd.glossary_src),
                                           tr(lang, "原文术语", "Source term"), palette_, fonts_, 27.0f));
        etch::text_input(styled_input_desc(etch::id("prismt_gl_dst"), pd.glossary_dst, sizeof(pd.glossary_dst),
                                           tr(lang, "目标译名", "Target term"), palette_, fonts_, 27.0f));
        if (comic_button(etch::id("prismt_gl_save"), tr(lang, "添加", "Add"), icons_.check,
                         ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, false, 27.0f)) {
            if (pd.glossary_src[0] != '\0' && pd.glossary_dst[0] != '\0') {
                GlossaryTerm t;
                t.work_id = state_.selected_work_id;
                t.source_term = pd.glossary_src;
                t.target_term = pd.glossary_dst;
                t.ruby_override = pd.glossary_ruby;
                if (state_.demo_mode) {
                    t.id = static_cast<int64_t>(state_.personas.glossary.size()) + 10;
                    state_.personas.glossary.push_back(t);
                    inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
                    push_toast_(tr_cstr(lang, "已添加术语（演示）", "Glossary Added (Demo)"), t.source_term + " -> " + t.target_term, ToastLevel::Success);
                } else if (state_.selected_work_id > 0) {
                    bridge_.upsert_glossary(state_.selected_work_id, t);
                }
                pd.glossary_src[0] = '\0';
                pd.glossary_dst[0] = '\0';
                pd.glossary_form_open = false;
            }
        }
        etch::end_box();
    }

    if (pd.char_form_open) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f});
        etch::text_input(styled_input_desc(etch::id("prismt_ch_raw"), pd.char_raw, sizeof(pd.char_raw),
                                           tr(lang, "角色原名", "Raw name"), palette_, fonts_, 27.0f));
        etch::text_input(styled_input_desc(etch::id("prismt_ch_tgt"), pd.char_target, sizeof(pd.char_target),
                                           tr(lang, "角色译名", "Target name"), palette_, fonts_, 27.0f));
        if (comic_button(etch::id("prismt_ch_save"), tr(lang, "添加", "Add"), icons_.check,
                         ComicBtnStyle::Accent, palette_, fonts_, &fx_, state_.viewport, false, 27.0f)) {
            if (pd.char_raw[0] != '\0' && pd.char_target[0] != '\0') {
                Character c;
                c.work_id = state_.selected_work_id;
                c.name_raw = pd.char_raw;
                c.name_target = pd.char_target;
                c.speech_style = pd.char_style;
                if (state_.demo_mode) {
                    c.id = static_cast<int64_t>(state_.personas.characters.size()) + 10;
                    state_.personas.characters.push_back(c);
                    inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
                    push_toast_(tr_cstr(lang, "已添加角色（演示）", "Persona Added (Demo)"), c.name_raw + " -> " + c.name_target, ToastLevel::Success);
                } else if (state_.selected_work_id > 0) {
                    bridge_.upsert_character(state_.selected_work_id, c);
                }
                pd.char_raw[0] = '\0';
                pd.char_target[0] = '\0';
                pd.char_form_open = false;
            }
        }
        etch::end_box();
    }

    // Compact glossary chip strip when terms exist
    if (!state_.personas.glossary.empty()) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 4.0f, .wrap = true, .row_gap = 4.0f});
        const size_t max_chips = std::min<size_t>(state_.personas.glossary.size(), 6u);
        for (size_t i = 0u; i < max_chips; ++i) {
            const auto& g = state_.personas.glossary[i];
            const std::string chip = g.source_term + " -> " + g.target_term;
            comic_badge(to_etch_str(chip), palette_.surface, palette_.ink_secondary, palette_.border, fonts_);
        }
        etch::end_box();
    }
    etch::end_box();

    // Rich scrollable InlayDoc Narrative Dossier (TeX Math + Mermaid Reading-Order DAG + Node Table)
    const uint32_t kDocHostId = etch::id("prismt_narrative_doc_host");
    const etch::Rect host_b = etch::element_bounds(kDocHostId);
    const float doc_w = (host_b.w > 100.0f) ? host_b.w : std::max(260.0f, state_.right_dock_width - 2.0f);
    const float doc_h = (host_b.h > 100.0f) ? host_b.h : std::max(300.0f, state_.viewport.y - 190.0f);

    etch::begin_box({
        .id = kDocHostId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.surface,
        .clip_children = true,
    });
    inlay_panels_.render_narrative_doc(palette_, doc_w, doc_h);
    etch::end_box();

    etch::end_box();
}

void StudioApp::render_telemetry_tab_() {
    const UiLang lang = state_.ui_lang;
    etch::begin_box({
        .id = etch::id("prismt_telemetry_pane"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.canvas,
        .clip_children = true,
    });

    // Header bar with F12 Inspector toggle
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(30.0f),
        .padding = etch::Padding::xy(10.0f, 0.0f),
        .gap = 6.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::box({.width = etch::Sizing::fixed(3.0f), .height = etch::Sizing::fixed(13.0f), .background = palette_.impact, .radius = etch::Corners::all(1.5f)});
    etch::text(tr(lang, "光学遥测面板", "OPTICAL TELEMETRY"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    const bool insp_open = inlay_panels_.inspector_open();
    if (compact_chip(etch::id("prismt_tel_f12"), tr(lang, "F12 调试器", "F12 Inspector"), icons_.sliders,
                     insp_open, palette_.impact, palette_, fonts_, 21.0f)) {
        const bool next = !insp_open;
        inlay_panels_.set_inspector_open(next);
        etch::set_debug_hud_open(ctx_, next);
    }
    etch::end_box();

    // QuickJS-NG TSX InlaySurface + Zero-Copy Native `<Slot name="gpu-bars" />`
    const uint32_t kTelHostId = etch::id("prismt_telemetry_surface_host");
    const etch::Rect host_b = etch::element_bounds(kTelHostId);
    const float sw = (host_b.w > 100.0f) ? host_b.w : std::max(260.0f, state_.right_dock_width - 2.0f);
    const float sh = (host_b.h > 100.0f) ? host_b.h : std::max(300.0f, state_.viewport.y - 140.0f);

    etch::begin_box({
        .id = kTelHostId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
    });
    inlay_panels_.render_telemetry_surface(ctx_, palette_, fonts_, sw, sh);
    etch::end_box();

    etch::end_box();
}

// ============================================================================
// Collapsible Bottom Job Monitor & Live SSE Drawer
// ============================================================================

void StudioApp::render_jobs_drawer_() {
    const UiLang lang = state_.ui_lang;
    const uint32_t kDrawerId = etch::id("prismt_jobs_drawer");
    etch::begin_box({
        .id = kDrawerId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.surface,
        .clip_children = true,
    });
    etch::set_a11y_override({
        .element_id = kDrawerId,
        .role = etch::A11yRole::Region,
        .label = etch::str_lit("Job Monitor and Live SSE Log Drawer"),
        .has_role = true,
        .has_label = true,
    });

    // Drawer header strip (30px)
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(30.0f),
        .padding = etch::Padding::xy(10.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::box({.width = etch::Sizing::fixed(3.0f), .height = etch::Sizing::fixed(13.0f), .background = palette_.cyan, .radius = etch::Corners::all(1.5f)});
    etch::text(tr(lang, "任务管线与实时日志", "JOB PIPELINE & LIVE SSE"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });

    const JobSnapshot* shown_job = state_.active_job ? &(*state_.active_job) : (!state_.jobs.empty() ? &state_.jobs[0] : nullptr);
    if (shown_job) {
        etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(12.0f), .background = palette_.border_strong});
        const std::string_view stg_sv = shown_job->current_stage.empty()
            ? tr_job_status(lang, shown_job->status)
            : tr_stage(lang, shown_job->current_stage);
        char jmeta[128] = {};
        if (lang == UiLang::Zh) {
            std::snprintf(jmeta, sizeof(jmeta), "%.*s · %d/%d · %.1f秒/页 · 预计 %.1f秒",
                          static_cast<int>(stg_sv.size()), stg_sv.data(),
                          shown_job->completed_units, std::max(1, shown_job->total_units),
                          static_cast<double>(shown_job->avg_page_ms) / 1000.0,
                          static_cast<double>(shown_job->eta_ms) / 1000.0);
        } else {
            std::snprintf(jmeta, sizeof(jmeta), "%.*s · %d/%d · %.1fs/pg · ETA %.1fs",
                          static_cast<int>(stg_sv.size()), stg_sv.data(),
                          shown_job->completed_units, std::max(1, shown_job->total_units),
                          static_cast<double>(shown_job->avg_page_ms) / 1000.0,
                          static_cast<double>(shown_job->eta_ms) / 1000.0);
        }
        etch::text(etch::str_cstr(jmeta), {
            .color = palette_.ink_secondary,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});

    if (state_.active_job && (state_.active_job->status == "running" || state_.active_job->status == "queued")) {
        if (comic_button(etch::id("prismt_job_cancel"), tr(lang, "取消任务", "Cancel"), icons_.square,
                         ComicBtnStyle::Danger, palette_, fonts_, &fx_, state_.viewport, false, 22.0f)) {
            if (state_.demo_mode) {
                state_.active_job.reset();
                push_toast_(tr_cstr(lang, "演示任务已停止", "Demo Job Stopped"),
                            tr_cstr(lang, "已清空合成演示任务", "Cleared synthetic active job"),
                            ToastLevel::Warn);
            } else {
                bridge_.cancel_job(state_.active_job->id);
            }
        }
    }
    if (mini_icon_btn(etch::id("prismt_jobs_close"), icons_.close, palette_.ink, palette_, tr_cstr(lang, "关闭任务抽屉 (Ctrl+J)", "Close drawer (Ctrl+J)"))) {
        state_.jobs_drawer_open = false;
        canvas_.reset_fit();
    }
    etch::end_box();

    // Active progress bar + per-page stage pills strip
    if (shown_job) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::xy(10.0f, 6.0f),
            .gap = 5.0f,
            .background = palette_.surface,
            .border_color = palette_.border,
            .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
        });
        const float frac = (shown_job->total_units > 0)
            ? static_cast<float>(shown_job->completed_units) / static_cast<float>(shown_job->total_units)
            : 0.0f;
        etch::progress_bar({
            .id = etch::id("prismt_active_job_bar"),
            .fraction = std::clamp(frac, 0.0f, 1.0f),
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(6.0f),
            .radius = etch::Corners::all(3.0f),
            .track_color = palette_.chrome,
            .fill_color = (shown_job->status == "failed") ? palette_.danger
                        : ((shown_job->status == "completed") ? palette_.emerald : palette_.impact),
        });

        if (!shown_job->units.empty()) {
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 4.0f});
            const size_t max_u = std::min<size_t>(shown_job->units.size(), 10u);
            for (size_t u = 0u; u < max_u; ++u) {
                const auto& unit = shown_job->units[u];
                etch::Color col = palette_.ink_muted;
                if (unit.stage == "page_done") col = palette_.emerald;
                else if (unit.stage == "translating") col = palette_.impact;
                else if (unit.stage == "analyzing" || unit.stage == "rendering") col = palette_.primary;
                else if (unit.stage == "failed") col = palette_.danger;

                const std::string lbl = unit.filename + " · " + std::string(tr_stage(lang, unit.stage));
                comic_badge(to_etch_str(lbl), with_alpha(col, palette_.dark ? 36u : 22u), col, with_alpha(col, 130u), fonts_);
            }
            etch::end_box();
        }
        etch::end_box();
    }

    // Bottom split: Left recent jobs summary + Right scrollable SSE log feed
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .clip_children = true,
    });

    // Recent jobs column
    etch::begin_box({
        .id = etch::id("prismt_recent_jobs_list"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(190.0f),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::all(7.0f),
        .gap = 5.0f,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .clip_children = true,
        .scroll_y = true,
        .border_sides = {0.0f, 1.0f, 0.0f, 0.0f},
    });
    for (size_t i = 0u; i < state_.jobs.size(); ++i) {
        const auto& jb = state_.jobs[i];
        const etch::Color st_col = (jb.status == "completed") ? palette_.emerald
                                 : ((jb.status == "failed") ? palette_.danger
                                 : ((jb.status == "running") ? palette_.impact : palette_.ink_muted));
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::xy(7.0f, 5.0f),
            .gap = 2.0f,
            .background = palette_.surface,
            .border_color = (i == 0u) ? st_col : palette_.border,
            .border_width = 1.0f,
            .radius = etch::Corners::all(6.0f),
        });
        etch::text(to_etch_str(jb.work_title.empty() ? jb.id : jb.work_title), {
            .color = palette_.ink,
            .font_size_px = 11.0f,
            .font_id = fonts_.bold,
            .wrap = false,
            .ellipsis = true,
        });
        const std::string_view st_sv = tr_job_status(lang, jb.status);
        char jb_buf[64] = {};
        if (lang == UiLang::Zh) {
            std::snprintf(jb_buf, sizeof(jb_buf), "%.*s · %d/%d页",
                          static_cast<int>(st_sv.size()), st_sv.data(),
                          jb.completed_units, std::max(1, jb.total_units));
        } else {
            std::snprintf(jb_buf, sizeof(jb_buf), "%.*s · %d/%dp",
                          static_cast<int>(st_sv.size()), st_sv.data(),
                          jb.completed_units, std::max(1, jb.total_units));
        }
        etch::text(etch::str_cstr(jb_buf), {
            .color = st_col,
            .font_size_px = 10.0f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::end_box();
    }
    etch::end_box();

    // Live color-coded SSE Log Feed
    etch::begin_box({
        .id = etch::id("prismt_sse_log_feed"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .padding = etch::Padding::xy(10.0f, 6.0f),
        .gap = 3.0f,
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
        .stick_to_bottom = true,
    });
    if (shown_job && !shown_job->logs.empty()) {
        for (const auto& lg : shown_job->logs) {
            etch::Color msg_col = palette_.ink_secondary;
            etch::Color stg_col = palette_.primary;
            if (lg.level == "error") { msg_col = palette_.danger; stg_col = palette_.danger; }
            else if (lg.level == "warn") { msg_col = palette_.amber; stg_col = palette_.amber; }
            else if (lg.level == "ok" || lg.level == "success") { msg_col = palette_.emerald; stg_col = palette_.emerald; }

            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 7.0f, .align_y = etch::AlignY::Center});
            etch::text(to_etch_str(lg.at), {
                .color = palette_.ink_muted,
                .font_size_px = 10.5f,
                .font_id = fonts_.mono,
                .wrap = false,
                .opentype_flags = etch::OpenTypeFlag_TabularNums,
            });
            if (!lg.stage.empty()) {
                etch::text(to_etch_str("[" + std::string(tr_stage(lang, lg.stage)) + "]"), {
                    .color = stg_col,
                    .font_size_px = 10.5f,
                    .font_id = fonts_.mono,
                    .wrap = false,
                });
            }
            if (!lg.filename.empty()) {
                etch::text(to_etch_str(lg.filename), {
                    .color = palette_.cyan,
                    .font_size_px = 10.5f,
                    .font_id = fonts_.mono,
                    .wrap = false,
                });
            }
            etch::text(to_etch_str(lg.message), {
                .color = msg_col,
                .font_size_px = 11.0f,
                .font_id = fonts_.mono,
                .wrap = false,
                .ellipsis = true,
            });
            etch::end_box();
        }
    } else {
        etch::text(tr(lang, "等待 prismtd 推送实时 SSE 任务事件...", "Waiting for SSE job events from prismtd..."), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.mono,
        });
    }
    etch::end_box();

    etch::end_box();
    etch::end_box();
}

} // namespace prismt
