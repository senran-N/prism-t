#include "studio_app.h"
#include "panel_controls.h"

#include <algorithm>
#include <cmath>

namespace prismt {
namespace {
using etch::Color;
using etch::Rect;
using etch::Vec2;
using panel_controls::with_alpha;

void fade(Rect rect, Color from, Color to, bool horizontal = false, float radius = 0) {
    etch::draw_rect({.rect = rect,
                     .fill = from,
                     .radius = etch::Corners::all(radius),
                     .gradient = {.kind = etch::GradientKind::Linear,
                                  .dir = horizontal ? Vec2{1, 0} : Vec2{0, 1},
                                  .stop_count = 2,
                                  .stops = {{from, 0}, {to, 1}}}});
}

// A neutral paper placeholder avoids inventing art for an unavailable cover.
void draw_volume(const Work& work, const InlayImageResult& cover, float width, float height,
                 const StudioFonts& fonts, bool dark) {
    const float depth = std::clamp(2.f + std::sqrt(float(std::max(0, work.page_count))) * .55f, 3.f, 8.f);
    const float w = width - depth, h = height - depth * .6f;
    const auto ink = Color::rgb_hex(0x241E29);
    const auto paper = Color::rgb_hex(0xFAF7EE);
    const auto white = Color::white();
    etch::draw_rect({.rect = {depth, height - h, w, h}, .fill = with_alpha(ink, 175), .radius = etch::Corners::all(2)});
    fade({depth - 1, 1, w, height - 2}, paper, Color::rgb_hex(0xCEC8BC), false, 2);
    for (float i = 1; i < depth - 1; i += 2)
        etch::draw_line({.from = {w + i, 2}, .to = {w + i, h}, .color = with_alpha(ink, 38), .thickness = .7f});
    const auto stock = dark ? Color::rgb_hex(0x3A3947) : Color::rgb_hex(0xEAE7DF);
    etch::draw_rect({.rect = {0, 0, w, h}, .fill = stock, .radius = etch::Corners::all(2)});
    if (cover.texture) {
        etch::draw_image({.texture = cover.texture, .rect = {0, 0, w, h}, .radius = 2,
                          .fit = etch::ImageFit::Cover, .source_size = {cover.width_px, cover.height_px}});
    } else {
        const auto title = std::string_view(work.title);
        const auto sep = title.find(" · ");
        const auto color = dark ? paper : ink;
        etch::draw_text({.text = str_sv(title.substr(0, sep)), .pos = {w * .14f, h * .18f}, .font_id = fonts.bold,
                         .size = w * .092f, .color = color, .max_width_px = w * .79f, .ellipsis = true});
        if (sep != title.npos)
            etch::draw_text({.text = str_sv(title.substr(sep + std::string_view(" · ").size())),
                             .pos = {w * .14f, h * .30f}, .font_id = fonts.sans, .size = w * .068f,
                             .color = with_alpha(color, 175), .max_width_px = w * .79f, .ellipsis = true});
    }
    // The hinge shades the actual art; there is no opaque strip across the cover.
    const float hinge = w * .046f;
    fade({0, 0, hinge * .45f, h}, with_alpha(ink, 112), with_alpha(white, 52), true);
    fade({hinge * .45f, 0, hinge * .55f, h}, with_alpha(white, 52), with_alpha(ink, 51), true);
    fade({hinge, 0, 3, h}, with_alpha(ink, 68), with_alpha(white, 0), true);
    etch::draw_rect({.rect = {0, 0, w, h}, .radius = etch::Corners::all(2),
                     .border_color = with_alpha(ink, 36), .border_width = 1});
}

std::string book_size(const Work& work, UiLang lang) {
    std::string label;
    if (work.chapter_count > 1)
        label = std::to_string(work.chapter_count) + tr_cstr(lang, " 话   ·   ", " chapters   ·   ");
    return label + std::to_string(work.page_count) + tr_cstr(lang, " 页", work.page_count == 1 ? " page" : " pages");
}
} // namespace

int StudioApp::shelf_position_(const Work &work) {
    auto [entry, inserted] = state_.reading.bookmarks.try_emplace(work.id, 0);
    if (inserted && !state_.headless_mode && !state_.demo_mode && work.cover_page_id > 0)
        entry->second = progress_.bookmark(library_key_(work.id, work.cover_page_id), work.page_count);
    return entry->second <= work.page_count ? entry->second : 0;
}

void StudioApp::edit_book_(int64_t work_id, int64_t page_id) {
    const bool refresh = state_.pages_review_only || work_id != state_.selected_work_id || state_.pages.empty();
    state_.pages_review_only = false;
    state_.left_tab = LeftDockTab::Pages;
    state_.right_tab = RightDockTab::Bubble;
    state_.right_dock_open = true;
    if (refresh) select_work_(work_id, true);
    switch_page_(StudioPage::Translate);
    if (page_id > 0 && page_id != state_.selected_page_id) select_page_(page_id);
    set_view_mode(StageViewMode::Final, false);
}

void StudioApp::render_shelf_rows_() {
    const auto& p = palette_;
    auto& hub = state_.reading;
    const auto lang = state_.ui_lang;
    const auto list_id = etch::id("reading_books");
    const float available = etch::element_bounds(list_id).w;
    const float width = std::max(180.f, (available > 0 ? available : state_.viewport.x - 60) - 16);
    const bool single = state_.works.size() == 1 && width >= 640;
    const int columns = single ? 1 : std::max(1, int(width / 218));
    const float slot = std::floor(width / columns);
    const float book_w = single ? std::clamp(std::min(width * .32f, (state_.viewport.y - 260) * .70f), 180.f, 318.f)
                                : std::floor(std::clamp(slot - 42, 130.f, state_.viewport.y < 700 ? 178.f : 206.f));
    const float book_h = std::round(book_w * 1.414f);
    const float full_height = book_h + (single ? 48 : 94);
    auto rows = etch::begin_virtual_list({.id = list_id,
                                          .item_count = uint32_t((state_.works.size() + columns - 1) / columns),
                                          .item_height_px = full_height, .row_gap_px = 16, .overscan_rows = 1,
                                          .width = etch::Sizing::grow(), .height = etch::Sizing::grow()});
    for (uint32_t row = rows.first_index; row < rows.end_index; ++row) {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(full_height),
                         .align_x = single ? etch::AlignX::Center : etch::AlignX::Left});
        for (int col = 0; col < columns; ++col) {
            const size_t index = size_t(row) * columns + col;
            if (index >= state_.works.size()) break;
            const auto& work = state_.works[index];
            const int page = shelf_position_(work);
            const bool opening = hub.shelf_request && hub.opening_work == work.id;
            const auto id = etch::id_index(etch::id("shelf_work"), uint32_t(work.id));
            const bool hot = etch::hovered(id) || etch::focused(id);
            const float lift = state_.reduced_motion ? 0.f : etch::spring(etch::id_index(id, 1), hot ? 4.f : 0.f);
            const auto cover = state_.demo_mode ? InlayImageResult{} : resolve_cover_(work.cover_page_id, 0, {});
            float face_w = book_w;
            if (cover.texture && cover.height_px > 0 && cover.width_px > 0)
                face_w = std::clamp(book_h * cover.width_px / cover.height_px + 3, book_w * .78f, book_w * 1.08f);
            const float span = single ? std::min(width, face_w + 428.f) : slot;
            etch::begin_box({.axis = single ? etch::Axis::Row : etch::Axis::Col,
                             .width = etch::Sizing::fixed(span), .height = etch::Sizing::fixed(full_height),
                             .gap = single ? std::min(68.f, width * .06f) : 0.f,
                             .align_x = etch::AlignX::Center, .align_y = etch::AlignY::Center});
            etch::begin_box({.id = id, .axis = etch::Axis::Col,
                             .width = etch::Sizing::fixed(single ? face_w : slot),
                             .height = etch::Sizing::fixed(single ? full_height : book_h + 33),
                             .align_x = etch::AlignX::Center, .focusable = true});
            bool clicked = etch::button_behavior(id, str_sv(work.title));
            if (hot) etch::set_cursor(etch::Cursor::Hand);
            etch::box({.height = etch::Sizing::fixed((single ? 24.f : 16.f) - lift)});
            etch::begin_box({.width = etch::Sizing::fixed(face_w), .height = etch::Sizing::fixed(book_h),
                             .border_color = p.impact, .border_width = etch::focused(id) ? 2.f : 0.f,
                             .radius = etch::Corners::all(3), .border_align = etch::BorderAlign::Outside,
                             .shadows = {{.offset = {3, 7 + lift}, .blur_px = 15 + lift, .color = Color::rgba8(28, 25, 49, 43)},
                                         {.offset = {1, 2}, .blur_px = 4, .color = Color::rgba8(28, 25, 49, 51)}},
                             .shadow_count = 2});
            draw_volume(work, cover, face_w, book_h, fonts_, p.dark);
            etch::end_box();
            etch::end_box();
            etch::set_tooltip(id, str_sv(work.title));
            const auto action = opening ? tr(lang, "正在打开…", "Opening…") : page
                ? tr(lang, "继续阅读", "Resume") : tr(lang, "开始阅读", "Read");
            const auto edit_id = etch::id_index(etch::id("shelf_edit"), uint32_t(work.id));
            etch::begin_box({.axis = etch::Axis::Col,
                             .width = single ? etch::Sizing::grow() : etch::Sizing::fixed(book_w),
                             .height = single ? etch::Sizing::fit() : etch::Sizing::fixed(61),
                             .gap = single ? 16.f : 5.f, .shrink_width = true});
            etch::text(str_sv(work.title), {.color = hot ? p.primary : p.ink, .font_size_px = single ? 30.f : 16.f,
                        .font_id = fonts_.bold, .wrap = single, .ellipsis = true, .max_lines = static_cast<uint16_t>(single ? 2 : 1)});
            auto meta = book_size(work, lang);
            if (page && page < work.page_count)
                meta = std::to_string(page) + " / " + std::to_string(work.page_count) + tr_cstr(lang, " 页", " pages");
            else if (page) meta += tr_cstr(lang, "   ·   已读完", "   ·   Finished");
            if (single && work.review_count > 0)
                meta += "   ·   " + std::to_string(work.review_count) + tr_cstr(lang, " 页待审", " to review");
            etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 5.f, .align_y = etch::AlignY::Center});
            etch::text(str_sv(meta), {.color = p.ink_secondary, .font_size_px = single ? 15.f : 12.5f, .font_id = fonts_.sans});
            if (!single && work.review_count > 0) {
                char rev_buf[24] = {};
                if (lang == UiLang::Zh) {
                    std::snprintf(rev_buf, sizeof(rev_buf), "%d 待审", work.review_count);
                } else {
                    std::snprintf(rev_buf, sizeof(rev_buf), "%d rev", work.review_count);
                }
                comic_badge(etch::str_cstr(rev_buf),
                            with_alpha(p.amber, p.dark ? 44u : 24u),
                            p.amber, with_alpha(p.amber, 130u), fonts_);
            }
            bool edit = false;
            if (!single) {
                etch::box({.width = etch::Sizing::grow()});
                edit = comic_button(edit_id, {}, icons_.edit, ComicBtnStyle::Ghost, p, fonts_, nullptr, {}, false, 23.f);
                etch::set_tooltip(edit_id, tr(lang, "编辑译文", "Edit translation"));
            }
            etch::end_box();
            if (page > 0 && page < work.page_count) {
                etch::begin_box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(3), .background = p.border});
                etch::box({.width = etch::Sizing::percent(float(page) / work.page_count),
                           .height = etch::Sizing::grow(), .background = p.primary});
                etch::end_box();
            }
            if (single) {
                etch::box({.height = etch::Sizing::fixed(4)});
                etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 14, .wrap = true, .row_gap = 10});
                if (comic_button(etch::id("shelf_read"), action, icons_.manga_page, ComicBtnStyle::Primary,
                                 p, fonts_, nullptr, {}, opening, 38.f)) clicked = true;
                edit = comic_button(edit_id, tr(lang, "编辑译文", "Edit translation"), icons_.edit, ComicBtnStyle::Ghost,
                                    p, fonts_, nullptr, {}, false, 38.f);
                etch::end_box();
            }
            etch::end_box();
            etch::end_box();
            if (clicked) read_work_(work);
            if (edit) edit_book_(work.id, work.cover_page_id);
            if (!single) etch::set_a11y_override({.element_id = edit_id, .label = tr(lang, "编辑译文", "Edit translation"), .has_label = true});
        }
        etch::end_box();
    }
    etch::end_virtual_list();
}
} // namespace prismt
