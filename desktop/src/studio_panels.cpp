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

}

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
                    inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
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
            select_work_(w.id, true);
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
    size_t visible_pages = 0u;
    for (const PageSummary& pg : state_.pages) {
        if (!state_.pages_review_only || pg.needs_review) {
            ++visible_pages;
        }
    }
    char cnt_buf[24] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%zu 页", visible_pages);
    } else {
        std::snprintf(cnt_buf, sizeof(cnt_buf), "%zu p", visible_pages);
    }
    etch::text(etch::str_cstr(cnt_buf), {
        .color = palette_.ink_muted,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();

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
        etch::begin_box({.axis = etch::Axis::Row, .gap = 5.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 3.0f});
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
        } else {
            if (pg.status == "reviewed") {
                comic_badge(tr(lang, "已审", "OK"),
                            with_alpha(palette_.emerald, palette_.dark ? 44u : 28u),
                            palette_.emerald,
                            with_alpha(palette_.emerald, 160u),
                            fonts_,
                            icons_.check);
            }
            if (pg.bit_exact_unmasked_ratio >= 0.9999) {
                comic_badge(etch::str_lit("L∞=0"), with_alpha(palette_.cyan, 30u), palette_.cyan, with_alpha(palette_.cyan, 140u), fonts_);
            }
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

void StudioApp::render_stage_toolbar_() {
    const UiLang lang = state_.ui_lang;
    const uint32_t kBarId = etch::id("prismt_stage_toolbar");
    const etch::Rect prev_b = etch::element_bounds(kBarId);
    const float bar_w = (prev_b.w > 100.0f)
        ? prev_b.w
        : (state_.viewport.x - (state_.left_dock_open ? state_.left_dock_width : 0.0f)
                             - (state_.right_dock_open ? state_.right_dock_width : 0.0f));
    const bool wide = (bar_w >= 980.0f);
    const bool compact_bar = (bar_w < 760.0f);

    etch::begin_box({
        .id = kBarId,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(38.0f),
        .padding = etch::Padding::xy(compact_bar ? 6.0f : 8.0f, 0.0f),
        .gap = compact_bar ? 3.0f : 4.0f,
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

    const uint32_t kModeHero = etch::id("prismt_stage_mode_hero");
    const float tab_pad = compact_bar ? 6.0f : 8.5f;
    if (comic_pill_tab(etch::id("prismt_vm_final"), kModeHero, tr(lang, "成图", "Final"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::Final, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::Final);
    }
    etch::set_tooltip(etch::id("prismt_vm_final"), tr(lang, "译文成图 (1)", "Final Composite (1)"));
    if (comic_pill_tab(etch::id("prismt_vm_raw"), kModeHero, tr(lang, "原图", "Raw"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::Raw, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::Raw);
    }
    etch::set_tooltip(etch::id("prismt_vm_raw"), tr(lang, "原始漫画图 (2)", "Original Raw Page (2)"));
    if (comic_pill_tab(etch::id("prismt_vm_clean"), kModeHero, tr(lang, "底图", "Clean"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::CleanZ0, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::CleanZ0);
    }
    etch::set_tooltip(etch::id("prismt_vm_clean"), tr(lang, "去字底图 Z0 (3)", "Clean Z0 Inpainted Plate (3)"));
    if (comic_pill_tab(etch::id("prismt_vm_split"), kModeHero, tr(lang, "斜切", "Split"),
                       compact_bar ? etch::kInvalidIcon : icons_.slash_split,
                       state_.view_mode == StageViewMode::Split, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::Split);
    }
    etch::set_tooltip(etch::id("prismt_vm_split"), tr(lang, "斜切对比 (4)", "Diagonal Split Compare (4)"));
    if (comic_pill_tab(etch::id("prismt_vm_diff"), kModeHero, tr(lang, "差异", "Diff"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::OpticalDiff, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::OpticalDiff);
    }
    etch::set_tooltip(etch::id("prismt_vm_diff"), tr(lang, "像素差异热力图 (5)", "Optical Diff Heatmap (5)"));

    if (state_.view_mode == StageViewMode::Split) {
        if (compact_chip(etch::id("prismt_slash_deg"), etch::str_lit("10°"), etch::kInvalidIcon,
                         state_.slash_diagonal, palette_.impact, palette_, fonts_, 24.0f,
                         tr_cstr(lang, "切换 10° 斜切对比线", "Toggle 10° diagonal split blade"))) {
            state_.slash_diagonal = !state_.slash_diagonal;
        }
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    if (compact_chip(etch::id("prismt_ov_boxes"), wide ? tr(lang, "气泡框", "Boxes") : etch::Str{}, icons_.layout_grid,
                     state_.show_boxes, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "显示/隐藏气泡框 (B)", "Toggle Bubble Boxes (B)"))) {
        state_.show_boxes = !state_.show_boxes;
    }
    if (compact_chip(etch::id("prismt_ov_flow"), wide ? tr(lang, "阅读流", "Flow") : etch::Str{}, icons_.flow_dag,
                     state_.show_flow_dag, palette_.impact, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "显示/隐藏阅读顺序流 (F)", "Toggle Reading-Order Flow (F)"))) {
        state_.show_flow_dag = !state_.show_flow_dag;
    }
    if (compact_chip(etch::id("prismt_ov_loupe"), wide ? tr(lang, "放大镜", "Loupe") : etch::Str{}, icons_.loupe,
                     state_.loupe_enabled, palette_.cyan, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "开启/关闭像素放大镜 (Z)", "Toggle Optical Pixel Loupe (Z)"))) {
        state_.loupe_enabled = !state_.loupe_enabled;
    }
    if (compact_chip(etch::id("prismt_ov_draw"), wide ? tr(lang, "画新框", "New Box") : etch::Str{}, icons_.crosshair,
                     state_.tool == CanvasTool::DrawBox, palette_.amber, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "手动框选新建文本框 (N)", "Draw Manual Text Box (N)"))) {
        state_.tool = (state_.tool == CanvasTool::DrawBox) ? CanvasTool::Select : CanvasTool::DrawBox;
    }

    if (state_.undo_stack.can_undo() || state_.undo_stack.can_redo()) {
        etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});
        if (mini_icon_btn(etch::id("prismt_tb_undo"), icons_.undo,
                          state_.undo_stack.can_undo() ? palette_.ink : palette_.border_strong, palette_,
                          tr_cstr(lang, "撤销 (Ctrl+Z)", "Undo (Ctrl+Z)"))) {
            if (state_.undo_stack.can_undo()) undo_page_edit_();
        }
        if (mini_icon_btn(etch::id("prismt_tb_redo"), icons_.redo,
                          state_.undo_stack.can_redo() ? palette_.ink : palette_.border_strong, palette_,
                          tr_cstr(lang, "重做 (Ctrl+Shift+Z)", "Redo (Ctrl+Shift+Z)"))) {
            if (state_.undo_stack.can_redo()) redo_page_edit_();
        }
    }

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});

    if (!compact_bar && mini_icon_btn(etch::id("prismt_zm_out"), icons_.minus, palette_.ink, palette_, tr_cstr(lang, "缩小", "Zoom out"))) {
        canvas_.zoom_by(0.84f);
    }
    char z_buf[16] = {};
    std::snprintf(z_buf, sizeof(z_buf), "%.0f%%", state_.last_canvas_zoom * 100.0f);
    if (compact_chip(etch::id("prismt_zm_fit"), etch::str_cstr(z_buf), etch::kInvalidIcon,
                     false, palette_.primary, palette_, fonts_, 24.0f, tr_cstr(lang, "适应视口 (0)", "Fit page to viewport (0)"))) {
        canvas_.reset_fit();
    }
    if (!compact_bar && mini_icon_btn(etch::id("prismt_zm_in"), icons_.plus, palette_.ink, palette_, tr_cstr(lang, "放大", "Zoom in"))) {
        canvas_.zoom_by(1.18f);
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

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

    if (compact_chip(etch::id("prismt_act_retrans"), wide ? tr(lang, "重译", "Retranslate") : etch::Str{}, icons_.sparkles,
                     state_.busy_retranslate, palette_.impact, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "使用 LLM 重新翻译当前页", "Retranslate active page with LLM"))) {
        retranslate_active_page_();
    }
    if (compact_chip(etch::id("prismt_act_png"), etch::str_lit("PNG"), etch::kInvalidIcon,
                     false, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "保存当前成图 (.png)", "Save current composite (.png)"))) {
        start_export_dialog_(PendingDialogKind::SaveCompositePng);
    }
    if (compact_chip(etch::id("prismt_act_psd"), etch::str_lit("PSD"), wide ? icons_.download : etch::kInvalidIcon,
                     false, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "导出分层 Photoshop (.psd)", "Export layered Photoshop (.psd)"))) {
        start_export_dialog_(PendingDialogKind::SavePsd);
    }
    if (compact_chip(etch::id("prismt_act_batch"),
                     compact_bar ? etch::Str{} : (wide ? tr(lang, "批量导出", "Batch") : tr(lang, "批量", "Batch")),
                     compact_bar ? icons_.folder : etch::kInvalidIcon,
                     state_.busy_export, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "批量导出当前作品全部成图 PNG 到文件夹", "Batch export all completed PNGs to a folder"))) {
        start_export_dialog_(PendingDialogKind::BatchExportFolder);
    }
    if (compact_chip(etch::id("prismt_act_cbz"), etch::str_lit("CBZ"), etch::kInvalidIcon,
                     false, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "导出当前作品归档 (.cbz)", "Export work archive (.cbz)"))) {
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
        .padding = etch::Padding::all(20.0f),
        .gap = 14.0f,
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
    card.width = etch::Sizing::fixed(460.0f);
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

    etch::icon({.icon_id = icons_.prism_logo, .size_px = 38.0f, .color = palette_.primary});
    etch::text(tr(lang, "Prism-T 漫画本地化工作台", "Prism-T Manga Localization Studio"), {
        .color = palette_.ink,
        .font_size_px = 16.5f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.4f,
        .wrap = false,
    });
    etch::text(tr(lang, "拖放图片、文件夹或 CBZ 归档到窗口任意处，即可开始无损原画漫画翻译与嵌字精修。",
                  "Drop images, a folder, or a CBZ archive anywhere to start bit-exact manga translation and typesetting."), {
        .color = palette_.ink_secondary,
        .font_size_px = 12.5f,
        .font_id = fonts_.sans,
        .wrap = true,
        .align_x = etch::AlignX::Center,
    });

    etch::begin_box({.axis = etch::Axis::Row, .padding = {.top = 6.0f}, .gap = 10.0f});
    if (comic_button(etch::id("prismt_wel_import"), tr(lang, "导入漫画", "Import Manga"), icons_.upload,
                     ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, false, 34.0f)) {
        open_modal(ActiveModal::ImportTranslate);
    }
    if (comic_button(etch::id("prismt_wel_folder"), tr(lang, "选择文件夹", "Open Folder"), icons_.folder,
                     ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, false, 34.0f)) {
        open_folder_import_dialog_();
    }
    etch::end_box();

    if (!state_.demo_mode && (!state_.daemon_online || (state_.setup_loaded && (!state_.setup_status.ready || state_.setup_status.installing)))) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(12.0f),
            .gap = 8.0f,
            .background = palette_.chrome,
            .border_color = palette_.border_strong,
            .border_width = 1.0f,
            .radius = etch::Corners::all(10.0f),
        });

        if (!state_.daemon_online) {
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 7.0f, .align_y = etch::AlignY::Center});
            etch::box({
                .width = etch::Sizing::fixed(8.0f),
                .height = etch::Sizing::fixed(8.0f),
                .background = state_.daemon_launch_failed ? palette_.danger : palette_.amber,
                .radius = etch::Corners::all(4.0f),
            });
            etch::text(state_.daemon_launching
                           ? tr(lang, "正在自动启动本地翻译服务...", "Starting local translation service...")
                           : tr(lang, "本地翻译服务尚未就绪", "Local translation service is not ready"), {
                .color = palette_.ink,
                .font_size_px = 12.0f,
                .font_id = fonts_.bold,
                .wrap = false,
            });
            etch::end_box();
            if (state_.daemon_launch_failed && !state_.daemon_launch_error.empty()) {
                etch::text(to_etch_str(state_.daemon_launch_error), {
                    .color = palette_.danger,
                    .font_size_px = 11.0f,
                    .font_id = fonts_.mono,
                    .wrap = true,
                });
                if (comic_button(etch::id("prismt_wel_retry_svc"), tr(lang, "重试连接", "Retry Connection"), icons_.refresh,
                                 ComicBtnStyle::Secondary, palette_, fonts_, nullptr, state_.viewport, false, 28.0f)) {
                    launch_daemon_now_();
                }
            }
        } else {
            const auto& ss = state_.setup_status;
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
            etch::icon({.icon_id = icons_.sparkles, .size_px = 14.0f, .color = palette_.impact});
            etch::text(tr(lang, "首次环境与模型初始化", "First-Run Environment & Models Setup"), {
                .color = palette_.ink,
                .font_size_px = 12.0f,
                .font_id = fonts_.bold,
            });
            etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
            char mcnt[32] = {};
            std::snprintf(mcnt, sizeof(mcnt), "%d/%zu", ss.ready_model_count(), ss.models.size());
            comic_badge(etch::str_cstr(mcnt), palette_.surface, palette_.primary, palette_.border_strong, fonts_);
            etch::end_box();

            if (ss.installing) {
                etch::text(ss.message.empty()
                               ? tr(lang, "正在安装运行环境并下载视觉模型权重...", "Installing engine runtime and downloading visual models...")
                               : to_etch_str(ss.message), {
                    .color = palette_.ink_secondary,
                    .font_size_px = 11.0f,
                    .font_id = fonts_.mono,
                    .wrap = true,
                    .opentype_flags = etch::OpenTypeFlag_TabularNums,
                });

                const double clamped_prog = std::clamp(ss.progress, 0.0, 1.0);
                char pct_buf[16] = {};
                std::snprintf(pct_buf, sizeof(pct_buf), "%d%%", static_cast<int>(std::lround(clamped_prog * 100.0)));

                etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .align_y = etch::AlignY::Center});
                etch::progress_bar({
                    .id = etch::id("prismt_wel_setup_bar"),
                    .fraction = static_cast<float>(clamped_prog),
                    .width = etch::Sizing::grow(),
                    .height = etch::Sizing::fixed(6.0f),
                    .radius = etch::Corners::all(3.0f),
                    .track_color = palette_.surface,
                    .fill_color = palette_.impact,
                });
                etch::text(etch::str_cstr(pct_buf), {
                    .color = palette_.ink,
                    .font_size_px = 11.0f,
                    .font_id = fonts_.mono,
                    .wrap = false,
                    .opentype_flags = etch::OpenTypeFlag_TabularNums,
                });
                if (comic_button(etch::id("prismt_wel_setup_cancel"), tr(lang, "取消", "Cancel"), icons_.close,
                                 ComicBtnStyle::Danger, palette_, fonts_, nullptr, state_.viewport, false, 26.0f)) {
                    trigger_setup_cancel_();
                }
                etch::end_box();
            } else {
                etch::text(tr(lang, "尚未完成视觉引擎或模型权重安装。点击下方按钮一键准备本地环境（支持断点续传与代理）。",
                              "Visual engine runtime or model weights are not installed yet. Click below for one-click setup."), {
                    .color = palette_.ink_secondary,
                    .font_size_px = 11.5f,
                    .font_id = fonts_.sans,
                    .wrap = true,
                });

                etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 6.0f});
                for (size_t i = 0u; i < kSetupProfiles.size(); ++i) {
                    const etch::Str plbl = (i == 0u) ? tr(lang, "自动", "Auto")
                                         : ((i == 1u) ? etch::str_lit("CUDA") : etch::str_lit("CPU"));
                    if (compact_chip(etch::id_index(etch::id("prismt_wel_prof"), static_cast<uint32_t>(i)),
                                     plbl, etch::kInvalidIcon, state_.setup_profile_idx == static_cast<int>(i),
                                     palette_.primary, palette_, fonts_, 24.0f)) {
                        state_.setup_profile_idx = static_cast<int>(i);
                    }
                }
                if (compact_chip(etch::id("prismt_wel_mirror"),
                                 tr(lang, "国内镜像", "CN Mirror"), icons_.globe,
                                 state_.setup_use_cn_mirror, palette_.primary, palette_, fonts_, 24.0f,
                                 tr_cstr(lang,
                                         "启用国内镜像加速下载（清华 TUNA PyPI · 南京大学 PyTorch · HF-Mirror）",
                                         "Accelerate downloads via CN mirrors (TUNA PyPI · NJU PyTorch · HF-Mirror)"))) {
                    state_.setup_use_cn_mirror = !state_.setup_use_cn_mirror;
                }
                etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
                if (comic_button(etch::id("prismt_wel_setup_go"), tr(lang, "一键初始化", "Initialize Now"), icons_.download,
                                 ComicBtnStyle::Accent, palette_, fonts_, &fx_, state_.viewport, false, 28.0f)) {
                    trigger_setup_install_();
                }
                etch::end_box();
            }

            if (!ss.error.empty()) {
                etch::text(to_etch_str(ss.error), {
                    .color = palette_.danger,
                    .font_size_px = 10.5f,
                    .font_id = fonts_.mono,
                    .wrap = true,
                });
            } else if (!ss.installing && ss.stage == "canceled" && !ss.message.empty()) {
                etch::text(to_etch_str(ss.message), {
                    .color = palette_.dark ? palette_.amber : palette_.ink_secondary,
                    .font_size_px = 11.0f,
                    .font_id = fonts_.sans,
                    .wrap = true,
                });
            }
        }
        etch::end_box();
    }

    etch::end_box();
    etch::end_box();
}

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
    if (comic_pill_tab(etch::id("prismt_rtab_quality"), kHero, tr(lang, "页面质量", "Quality"), icons_.shield_exact,
                       state_.right_tab == RightDockTab::Quality, palette_, fonts_)) {
        state_.right_tab = RightDockTab::Quality;
    }
    etch::end_box();

    switch (state_.right_tab) {
        case RightDockTab::Bubble:    render_bubble_tab_(); break;
        case RightDockTab::Narrative: render_narrative_tab_(); break;
        case RightDockTab::Quality:   render_quality_tab_(); break;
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

    const bool page_already_reviewed = state_.active_dom &&
                                       !state_.active_dom->summary.needs_review &&
                                       state_.active_dom->summary.status == "reviewed" &&
                                       state_.active_dom->metrics.needs_review_nodes == 0 &&
                                       !state_.node_draft.dirty;
    auto render_mark_reviewed_control = [&]() {
        if (page_already_reviewed) {
            const uint32_t rev_id = etch::id("prismt_btn_mark_rev");
            etch::begin_box({
                .id = rev_id,
                .axis = etch::Axis::Row,
                .width = etch::Sizing::fit(),
                .height = etch::Sizing::fixed(29.0f),
                .padding = etch::Padding::xy(12.0f, 0.0f),
                .gap = 6.0f,
                .align_x = etch::AlignX::Center,
                .align_y = etch::AlignY::Center,
                .background = with_alpha(palette_.emerald, palette_.dark ? 44u : 26u),
                .border_color = with_alpha(palette_.emerald, 150u),
                .border_width = 1.25f,
                .radius = etch::Corners::all(8.0f),
                .continuous_corners = true,
            });
            const uint16_t ok_icon = (icons_.check_circle != etch::kInvalidIcon) ? icons_.check_circle : icons_.check;
            if (ok_icon != etch::kInvalidIcon) {
                etch::icon({.icon_id = ok_icon, .size_px = 14.0f, .color = palette_.emerald});
            }
            etch::text(tr(lang, "已审核", "Reviewed"), {
                .color = palette_.emerald,
                .font_size_px = 12.5f,
                .font_id = fonts_.bold,
                .wrap = false,
            });
            etch::end_box();
            etch::set_tooltip(rev_id, tr(lang, "当前页已复核完成", "Active page is marked reviewed"));
        } else {
            if (comic_button(etch::id("prismt_btn_mark_rev"), tr(lang, "标记已审", "Mark Reviewed"), icons_.check,
                             ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport,
                             state_.busy_rerender, 29.0f)) {
                commit_node_edit_(true, true);
            }
        }
    };

    if (!state_.active_dom || state_.active_dom->nodes.empty()) {
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .padding = etch::Padding::all(20.0f),
            .gap = 8.0f,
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
        if (state_.active_dom) {
            render_mark_reviewed_control();
        }
        etch::end_box();
        etch::end_box();
        return;
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 5.0f});
    for (size_t i = 0u; i < state_.active_dom->nodes.size(); ++i) {
        const TextNodeView& n = state_.active_dom->nodes[i];
        const bool sel = (static_cast<int>(i) == state_.selected_node_idx);
        char lbl[24] = {};
        std::snprintf(lbl, sizeof(lbl), "#%d%s", display_reading_order(*state_.active_dom, i),
                      n.uncertainty.needs_review ? " !" : "");
        const uint16_t chip_icon = n.keep_original ? icons_.shield_exact : etch::kInvalidIcon;
        const etch::Color accent = n.uncertainty.needs_review
            ? palette_.amber
            : (n.keep_original ? palette_.emerald : palette_.impact);
        if (compact_chip(etch::id_index(etch::id("prismt_nchip"), static_cast<uint32_t>(i)),
                         etch::str_cstr(lbl), chip_icon, sel, accent, palette_, fonts_, 24.0f,
                         n.keep_original ? tr_cstr(lang, "已设为保留原图（跳过擦除与重排）", "Keep Original active (skip erasure and typesetting)") : nullptr)) {
            select_node_(static_cast<int>(i));
        }
    }
    etch::end_box();

    const TextNodeView* node = current_node_();
    if (!node) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f});
        render_mark_reviewed_control();
        etch::end_box();
        etch::end_box();
        return;
    }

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

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 4.0f});
    comic_badge(str_sv(tr_bubble_kind(lang, node->bubble_kind)), palette_.subtle_tint, palette_.primary, palette_.border_strong, fonts_);
    comic_badge(str_sv(tr_fusion_mode(lang, node->fusion_mode)), with_alpha(palette_.cyan, 26u), palette_.cyan, with_alpha(palette_.cyan, 140u), fonts_);
    if (!node->restoration_path.empty()) {
        comic_badge(str_sv(short_restoration_label(node->restoration_path)), palette_.chrome, palette_.ink_secondary, palette_.border, fonts_);
    }
    if (state_.node_draft.keep_original) {
        comic_badge(tr(lang, "保留原图", "KEEP ORIGINAL"), with_alpha(palette_.emerald, 28u), palette_.emerald, palette_.emerald, fonts_, icons_.shield_exact);
    }
    if (node->uncertainty.needs_review) {
        comic_badge(tr(lang, "待复核", "NEEDS REVIEW"), with_alpha(palette_.amber, 34u), palette_.amber, palette_.amber, fonts_, icons_.alert_triangle);
    }
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    if (state_.active_dom->nodes.size() >= 2u) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::fit(), .gap = 3.0f, .align_y = etch::AlignY::Center});
        char ord_buf[20] = {};
        std::snprintf(ord_buf, sizeof(ord_buf), "#%d", display_reading_order(*state_.active_dom, static_cast<size_t>(state_.selected_node_idx)));
        etch::text(etch::str_cstr(ord_buf), {
            .color = palette_.ink_muted,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        if (mini_icon_btn(etch::id("prismt_ord_up"), icons_.arrow_up, palette_.primary, palette_,
                          tr_cstr(lang, "提前阅读顺序", "Move earlier in reading order"))) {
            move_selected_node_order_(-1);
        }
        if (mini_icon_btn(etch::id("prismt_ord_dn"), icons_.arrow_down, palette_.primary, palette_,
                          tr_cstr(lang, "延后阅读顺序", "Move later in reading order"))) {
            move_selected_node_order_(+1);
        }
        etch::end_box();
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

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true});
    if (compact_chip(etch::id("prismt_keep_original_tog"),
                     state_.node_draft.keep_original
                         ? tr(lang, "保留原图：已开启", "Keep Original: ON")
                         : tr(lang, "保留原图（跳过翻译）", "Keep Original (Skip)"),
                     icons_.shield_exact,
                     state_.node_draft.keep_original,
                     palette_.emerald,
                     palette_,
                     fonts_,
                     24.0f,
                     tr_cstr(lang,
                             "跳过抹字与重排，对该气泡区域保持原图像素逐字节无损（L∞ = 0）",
                             "Skip erasure and typesetting so this node preserves raw source pixels bit-exact (L∞ = 0)"))) {
        state_.node_draft.keep_original = !state_.node_draft.keep_original;
        state_.node_draft.dirty = true;
    }
    etch::end_box();
    if (state_.node_draft.keep_original) {
        etch::text(tr(lang,
                      "提交后将跳过擦除与排版，严格保留原始像素（L∞ = 0）。",
                      "On commit, erasure and typesetting are skipped and raw pixels stay bit-exact (L∞ = 0)."),
                   {
                       .color = palette_.emerald,
                       .font_size_px = 10.5f,
                       .font_id = fonts_.sans,
                       .wrap = true,
                   });
    }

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
                     state_.node_draft.track == TextTrack::Primary, palette_.impact, palette_, fonts_)) {
        state_.node_draft.track = TextTrack::Primary;
        state_.node_draft.dirty = true;
    }
    if (compact_chip(etch::id("prismt_trk_asd"), tr(lang, "旁注", "Aside"), etch::kInvalidIcon,
                     state_.node_draft.track == TextTrack::Aside, palette_.impact, palette_, fonts_)) {
        state_.node_draft.track = TextTrack::Aside;
        state_.node_draft.dirty = true;
    }
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .wrap = true, .row_gap = 5.0f});
    for (size_t k = 0u; k < kBubbleKinds.size(); ++k) {
        if (compact_chip(etch::id_index(etch::id("prismt_bkind"), static_cast<uint32_t>(k)),
                         str_sv(tr_bubble_kind_compact(lang, kBubbleKinds[k])), etch::kInvalidIcon,
                         state_.node_draft.bubble_kind_idx == static_cast<int>(k), palette_.cyan, palette_, fonts_, 22.0f,
                         std::string(tr_bubble_kind(lang, kBubbleKinds[k])).c_str())) {
            state_.node_draft.bubble_kind_idx = static_cast<int>(k);
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();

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

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
    if (etch::slider({
            .id = etch::id("prismt_sl_fsize"),
            .label = (state_.node_draft.source_font_size_px <= 0.5f)
                         ? tr(lang, "字号 (自动)", "Font Size (Auto)")
                         : tr(lang, "字号", "Font Size"),
            .value = &state_.node_draft.source_font_size_px,
            .min_value = 0.0f,
            .max_value = 96.0f,
            .step = 1.0f,
            .format = (state_.node_draft.source_font_size_px <= 0.5f) ? "Auto" : "%.0f px",
            .height_px = 24.0f,
            .fill_color = palette_.impact,
            .text_color = palette_.ink_secondary,
            .track_color = palette_.chrome,
            .thumb_color = palette_.primary,
        })) {
        state_.node_draft.dirty = true;
    }
    if (state_.node_draft.source_font_size_px > 0.5f) {
        if (compact_chip(etch::id("prismt_fsize_auto"), tr(lang, "自动", "Auto"), etch::kInvalidIcon,
                         false, palette_.primary, palette_, fonts_, 22.0f,
                         tr_cstr(lang, "恢复自动字号求解", "Reset to automatic font sizing"))) {
            state_.node_draft.source_font_size_px = 0.0f;
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center});
    const bool fw_auto = (state_.node_draft.font_weight < 100);
    float fw_slider = fw_auto ? 80.0f : static_cast<float>(state_.node_draft.font_weight);
    if (etch::slider({
            .id = etch::id("prismt_sl_fweight"),
            .label = fw_auto
                         ? tr(lang, "字重 (自动)", "Weight (Auto)")
                         : tr(lang, "字重", "Weight"),
            .value = &fw_slider,
            .min_value = 80.0f,
            .max_value = 900.0f,
            .step = 20.0f,
            .format = fw_auto ? "Auto" : "%.0f",
            .height_px = 24.0f,
            .fill_color = palette_.primary,
            .text_color = palette_.ink_secondary,
            .track_color = palette_.chrome,
            .thumb_color = palette_.impact,
        })) {
        state_.node_draft.font_weight = normalize_font_weight(static_cast<int>(std::lround(fw_slider)));
        state_.node_draft.dirty = true;
    }
    if (!fw_auto) {
        if (compact_chip(etch::id("prismt_fweight_auto"), tr(lang, "自动", "Auto"), etch::kInvalidIcon,
                         false, palette_.primary, palette_, fonts_, 22.0f,
                         tr_cstr(lang, "恢复按原字笔画宽度自动求解字重", "Reset to automatic stroke-width font weight"))) {
            state_.node_draft.font_weight = 0;
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();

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

    auto render_swatch_circle = [&](uint32_t sw_id, const std::array<int, 4>& rgba, bool sel, const char* tooltip) -> bool {
        if (etch::hovered(sw_id)) etch::set_cursor(etch::Cursor::Hand);
        const bool is_transparent = (rgba[3] <= 8);
        etch::begin_box({
            .id = sw_id,
            .width = etch::Sizing::fixed(20.0f),
            .height = etch::Sizing::fixed(20.0f),
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .background = is_transparent
                              ? palette_.chrome
                              : etch::Color::rgba8(static_cast<uint8_t>(std::clamp(rgba[0], 0, 255)),
                                                   static_cast<uint8_t>(std::clamp(rgba[1], 0, 255)),
                                                   static_cast<uint8_t>(std::clamp(rgba[2], 0, 255)),
                                                   static_cast<uint8_t>(std::clamp(rgba[3], 0, 255))),
            .border_color = sel ? palette_.impact : palette_.border_strong,
            .border_width = sel ? 2.0f : 1.0f,
            .radius = etch::Corners::all(10.0f),
        });
        if (is_transparent) {
            etch::draw_line({.from = {4.0f, 16.0f}, .to = {16.0f, 4.0f}, .color = palette_.danger, .thickness = 1.6f});
        } else if (sel) {
            const bool light_sw = (rgba[0] + rgba[1] + rgba[2]) > 450;
            etch::icon({.icon_id = icons_.check, .size_px = 11.0f, .color = light_sw ? palette_.ink : etch::Color::white()});
        }
        etch::end_box();
        if (tooltip && tooltip[0] != '\0') {
            etch::set_tooltip(sw_id, etch::str_cstr(tooltip));
        }
        return etch::clicked(sw_id);
    };

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true});
    etch::text(tr(lang, "文字色", "Ink"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    if (find_exact_color_preset(state_.node_draft.orig_fg_rgba, kFgColorPresets.data(), kFgColorPresets.size()) < 0) {
        const bool orig_sel = (state_.node_draft.fg_color_preset < 0);
        if (render_swatch_circle(etch::id("prismt_fg_sw_orig"), state_.node_draft.orig_fg_rgba, orig_sel,
                                 tr_cstr(lang, "原色（保留原漫画色值）", "Original manga color"))) {
            state_.node_draft.fg_color_preset = -1;
            state_.node_draft.fg_rgba = state_.node_draft.orig_fg_rgba;
            state_.node_draft.fg_modified = false;
            state_.node_draft.dirty = true;
        }
    }
    for (size_t c = 0u; c < kFgColorPresets.size(); ++c) {
        const auto& sw = kFgColorPresets[c];
        const bool sel = (state_.node_draft.fg_color_preset == static_cast<int>(c));
        if (render_swatch_circle(etch::id_index(etch::id("prismt_fg_sw"), static_cast<uint32_t>(c)),
                                 sw.rgba, sel, tr_cstr(lang, sw.name_zh, sw.name_en))) {
            state_.node_draft.fg_color_preset = static_cast<int>(c);
            state_.node_draft.fg_rgba = sw.rgba;
            state_.node_draft.fg_modified = true;
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true});
    etch::text(tr(lang, "描边色", "Outline"), {.color = palette_.ink_muted, .font_size_px = 10.5f, .font_id = fonts_.mono});
    if (find_exact_color_preset(state_.node_draft.orig_outline_rgba, kOutlineColorPresets.data(), kOutlineColorPresets.size()) < 0) {
        const bool orig_sel = (state_.node_draft.outline_color_preset < 0);
        if (render_swatch_circle(etch::id("prismt_ol_sw_orig"), state_.node_draft.orig_outline_rgba, orig_sel,
                                 tr_cstr(lang, "原色（保留原描边色）", "Original outline color"))) {
            state_.node_draft.outline_color_preset = -1;
            state_.node_draft.outline_rgba = state_.node_draft.orig_outline_rgba;
            state_.node_draft.outline_modified = false;
            state_.node_draft.dirty = true;
        }
    }
    for (size_t c = 0u; c < kOutlineColorPresets.size(); ++c) {
        const auto& sw = kOutlineColorPresets[c];
        const bool sel = (state_.node_draft.outline_color_preset == static_cast<int>(c));
        if (render_swatch_circle(etch::id_index(etch::id("prismt_ol_sw"), static_cast<uint32_t>(c)),
                                 sw.rgba, sel, tr_cstr(lang, sw.name_zh, sw.name_en))) {
            state_.node_draft.outline_color_preset = static_cast<int>(c);
            state_.node_draft.outline_rgba = sw.rgba;
            state_.node_draft.outline_modified = true;
            state_.node_draft.dirty = true;
        }
    }
    etch::end_box();
    etch::end_box();

    if (comic_button(etch::id("prismt_btn_commit_z1"),
                     state_.busy_rerender ? tr(lang, "正在重渲 Z1...", "Rendering Z1...") : tr(lang, "提交并重渲", "Commit & Re-Render"),
                     icons_.spark_vfx, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport,
                     state_.busy_rerender, 34.0f, etch::str_lit("Ctrl+Enter"))) {
        commit_node_edit_(false, true);
    }

    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .wrap = true});
    if (comic_button(etch::id("prismt_btn_vision_ocr"),
                     state_.busy_translate_box ? tr(lang, "识字中...", "Scanning...") : tr(lang, "视觉识字", "Vision OCR"),
                     icons_.eye, ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport,
                     state_.busy_translate_box, 29.0f)) {
        vision_ocr_selected_node_();
    }
    render_mark_reviewed_control();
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

    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .padding = etch::Padding::xy(10.0f, 8.0f),
        .gap = 6.0f,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 4.0f});
    if (compact_chip(etch::id("prismt_add_gloss_tog"), tr(lang, "术语", "Glossary"), icons_.plus,
                     pd.glossary_form_open, palette_.primary, palette_, fonts_)) {
        pd.glossary_form_open = !pd.glossary_form_open;
        if (pd.glossary_form_open) {
            pd.char_form_open = false;
            pd.relation_form_open = false;
        }
    }
    if (compact_chip(etch::id("prismt_add_char_tog"), tr(lang, "角色", "Persona"), icons_.users,
                     pd.char_form_open, palette_.impact, palette_, fonts_)) {
        pd.char_form_open = !pd.char_form_open;
        if (pd.char_form_open) {
            pd.glossary_form_open = false;
            pd.relation_form_open = false;
        }
    }
    if (compact_chip(etch::id("prismt_add_rel_tog"), tr(lang, "称谓关系", "Relation"), icons_.flow_dag,
                     pd.relation_form_open, palette_.cyan, palette_, fonts_)) {
        pd.relation_form_open = !pd.relation_form_open;
        if (pd.relation_form_open) {
            pd.glossary_form_open = false;
            pd.char_form_open = false;
        }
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

    if (pd.relation_form_open) {
        if (state_.personas.characters.size() < 2u) {
            etch::text(tr(lang, "请先添加至少 2 名角色，再建立角色间称谓关系。",
                          "Add at least 2 characters before defining a relation."), {
                .color = palette_.ink_muted,
                .font_size_px = 11.0f,
                .font_id = fonts_.sans,
                .wrap = true,
            });
        } else {
            const int n_chars = static_cast<int>(state_.personas.characters.size());
            pd.rel_from_idx = std::clamp(pd.rel_from_idx, 0, n_chars - 1);
            pd.rel_to_idx = std::clamp(pd.rel_to_idx, 0, n_chars - 1);
            if (pd.rel_from_idx == pd.rel_to_idx) {
                pd.rel_to_idx = (pd.rel_from_idx + 1) % n_chars;
            }
            auto char_display = [](const Character& c) -> std::string {
                if (!c.name_target.empty()) return c.name_target;
                if (!c.name_raw.empty()) return c.name_raw;
                return c.cluster_key.empty() ? ("#" + std::to_string(c.id)) : c.cluster_key;
            };
            const auto& c_from = state_.personas.characters[static_cast<size_t>(pd.rel_from_idx)];
            const auto& c_to = state_.personas.characters[static_cast<size_t>(pd.rel_to_idx)];
            const std::string from_lbl = char_display(c_from);
            const std::string to_lbl = char_display(c_to);

            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .align_y = etch::AlignY::Center});
            if (compact_chip(etch::id("prismt_rel_from"), to_etch_str(from_lbl), etch::kInvalidIcon, true, palette_.primary, palette_, fonts_, 24.0f,
                             tr_cstr(lang, "点击切换说话角色", "Click to cycle speaker"))) {
                pd.rel_from_idx = (pd.rel_from_idx + 1) % n_chars;
            }
            etch::text(etch::str_lit("->"), {.color = palette_.ink_muted, .font_size_px = 11.0f, .font_id = fonts_.mono});
            if (compact_chip(etch::id("prismt_rel_to"), to_etch_str(to_lbl), etch::kInvalidIcon, true, palette_.impact, palette_, fonts_, 24.0f,
                             tr_cstr(lang, "点击切换对象角色", "Click to cycle target character"))) {
                pd.rel_to_idx = (pd.rel_to_idx + 1) % n_chars;
            }
            etch::end_box();

            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f});
            etch::text_input(styled_input_desc(etch::id("prismt_rel_hon"), pd.rel_honorific, sizeof(pd.rel_honorific),
                                               tr(lang, "称谓（如 前辈）", "Honorific (e.g. Senpai)"), palette_, fonts_, 27.0f));
            etch::text_input(styled_input_desc(etch::id("prismt_rel_note"), pd.rel_note, sizeof(pd.rel_note),
                                               tr(lang, "关系（如 搭档）", "Note (e.g. Partner)"), palette_, fonts_, 27.0f));
            if (comic_button(etch::id("prismt_rel_save"), tr(lang, "添加", "Add"), icons_.check,
                             ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport, false, 27.0f)) {
                if (pd.rel_honorific[0] != '\0' || pd.rel_note[0] != '\0') {
                    CharacterRelation rel;
                    rel.work_id = state_.selected_work_id;
                    rel.from_char_id = c_from.id;
                    rel.to_char_id = c_to.id;
                    rel.honorific_target = pd.rel_honorific;
                    rel.register_note = pd.rel_note;
                    if (state_.demo_mode) {
                        state_.personas.relations.push_back(rel);
                        inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
                        push_toast_(tr_cstr(lang, "已添加称谓关系（演示）", "Relation Added (Demo)"),
                                    from_lbl + " -> " + to_lbl, ToastLevel::Success);
                    } else if (state_.selected_work_id > 0) {
                        bridge_.upsert_relation(state_.selected_work_id, rel);
                    }
                    pd.rel_honorific[0] = '\0';
                    pd.rel_note[0] = '\0';
                    pd.relation_form_open = false;
                }
            }
            etch::end_box();
        }
    }

    auto removable_chip = [&](uint32_t del_id, const std::string& label, etch::Color accent) -> bool {
        const bool del_hov = etch::hovered(del_id);
        if (del_hov) etch::set_cursor(etch::Cursor::Hand);
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::fit(),
            .height = etch::Sizing::fixed(20.0f),
            .padding = {.left = 6.0f, .right = 3.0f, .top = 0.0f, .bottom = 0.0f},
            .gap = 4.0f,
            .align_y = etch::AlignY::Center,
            .background = palette_.surface,
            .border_color = with_alpha(accent, 130u),
            .border_width = 1.0f,
            .radius = etch::Corners::all(999.0f),
        });
        etch::text(to_etch_str(label), {
            .color = palette_.ink_secondary,
            .font_size_px = 10.0f,
            .font_id = fonts_.sans,
            .wrap = false,
        });
        etch::begin_box({
            .id = del_id,
            .width = etch::Sizing::fixed(14.0f),
            .height = etch::Sizing::fixed(14.0f),
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .background = del_hov ? with_alpha(palette_.danger, 44u) : etch::Color::transparent(),
            .radius = etch::Corners::all(7.0f),
        });
        etch::icon({.icon_id = icons_.close, .size_px = 9.0f, .color = del_hov ? palette_.danger : palette_.ink_muted});
        etch::end_box();
        etch::end_box();
        return etch::clicked(del_id);
    };

    if (!state_.personas.glossary.empty()) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 4.0f, .wrap = true, .row_gap = 4.0f});
        const size_t max_chips = std::min<size_t>(state_.personas.glossary.size(), 8u);
        int delete_gloss_idx = -1;
        for (size_t i = 0u; i < max_chips; ++i) {
            const auto& g = state_.personas.glossary[i];
            const std::string chip = g.source_term + " -> " + g.target_term;
            if (removable_chip(etch::id_index(etch::id("prismt_gl_del"), static_cast<uint32_t>(g.id > 0 ? g.id : static_cast<int64_t>(i + 1u))),
                               chip, palette_.primary)) {
                delete_gloss_idx = static_cast<int>(i);
            }
        }
        etch::end_box();
        if (delete_gloss_idx >= 0 && static_cast<size_t>(delete_gloss_idx) < state_.personas.glossary.size()) {
            const int64_t tid = state_.personas.glossary[static_cast<size_t>(delete_gloss_idx)].id;
            if (state_.demo_mode) {
                state_.personas.glossary.erase(state_.personas.glossary.begin() + delete_gloss_idx);
                inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
            } else if (state_.selected_work_id > 0 && tid > 0) {
                bridge_.delete_glossary(state_.selected_work_id, tid);
            }
        }
    }

    if (!state_.personas.characters.empty()) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 4.0f, .wrap = true, .row_gap = 4.0f});
        const size_t max_chars = std::min<size_t>(state_.personas.characters.size(), 8u);
        int delete_char_idx = -1;
        for (size_t i = 0u; i < max_chars; ++i) {
            const auto& c = state_.personas.characters[i];
            const std::string chip = !c.name_target.empty()
                ? (!c.name_raw.empty() ? (c.name_target + " (" + c.name_raw + ")") : c.name_target)
                : (!c.name_raw.empty() ? c.name_raw : c.cluster_key);
            if (removable_chip(etch::id_index(etch::id("prismt_ch_del"), static_cast<uint32_t>(c.id > 0 ? c.id : static_cast<int64_t>(i + 1u))),
                               chip, palette_.impact)) {
                delete_char_idx = static_cast<int>(i);
            }
        }
        etch::end_box();
        if (delete_char_idx >= 0 && static_cast<size_t>(delete_char_idx) < state_.personas.characters.size()) {
            const int64_t cid = state_.personas.characters[static_cast<size_t>(delete_char_idx)].id;
            if (state_.demo_mode) {
                state_.personas.characters.erase(state_.personas.characters.begin() + delete_char_idx);
                inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
            } else if (state_.selected_work_id > 0 && cid > 0) {
                bridge_.delete_character(state_.selected_work_id, cid);
            }
        }
    }
    etch::end_box();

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

