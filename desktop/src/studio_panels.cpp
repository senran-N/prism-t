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
        const auto drafts = state_.unsaved_bubbles(pg.id);
        if (drafts) {
            const std::string label = std::to_string(drafts) + tr_cstr(lang, " 个草稿", " drafts");
            comic_badge(to_etch_str(label), palette_.subtle_tint, palette_.primary, palette_.border, fonts_);
        }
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
    etch::begin_box({.id = etch::id("prismt_sources_scroll"), .axis = etch::Axis::Col,
                     .width = etch::Sizing::grow(), .height = etch::Sizing::grow(),
                     .padding = etch::Padding::all(10.0f), .gap = 7.0f, .background = palette_.canvas,
                     .clip_children = true, .scroll_y = true});
    const auto note = [&](etch::Str value, etch::Color color) {
        etch::text(value, {.color = color, .font_size_px = 11.5f, .font_id = fonts_.sans, .wrap = true});
    };
    const auto button = [&](uint32_t id, etch::Str label, uint16_t icon, ComicBtnStyle style, bool disabled = false) {
        return comic_button(id, label, icon, style, palette_, fonts_, &fx_, state_.viewport, disabled, 28.0f);
    };
    const auto row = [&](uint32_t id, const std::string& title, const std::string& detail, bool enabled = true) {
        const bool hovered = enabled && etch::hovered(id);
        if (hovered) etch::set_cursor(etch::Cursor::Hand);
        etch::begin_box({.id = id, .axis = etch::Axis::Col, .width = etch::Sizing::grow(),
                         .padding = etch::Padding::xy(9.0f, 7.0f), .gap = 2.0f, .background = palette_.surface,
                         .border_color = hovered ? palette_.primary : palette_.border, .border_width = 1.0f,
                         .radius = etch::Corners::all(7.0f)});
        etch::text(to_etch_str(title), {.color = enabled ? palette_.ink : palette_.ink_muted,
            .font_size_px = 12.0f, .font_id = fonts_.bold, .wrap = true});
        if (!detail.empty()) note(to_etch_str(detail), palette_.ink_muted);
        etch::end_box();
        return enabled && etch::clicked(id);
    };

    if (state_.demo_mode || !state_.daemon_online) {
        note(state_.demo_mode ? tr(lang, "演示模式。打开普通工作台以访问在线图源。", "Open Studio outside demo mode to browse online sources.")
                              : tr(lang, "连接本地服务后即可浏览和导入。", "Connect to the local service to browse and import."), palette_.ink_secondary);
        etch::end_box();
        return;
    }

    std::optional<SourceView> next;
    const auto open_link = [&](const std::string& address, const std::string& label) {
        SourceView view;
        view.label = label;
        view.request = JsonValue::object();
        view.request.set("kind", "direct");
        view.request.set("url", address);
        next = std::move(view);
    };
    if (sd.path.empty()) {
        etch::begin_box({.axis = etch::Axis::Row, .gap = 5.0f, .wrap = true});
        if (compact_chip(etch::id("prismt_src_links"), tr(lang, "打开链接", "Open link"), icons_.globe,
                         !sd.title_search, palette_.primary, palette_, fonts_)) {
            sd.title_search = false; sd.error.clear();
        }
        if (compact_chip(etch::id("prismt_src_search"), tr(lang, "搜 MangaDex", "Search MangaDex"), icons_.search,
                         sd.title_search, palette_.primary, palette_, fonts_)) {
            sd.title_search = true;
            sd.show_bookmark = false;
            std::fill(std::begin(sd.authorization), std::end(sd.authorization), 0);
            sd.error.clear();
        }
        etch::end_box();
        auto input = sd.title_search
            ? styled_input_desc(etch::id("prismt_src_query"), sd.query, sizeof(sd.query), tr(lang, "作品名", "Comic title"), palette_, fonts_, 28.0f)
            : styled_input_desc(etch::id("prismt_src_url"), sd.link, sizeof(sd.link), tr(lang, "漫画或目录链接；多张图片每行一条", "Comic or catalog URL; one image URL per line"), palette_, fonts_, 46.0f);
        input.multiline = !sd.title_search;
        input.submit_on_enter = sd.title_search;
        const char* value = sd.title_search ? sd.query : sd.link;
        const auto edit = etch::text_input(input);
        if (edit.changed && !sd.title_search) {
            std::fill(std::begin(sd.authorization), std::end(sd.authorization), 0);
        }
        if (sd.title_search) {
            etch::text_input(styled_input_desc(etch::id("prismt_src_language"), sd.language, sizeof(sd.language),
                tr(lang, "章节语言，如 en、ja，留空显示全部", "Chapter language, e.g. en, ja; blank for all"), palette_, fonts_, 26.0f));
        }
        if (sd.title_search || contains_case_insensitive(sd.link, "mangadex.org/")) {
            etch::checkbox({.id = etch::id("prismt_src_datasaver"), .label = tr(lang, "使用省流图片", "Use data-saver images"),
                            .checked = &sd.data_saver, .box_size_px = 14.0f, .font_size_px = 11.0f, .accent = palette_.primary});
        }
        if ((button(etch::id("prismt_src_open"), sd.title_search ? tr(lang, "搜索作品", "Search") : tr(lang, "打开链接", "Open link"),
                    sd.title_search ? icons_.search : icons_.globe, ComicBtnStyle::Primary, !value[0]) || edit.submitted) && value[0]) {
            if (sd.title_search) {
                SourceView view;
                view.label = sd.query;
                view.request = JsonValue::object();
                view.request.set("kind", "mangadex_search");
                view.request.set("query", std::string(sd.query));
                next = std::move(view);
            } else open_link(sd.link, tr_cstr(lang, "链接预览", "Link preview"));
        }
        if (!sd.title_search && sd.link[0] && !std::strpbrk(sd.link, "\r\n")) {
            if (compact_chip(etch::id("prismt_src_bookmark"), tr(lang, "保存此图源", "Save this source"), icons_.plus,
                             sd.show_bookmark, palette_.primary, palette_, fonts_)) {
                sd.show_bookmark = !sd.show_bookmark;
                if (!sd.show_bookmark) std::fill(std::begin(sd.authorization), std::end(sd.authorization), 0);
            }
            if (sd.show_bookmark) {
                etch::text_input(styled_input_desc(etch::id("prismt_src_name"), sd.bookmark_name, sizeof(sd.bookmark_name),
                    tr(lang, "图源名称", "Source name"), palette_, fonts_, 27.0f));
                auto auth = styled_input_desc(etch::id("prismt_src_auth"), sd.authorization, sizeof(sd.authorization),
                    tr(lang, "Authorization 请求头（可选）", "Authorization header (optional)"), palette_, fonts_, 27.0f);
                auth.password = true;
                etch::text_input(auth);
                etch::begin_box({.axis = etch::Axis::Row, .gap = 4.0f, .wrap = true});
                for (size_t i = 0; i < kFormatProfiles.size(); ++i) {
                    if (compact_chip(etch::id_index(etch::id("prismt_src_profile"), static_cast<uint32_t>(i)),
                                     str_sv(tr_format_profile(lang, kFormatProfiles[i])), etch::kInvalidIcon,
                                     sd.bookmark_profile == static_cast<int>(i), palette_.primary, palette_, fonts_)) {
                        sd.bookmark_profile = static_cast<int>(i);
                    }
                }
                etch::end_box();
                if (button(etch::id("prismt_src_save"), tr(lang, "保存并打开", "Save and open"), icons_.check, ComicBtnStyle::Secondary,
                           !sd.bookmark_name[0] || sd.save_request)) {
                    ComicSource source;
                    source.name = sd.bookmark_name;
                    source.base_url = sd.link;
                    source.kind = "direct_urls";
                    source.default_profile = kFormatProfiles[static_cast<size_t>(sd.bookmark_profile)];
                    if (sd.authorization[0]) source.headers["Authorization"] = sd.authorization;
                    sd.save_request = bridge_.create_source(source);
                }
            }
        }
        zed_section_header(tr(lang, "公开漫画", "Public comics"), {}, palette_, fonts_, palette_.cyan);
        if (row(etch::id("prismt_src_xkcd"), "xkcd", tr_cstr(lang, "官方目录 · 最新话在前", "Official archive · newest first"))) {
            open_link("https://xkcd.com/archive/", "xkcd");
        }
        if (row(etch::id("prismt_src_ndl"), tr_cstr(lang, "水野年方 · 小说插画", "Mizuno Toshikata illustrations"),
                tr_cstr(lang, "日本国立国会图书馆", "National Diet Library, Japan"))) {
            open_link("https://dl.ndl.go.jp/pid/851716", tr_cstr(lang, "水野年方 · 小说插画", "Mizuno Toshikata illustrations"));
        }
        if (!state_.sources.empty()) zed_section_header(tr(lang, "已保存图源", "Saved sources"), {}, palette_, fonts_, palette_.primary);
        for (const auto& source : state_.sources) {
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.0f, .align_y = etch::AlignY::Center});
            if (row(etch::id_index(etch::id("prismt_src_saved"), static_cast<uint32_t>(source.id)), source.name, source.base_url)) {
                SourceView view;
                view.label = source.name;
                view.source_id = source.id;
                view.profile = source.default_profile.empty() ? "auto" : source.default_profile;
                view.request = JsonValue::object();
                next = std::move(view);
            }
            if (mini_icon_btn(etch::id_index(etch::id("prismt_src_del"), static_cast<uint32_t>(source.id)),
                              icons_.trash, palette_.danger, palette_, tr_cstr(lang, "删除已存图源", "Delete saved source"))) {
                bridge_.delete_source(source.id);
            }
            etch::end_box();
        }
    } else {
        const std::string parent = sd.path.size() == 1 ? tr_cstr(lang, "在线源", "Sources") : sd.path[sd.path.size()-2].label;
        if (button(etch::id("prismt_src_back"), to_etch_str(tr_cstr(lang, "返回 ", "Back to ") + parent),
                   icons_.arrow_left, ComicBtnStyle::Secondary)) {
            sd.path.pop_back();
            sd.probe_request = 0;
            sd.error.clear();
            sd.visible_pages = 8;
            sync_source_titles_();
            etch::end_box();
            return;
        }
        SourceView& view = sd.path.back();
        const auto& r = view.result;
        etch::text(to_etch_str(view.label), {.color = palette_.ink, .font_size_px = 14.0f, .font_id = fonts_.bold, .wrap = true});
        if (sd.probe_request) {
            note(tr(lang, "正在读取图源…", "Loading source…"), palette_.ink_secondary);
        } else if (r.kind == SourceBrowseKind::Unknown && !sd.error.empty() && view.request.is_object()) {
            if (button(etch::id("prismt_src_retry"), tr(lang, "重试", "Retry"), icons_.refresh, ComicBtnStyle::Secondary)) {
                sd.error.clear();
                sd.probe_request = bridge_.probe_source(view.request);
            }
        } else if (r.kind == SourceBrowseKind::Pages || r.kind == SourceBrowseKind::Archive) {
            note(to_etch_str(r.kind == SourceBrowseKind::Pages
                ? std::to_string(r.pages.size()) + tr_cstr(lang, " 页 · 原始阅读顺序", " pages in reading order")
                : tr_cstr(lang, "CBZ / ZIP · 导入时读取页数", "CBZ / ZIP · page count available on import")), palette_.ink_secondary);
            if (!r.pages.empty()) {
                InlayImageResult thumb = {};
                if (!view.preview_key.empty() && inlay_panels_.resolve_thumb(view.preview_key, &thumb) && thumb.texture) {
                    etch::image({.texture = thumb.texture, .width = etch::Sizing::grow(), .height = etch::Sizing::fixed(160.0f),
                                 .fit = etch::ImageFit::Contain, .source_size = {thumb.width_px, thumb.height_px}});
                } else {
                    const bool loading = view.preview_request || (!view.preview_key.empty() &&
                        inlay_panels_.thumb_status(view.preview_key) == INLAY_IMAGE_STATUS_LOADING);
                    if (button(etch::id("prismt_src_preview"), loading ? tr(lang, "正在读取首页…", "Loading first page…") :
                               tr(lang, "预览首页", "Preview first page"), icons_.eye, ComicBtnStyle::Secondary, loading)) {
                        view.preview_error.clear();
                        view.preview_key.clear();
                        view.preview_request = bridge_.preview_source_page(view.source_id, r.pages.front());
                    }
                }
                if (!view.preview_error.empty()) note(to_etch_str(view.preview_error), palette_.danger);
            }
            note(tr(lang, "作品名", "Book title"), palette_.ink_secondary);
            etch::text_input(styled_input_desc(etch::id("prismt_src_work"), sd.work_title, sizeof(sd.work_title), {}, palette_, fonts_, 27));
            note(tr(lang, "章节名", "Chapter title"), palette_.ink_secondary);
            etch::text_input(styled_input_desc(etch::id("prismt_src_chapter"), sd.chapter_title, sizeof(sd.chapter_title), {}, palette_, fonts_, 27));
            const bool usable = (r.kind == SourceBrowseKind::Pages && !r.pages.empty()) || !r.archive_url.empty();
            const bool blocked = !usable || !state_.health.engine_connected || !sd.work_title[0] || !sd.chapter_title[0] || sd.job_request;
            if (!state_.health.engine_connected) {
                note(tr(lang, "本地算子尚未连接，导入需要先准备运行环境。", "Connect the local engine before importing."), palette_.ink_muted);
                if (button(etch::id("prismt_src_setup"), tr(lang, "运行环境设置", "Runtime setup"), icons_.sliders, ComicBtnStyle::Secondary)) {
                    open_modal(ActiveModal::Settings);
                    state_.settings_draft.active_tab = SettingsTab::Performance;
                }
                if (button(etch::id("prismt_src_refresh"), tr(lang, "刷新连接", "Refresh connection"), icons_.refresh, ComicBtnStyle::Secondary)) {
                    bridge_.refresh_bootstrap();
                }
            }
            if (button(etch::id("prismt_src_analyze"), tr(lang, "导入并分析", "Import and analyze"), icons_.download, ComicBtnStyle::Primary, blocked)) {
                start_source_import_(true);
            }
            if (state_.health.llm_configured) {
                if (button(etch::id("prismt_src_translate"), tr(lang, "导入并翻译", "Import and translate"), icons_.sparkles, ComicBtnStyle::Secondary, blocked)) {
                    start_source_import_(false);
                }
            } else {
                note(tr(lang, "配置翻译端点后可导入并翻译。", "Configure a translation endpoint to import and translate."), palette_.ink_muted);
            }
            if (sd.job_request) note(tr(lang, "正在创建导入任务…", "Starting import…"), palette_.ink_secondary);
            for (size_t i = 0; i < std::min(sd.visible_pages, r.pages.size()); ++i) {
                const auto& p = r.pages[i];
                note(to_etch_str(std::to_string(i+1) + ". " + (p.filename.empty() ? tr_cstr(lang, "图像", "Image") : p.filename)), palette_.ink_secondary);
            }
            if (sd.visible_pages < r.pages.size() && button(etch::id("prismt_src_more_pages"), tr(lang, "更多页", "More pages"), icons_.plus, ComicBtnStyle::Secondary)) {
                sd.visible_pages += 12;
            }
        } else {
            for (size_t i = 0; i < r.comics.size(); ++i) {
                const auto& comic = r.comics[i];
                if (!row(etch::id_index(etch::id("prismt_src_comic"), static_cast<uint32_t>(i)), comic.title,
                         tr_cstr(lang, "打开目录", "Open catalog"), !comic.chapters.empty() || !comic.url.empty() || comic.source_kind == "mangadex")) continue;
                auto child = view.child(comic.title);
                child.work_title = comic.title;
                if (child.profile == "auto" && !comic.format_profile.empty()) child.profile = comic.format_profile;
                if (!comic.chapters.empty()) {
                    child.result.kind = SourceBrowseKind::Chapters;
                    child.result.source_kind = comic.source_kind;
                    child.result.title = comic.title;
                    child.result.chapters = comic.chapters;
                } else {
                    child.request = JsonValue::object();
                    if (comic.source_kind == "mangadex") {
                        child.request.set("kind", "mangadex_chapters");
                        child.request.set("manga_id", comic.id);
                    } else {
                        child.request.set("kind", "opds");
                        child.request.set("url", comic.url);
                    }
                }
                next = std::move(child);
            }
            for (size_t i = 0; i < r.chapters.size(); ++i) {
                const auto& ch = r.chapters[i];
                std::string detail = ch.language;
                if (ch.page_count > 0) detail += (detail.empty() ? "" : " · ") + std::to_string(ch.page_count) + tr_cstr(lang, " 页", " pages");
                const bool can_open = ch.unavailable_reason.empty() && (!ch.pages.empty() || !ch.archive_url.empty() || !ch.url.empty() || (ch.source_kind=="mangadex" && !ch.id.empty()));
                if (!can_open) detail = ch.unavailable_reason.empty() ? tr_cstr(lang,"未提供可导入内容","No import available") : ch.unavailable_reason;
                if (!row(etch::id_index(etch::id("prismt_src_entry"), static_cast<uint32_t>(i)), ch.title, detail, can_open)) continue;
                auto child = view.child(ch.title);
                if (child.work_title.empty()) child.work_title = r.title;
                child.chapter_title = ch.title;
                if (!ch.pages.empty() || !ch.archive_url.empty()) {
                    child.result.kind = !ch.pages.empty() ? SourceBrowseKind::Pages : SourceBrowseKind::Archive;
                    child.result.source_kind = ch.source_kind;
                    child.result.pages = ch.pages;
                    child.result.archive_url = ch.archive_url;
                } else {
                    child.request = JsonValue::object();
                    child.request.set("kind", "direct");
                    child.request.set("url", ch.url.empty() ? "https://mangadex.org/chapter/"+ch.id : ch.url);
                }
                next = std::move(child);
            }
            if (r.chapters.empty() && r.comics.empty()) note(tr(lang, "没有可显示的作品或章节。", "No titles or chapters on this page."), palette_.ink_muted);
            if ((!r.next_url.empty() || r.next_offset > 0) && button(etch::id("prismt_src_next"), tr(lang, "下一页", "Next page"), icons_.arrow_right, ComicBtnStyle::Secondary)) {
                auto child = view.child(view.label);
                child.request = view.request;
                if (r.next_offset > 0) {
                    child.request.set("offset", r.next_offset);
                } else {
                    child.request = JsonValue::object();
                    child.request.set("kind","opds");
                    child.request.set("url",r.next_url);
                }
                next = std::move(child);
            }
        }
    }
    if (!sd.error.empty()) note(to_etch_str(sd.error), palette_.danger);
    etch::end_box();
    if (next) open_source_view_(std::move(*next));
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
                     state_.retranslate_request != 0, palette_.impact, palette_, fonts_, 24.0f,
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
                     state_.exports_in_flight != 0, palette_.primary, palette_, fonts_, 24.0f,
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

void StudioApp::render_setup_controls_(bool settings) {
    const auto lang = state_.ui_lang;
    const auto& ss = state_.setup_status;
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

        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 8.0f, .align_y = etch::AlignY::Center});
        if (ss.progress_known) {
            const double clamped_prog = std::clamp(ss.progress, 0.0, 1.0);
            char pct_buf[16] = {};
            std::snprintf(pct_buf, sizeof(pct_buf), "%d%%", static_cast<int>(std::lround(clamped_prog * 100.0)));
            etch::progress_bar({
                .id = (settings ? etch::id("prismt_set_setup_bar") : etch::id("prismt_wel_setup_bar")),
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
        } else {
            etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        }
        if (comic_button((settings ? etch::id("prismt_set_setup_cancel") : etch::id("prismt_wel_setup_cancel")), tr(lang, "取消", "Cancel"), icons_.close,
                         ComicBtnStyle::Danger, palette_, fonts_, nullptr, state_.viewport, ss.stage == "canceling", 26.0f)) {
            trigger_setup_cancel_();
        }
        etch::end_box();
    } else {
        int64_t saved = 0;
        for (const auto& model : ss.models) {
            if (!model.ready) saved += model.downloaded_bytes;
        }
        if (saved > 0) {
            char text[128];
            std::snprintf(text, sizeof(text), lang == UiLang::Zh ? "模型已缓存 %.1f MiB，可继续下载" : "%.1f MiB of model data saved. Resume to continue.", saved / 1048576.0);
            etch::text(etch::str_cstr(text), {.color = palette_.ink_secondary, .font_size_px = 11.5f, .font_id = fonts_.sans, .wrap = true});
        }
        const bool needs_uv = !ss.runtime_ready || (state_.setup_profile_idx != 0 && ss.active_profile != kSetupProfiles[state_.setup_profile_idx]);
        if (needs_uv && !ss.uv_available) {
            etch::text(tr(lang, "缺少 uv。请安装 uv 或使用包含 uv 的发行包。", "Install uv or use a release that bundles uv."), {.color = palette_.amber, .font_size_px = 11.5f, .font_id = fonts_.sans, .wrap = true});
        }
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6.0f, .align_y = etch::AlignY::Center, .wrap = true, .row_gap = 6.0f});
        for (size_t i = 0u; i < kSetupProfiles.size(); ++i) {
            const etch::Str plbl = (i == 0u) ? tr(lang, "自动", "Auto")
                                 : ((i == 1u) ? etch::str_lit("CUDA") : etch::str_lit("CPU"));
            if (compact_chip(etch::id_index((settings ? etch::id("prismt_set_setup_prof") : etch::id("prismt_wel_prof")), static_cast<uint32_t>(i)),
                             plbl, etch::kInvalidIcon, state_.setup_profile_idx == static_cast<int>(i),
                             palette_.primary, palette_, fonts_, 24.0f)) {
                state_.setup_profile_idx = static_cast<int>(i);
            }
        }
        if (compact_chip((settings ? etch::id("prismt_set_setup_mirror") : etch::id("prismt_wel_mirror")),
                         tr(lang, "国内镜像", "CN Mirror"), icons_.globe,
                         state_.setup_use_cn_mirror, palette_.primary, palette_, fonts_, 24.0f,
                         tr_cstr(lang,
                                 "启用国内镜像加速下载（清华 TUNA PyPI · 南京大学 PyTorch · HF-Mirror）",
                                 "Accelerate downloads via CN mirrors (TUNA PyPI · NJU PyTorch · HF-Mirror)"))) {
            state_.setup_use_cn_mirror = !state_.setup_use_cn_mirror;
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        if (comic_button((settings ? etch::id("prismt_set_setup_go") : etch::id("prismt_wel_setup_go")), (ss.stage == "failed" || ss.stage == "canceled" || saved > 0 ? tr(lang, "继续安装", "Resume setup") : tr(lang, "准备环境", "Set up runtime")), icons_.download,
                         ComicBtnStyle::Accent, palette_, fonts_, &fx_, state_.viewport, needs_uv && !ss.uv_available, 28.0f)) {
            trigger_setup_install_();
        }
        etch::end_box();
    }

    if (!ss.error.empty()) {
        const std::string error_text = ss.error_code.empty() ? ss.error : "[" + ss.error_code + "] " + ss.error;
        etch::text(to_etch_str(error_text), {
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

            render_setup_controls_(false);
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
                                       state_.unsaved_bubbles(state_.selected_page_id) == 0;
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
                             state_.writing_page(), 29.0f)) {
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
        bool unsaved = sel && state_.node_draft.dirty;
        if (!unsaved && !state_.bubble_drafts.empty()) {
            const auto it = state_.bubble_drafts.find(state_.draft_key(i));
            unsaved = it != state_.bubble_drafts.end() && it->second.dirty;
        }
        std::snprintf(lbl, sizeof(lbl), "#%d%s%s", display_reading_order(*state_.active_dom, i),
                      n.uncertainty.needs_review ? " !" : "", unsaved ? " *" : "");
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
            reasons_str += tr_review_reason(lang, node->uncertainty.reasons[r]);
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

    const int cur_chars = count_utf8_codepoints(state_.node_draft.target_text.data());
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

    auto& text_buffer = state_.node_draft.target_text;
    const size_t length = std::strlen(text_buffer.data());
    if (text_buffer.size() - length < 2048) text_buffer.resize(length + 4096);
    auto td = styled_input_desc(
        state_.node_draft.input_id(),
        text_buffer.data(),
        static_cast<uint32_t>(std::min<size_t>(text_buffer.size(), UINT32_MAX)),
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

    const auto unsaved = state_.unsaved_bubbles(state_.selected_page_id);
    if (unsaved) {
        const auto label = std::to_string(unsaved) + tr_cstr(lang, " 个气泡有未提交的修改", " bubbles with unsaved changes");
        etch::text(to_etch_str(label), {.color = palette_.ink_secondary, .font_size_px = 11.0f, .font_id = fonts_.sans});
    }
    const bool saving = state_.writing_page() && !unsaved;
    if (comic_button(etch::id("prismt_btn_commit_z1"),
                     saving ? tr(lang, "正在保存本页…", "Saving page…") : tr(lang, "提交本页修改", "Commit page edits"),
                     icons_.spark_vfx, ComicBtnStyle::Primary, palette_, fonts_, &fx_, state_.viewport,
                     saving, 34.0f, etch::str_lit("Ctrl+Enter"))) {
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
                     state_.writing_page(), 29.0f)) {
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
    etch::text(tr(lang, "页面质量", "Page quality"), {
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
    inlay_panels_.sync_quality_state(state_.active_dom ? &(*state_.active_dom) : nullptr, palette_, state_.ui_lang, state_.page_detail_request != 0);
    const auto chosen = inlay_panels_.render_quality_surface(ctx_, palette_, fonts_, sw, sh);
    if (chosen && state_.active_dom && chosen->page_id == std::to_string(state_.active_dom->summary.id) &&
        chosen->index >= 0 && static_cast<size_t>(chosen->index) < state_.active_dom->nodes.size()) {
        const auto& node = state_.active_dom->nodes[static_cast<size_t>(chosen->index)];
        if (node.id == chosen->node_id && node.uncertainty.needs_review) {
            select_node_(chosen->index);
            state_.right_tab = RightDockTab::Bubble;
            etch::request_redraw(ctx_);
        }
    }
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
    etch::text(tr(lang, "任务记录", "Job history"), {
        .color = palette_.ink,
        .font_size_px = 11.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.5f,
    });

    etch::box({.width = etch::Sizing::grow()});
    if (mini_icon_btn(etch::id("prismt_jobs_close"), icons_.close, palette_.ink, palette_, tr_cstr(lang, "关闭任务抽屉 (Ctrl+J)", "Close drawer (Ctrl+J)"))) {
        state_.jobs_drawer_open = false;
        canvas_.reset_fit();
    }
    etch::end_box();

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
    const JobSnapshot* active = state_.active_job ? &*state_.active_job : nullptr;
    const JobSnapshot* shown = active;
    if (!state_.inspected_job_id.empty() && (!active || active->id != state_.inspected_job_id)) {
        const auto it = std::find_if(state_.jobs.begin(), state_.jobs.end(), [&](const auto& job) {
            return job.id == state_.inspected_job_id;
        });
        if (it != state_.jobs.end()) shown = &*it;
        else {
            state_.inspected_job_id.clear();
            state_.job_unit_offset = 0;
            state_.job_detail_tab = JobDetailTab::Pages;
        }
    }
    if (!shown && !state_.jobs.empty()) shown = &state_.jobs.front();

    const auto text_line = [&](const std::string& str, etch::Color color, bool bold = false) {
        etch::text(to_etch_str(str), {.color = color, .font_size_px = 11.5f,
                                     .font_id = bold ? fonts_.bold : fonts_.sans, .wrap = true});
    };
    const auto job_row = [&](const JobSnapshot& job) {
        const uint32_t id = etch::id(job.id.c_str(), etch::id("prismt_job_history"));
        const bool selected = shown && job.id == shown->id;
        etch::begin_box({.id = id, .axis = etch::Axis::Col, .width = etch::Sizing::grow(),
            .padding = etch::Padding::xy(7, 5), .gap = 2, .background = selected ? palette_.subtle_tint : palette_.surface,
            .border_color = selected ? palette_.primary : palette_.border, .border_width = 1,
            .radius = etch::Corners::all(6), .focusable = true});
        const auto& title = job.work_title.empty() ? job.id : job.work_title;
        text_line(title, palette_.ink, true);
        const std::string status(tr_job_status(lang, job.status));
        text_line(job.chapter_title.empty() ? status : job.chapter_title + " · " + status,
                  job.status == "failed" ? palette_.danger : palette_.ink_muted);
        etch::end_box();
        etch::set_a11y_override({.element_id = id, .role = etch::A11yRole::Button,
                                .label = to_etch_str(title), .has_role = true, .has_label = true});
        if (etch::hovered(id)) etch::set_cursor(etch::Cursor::Hand);
        if (etch::clicked(id)) {
            state_.inspected_job_id = job.id;
            state_.job_detail_tab = job.status == "failed" ? JobDetailTab::Failures : JobDetailTab::Pages;
            state_.job_unit_offset = 0;
            shown = &job;
        }
    };
    if (active) job_row(*active);
    for (const auto& job : state_.jobs) if (!active || active->id != job.id) job_row(job);
    etch::end_box();

    etch::begin_box({.id = etch::id("prismt_job_details"), .axis = etch::Axis::Col, .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(), .padding = etch::Padding::xy(9, 5), .gap = 4, .clip_children = true});
    std::string cancel_id;
    if (!shown) {
        text_line(tr_cstr(lang, "暂无任务记录", "No job history"), palette_.ink_muted);
    } else {
        const auto& job = *shown;
        const bool running = job.status == "running" || job.status == "queued";
        const auto failures = std::count_if(job.units.begin(), job.units.end(), [](const auto& u) { return u.stage == "failed"; });
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 6,
                         .align_y = etch::AlignY::Center, .wrap = true});
        const auto tab = [&](uint32_t id, const std::string& label, JobDetailTab target) {
            if (compact_chip(id, to_etch_str(label), etch::kInvalidIcon, state_.job_detail_tab == target,
                             palette_.primary, palette_, fonts_, 22)) {
                state_.job_detail_tab = target;
                state_.job_unit_offset = 0;
            }
        };
        tab(etch::id("prismt_job_pages"), tr_cstr(lang, "页面", "Pages"), JobDetailTab::Pages);
        if (failures || state_.job_detail_tab == JobDetailTab::Failures)
            tab(etch::id("prismt_job_failures"), std::string(tr_cstr(lang, "失败 ", "Failed ")) + std::to_string(failures), JobDetailTab::Failures);
        tab(etch::id("prismt_job_logs"), tr_cstr(lang, "日志", "Log"), JobDetailTab::Log);
        if (running && comic_button(etch::id("prismt_job_cancel"),
                job.cancel_requested ? tr(lang, "正在取消…", "Canceling…") : tr(lang, "取消任务", "Cancel job"), icons_.square,
                ComicBtnStyle::Danger, palette_, fonts_, &fx_, state_.viewport, job.cancel_requested, 22)) cancel_id = job.id;
        etch::end_box();

        const uint32_t detail_id = etch::id_index(etch::id(job.id.c_str(), etch::id("prismt_job_body")),
                                                 static_cast<uint32_t>(state_.job_detail_tab));
        etch::begin_box({.id = detail_id, .axis = etch::Axis::Col, .width = etch::Sizing::grow(),
                         .height = etch::Sizing::grow(), .gap = 5, .clip_children = true, .scroll_y = true,
                         .stick_to_bottom = state_.job_detail_tab == JobDetailTab::Log && running});
        std::string progress = std::string(tr_job_status(lang, job.status)) + " · " + std::to_string(job.completed_units);
        if (job.total_units > 0) progress += "/" + std::to_string(job.total_units);
        progress += tr_cstr(lang, " 页完成", " pages completed");
        if (running && job.eta_ms > 0) progress += std::string(tr_cstr(lang, " · 预计剩余 ", " · ETA ")) +
                                                   std::to_string((job.eta_ms + 999) / 1000) + " s";
        text_line(progress, palette_.ink, true);
        if (running && (!job.current_stage.empty() || !job.current_file.empty())) {
            text_line(std::string(tr_stage(lang, job.current_stage)) + " " + job.current_file, palette_.ink_secondary);
        }
        if (!job.error.empty() || !job.error_code.empty())
            text_line((job.error_code.empty() ? "" : "[" + job.error_code + "] ") + job.error, palette_.danger);
        if (state_.job_detail_tab == JobDetailTab::Log) {
            if (job.logs.empty()) text_line(tr_cstr(lang, "还没有日志记录", "No log entries"), palette_.ink_muted);
            for (const auto& entry : job.logs) {
                std::string meta = entry.at;
                if (!entry.stage.empty()) meta += " · " + std::string(tr_stage(lang, entry.stage));
                if (!entry.filename.empty()) meta += " · " + entry.filename;
                text_line(meta, palette_.ink_muted);
                const auto color = (entry.level == "err" || entry.level == "error") ? palette_.danger :
                                   entry.level == "warn" ? palette_.amber : palette_.ink;
                text_line(entry.message, color);
            }
        } else {
            const bool only_failed = state_.job_detail_tab == JobDetailTab::Failures;
            const size_t count = only_failed ? static_cast<size_t>(failures) : job.units.size();
            constexpr size_t page_size = 16;
            auto& offset = state_.job_unit_offset;
            offset = count ? std::min(offset, ((count - 1) / page_size) * page_size) : 0;
            if (count > page_size) {
                etch::begin_box({.axis = etch::Axis::Row, .gap = 5, .align_y = etch::AlignY::Center, .wrap = true});
                if (comic_button(etch::id("prismt_job_prev"), tr(lang,"上一组","Previous"), etch::kInvalidIcon,
                                 ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, offset == 0, 22)) offset -= page_size;
                if (comic_button(etch::id("prismt_job_next"), tr(lang,"下一组","Next"), etch::kInvalidIcon,
                                 ComicBtnStyle::Secondary, palette_, fonts_, &fx_, state_.viewport, offset + page_size >= count, 22)) offset += page_size;
                text_line(std::to_string(offset+1) + "–" + std::to_string(std::min(offset + page_size, count)) +
                          " / " + std::to_string(count), palette_.ink_muted);
                etch::end_box();
            }
            if (!count) text_line(only_failed ? tr_cstr(lang, "没有记录到具体失败页", "No individual page failure recorded") :
                                  tr_cstr(lang, "还没有逐页记录", "No page entries yet"), palette_.ink_muted);
            size_t visible_index = 0;
            for (const auto& unit : job.units) {
                if (only_failed && unit.stage != "failed") continue;
                if (visible_index++ < offset) continue;
                if (visible_index > offset + page_size) break;
                text_line("#" + std::to_string(unit.index + 1) + "  " + unit.filename + " · " +
                          std::string(tr_stage(lang, unit.stage)), unit.stage == "failed" ? palette_.danger : palette_.ink);
                if (!unit.error_code.empty() || !unit.error.empty())
                    text_line((unit.error_code.empty() ? "" : "[" + unit.error_code + "] ") + unit.error, palette_.danger);
                if (unit.page_id > 0 && job.work_id > 0 &&
                    comic_button(etch::id_index(detail_id, static_cast<uint32_t>(unit.index)),
                        tr(lang,"打开书架页","Open page"), icons_.manga_page, ComicBtnStyle::Secondary,
                        palette_, fonts_, &fx_, state_.viewport, false, 22)) {
                    const bool refresh_list = job.work_id != state_.selected_work_id || state_.pages_review_only;
                    state_.pages_review_only = false;
                    if (refresh_list) select_work_(job.work_id, true);
                    state_.left_tab = LeftDockTab::Pages;
                    select_page_(unit.page_id);
                }
            }
        }
        etch::end_box();
    }
    etch::end_box(); // details
    etch::end_box(); // list and details
    etch::end_box(); // drawer
    if (!cancel_id.empty()) {
        if (!state_.demo_mode) bridge_.cancel_job(cancel_id);
        else {
            for (auto& job : state_.jobs) if (job.id == cancel_id) job.status = "canceled";
            if (active && active->id == cancel_id) state_.active_job.reset();
        }
    }
}

}