void StudioApp::render_quality_tab_() {
    const UiLang lang = state_.ui_lang;
    etch::begin_box({
        .id = etch::id("prismt_quality_pane"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.canvas,
        .clip_children = true,
    });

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
    etch::text(tr(lang, "页面质量与引擎状态", "PAGE QUALITY & ENGINE"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });
    etch::end_box();

    const uint32_t kQualHostId = etch::id("prismt_quality_surface_host");
    const etch::Rect host_b = etch::element_bounds(kQualHostId);
    const float sw = (host_b.w > 100.0f) ? host_b.w : std::max(260.0f, state_.right_dock_width - 2.0f);
    const float sh = (host_b.h > 100.0f) ? host_b.h : std::max(300.0f, state_.viewport.y - 140.0f);

    etch::begin_box({
        .id = kQualHostId,
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.canvas,
        .clip_children = true,
        .scroll_y = true,
    });
    inlay_panels_.ensure_quality_surface();
    inlay_panels_.sync_quality_state(state_.active_dom ? &(*state_.active_dom) : nullptr, state_.health, state_.stats, state_.setup_status, state_.setup_loaded, palette_, state_.ui_lang);
    inlay_panels_.render_quality_surface(ctx_, palette_, fonts_, sw, sh);
    etch::end_box();

    etch::end_box();
}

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
    etch::text(tr(lang, "任务管线与实时日志", "JOB PIPELINE & ACTIVITY"), {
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

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .clip_children = true,
    });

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
        etch::text(tr(lang, "等待新的翻译任务...", "Waiting for translation jobs..."), {
            .color = palette_.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts_.mono,
        });
    }
    etch::end_box();

    etch::end_box();
    etch::end_box();
}

}
