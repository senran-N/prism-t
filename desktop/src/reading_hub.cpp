#include "studio_app.h"
#include "panel_controls.h"
#include <SDL3/SDL.h>
#include <cmath>

namespace prismt {
using namespace panel_controls;
namespace {
std::string source_key(const ComicSource& source) {
    return "saved_" + std::to_string(source.id);
}

bool activate(uint32_t id, etch::Str label) {
    if (etch::hovered(id))
        etch::set_cursor(etch::Cursor::Hand);
    etch::emit_a11y_node(id, etch::A11yRole::Button, label, {}, etch::A11yState_None,
                         etch::a11y_action_bit(etch::A11yAction::Press) |
                             etch::a11y_action_bit(etch::A11yAction::Focus));
    return etch::clicked(id) || etch::take_a11y_action(id, etch::A11yAction::Press) ||
           (etch::focused(id) && (etch::consume_key_pressed(SDLK_RETURN) || etch::consume_key_pressed(SDLK_SPACE)));
}

void line(etch::Str text, etch::Color color, float size, uint16_t font) {
    etch::text(text, {.color = color, .font_size_px = size, .font_id = font, .wrap = false, .ellipsis = true});
}
void spacer() {
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1)});
}

void begin_card(uint32_t id, float height, const MangaPalette& p) {
    const bool hover = etch::hovered(id);
    etch::BoxDesc card{};
    card.id = id;
    card.axis = etch::Axis::Row;
    card.width = etch::Sizing::grow();
    card.height = etch::Sizing::fixed(height);
    card.padding = etch::Padding::all(12);
    card.gap = 16;
    card.align_y = etch::AlignY::Center;
    card.background = hover ? p.subtle_tint : p.surface;
    card.border_color = etch::focused(id) ? p.impact : hover ? p.primary : p.border;
    card.border_width = hover || etch::focused(id) ? 1.25f : 1.0f;
    card.radius = etch::Corners::all(12);
    card.focusable = true;
    card.shrink_width = true;
    card.continuous_corners = true;
    if (hover)
        apply_studio_elevation(card, p, .75f);
    etch::begin_box(card);
}
} // namespace

std::string StudioApp::library_key_(int64_t id, int64_t first_page) const {
    return state_.server_url + "/library/" + std::to_string(id) + "/" + std::to_string(first_page);
}

void StudioApp::switch_page_(StudioPage next) {
    if (state_.page == next)
        return;
    if (next == StudioPage::Read) {
        state_.stage_active_bubble();
        state_.vision.fill_remaining = false;
    }
    state_.page = next;
    if (next == StudioPage::Translate && !state_.selected_work_id && !state_.works.empty() &&
        state_.previewing_job_id.empty())
        select_work_(state_.works.front().id, true);
    state_.reading.shelf_request = 0;
    reader_chapter_request_ = 0;
    book_request_ = 0;
    etch::request_redraw(ctx_);
}

void StudioApp::source_back_() {
    auto& sd = state_.source_draft;
    if (sd.path.empty())
        return;
    sd.path.pop_back();
    sd.probe_request = reader_chapter_request_ = book_request_ = 0;
    sd.error.clear();
    sd.visible_pages = 8;
    sync_source_titles_();
}

void StudioApp::read_work_(const Work& work) {
    auto& hub = state_.reading;
    if (hub.shelf_request && hub.opening_work == work.id) return;
    hub.opening_work = work.id;
    hub.shelf_title = work.title;
    if (state_.demo_mode ||
        (state_.selected_work_id == work.id && !state_.pages_review_only && !state_.pages.empty())) {
        hub.shelf_request = 0;
        enter_book_(work.id, work.title, state_.pages, true);
    } else
        hub.shelf_request = bridge_.fetch_pages(work.id, false, true);
}

void StudioApp::enter_book_(int64_t work_id, const std::string& title, const std::vector<PageSummary>& pages,
                            bool resume) {
    if (pages.empty() || reader_.active || state_.active_modal != ActiveModal::None)
        return;
    auto& rd = reader_;
    rd = ReaderState{};
    rd.title = title;
    rd.work_id = work_id;
    for (const auto& page : pages) {
        if (!resume && page.id == state_.selected_page_id)
            rd.index = rd.count();
        rd.pages.push_back({page.id, {}, page.chapter_title});
    }
    const auto& profile = pages[rd.index].format_profile;
    rd.auto_layout = profile != "webtoon_vertical";
    rd.mode = profile == "webtoon_vertical" ? ReaderMode::Strip : ReaderMode::Single;
    rd.rtl = profile == "manga_rtl";
    rd.raw = !resume && state_.view_mode == StageViewMode::Raw;
    if (!state_.headless_mode && !state_.demo_mode && (resume || !state_.pages_review_only)) {
        const int selected = rd.index;
        const auto it =
            std::find_if(state_.works.begin(), state_.works.end(), [&](const Work& w) { return w.id == work_id; });
        progress_.resume(rd,
            library_key_(work_id,
                        it != state_.works.end() && it->cover_page_id ? it->cover_page_id : pages.front().id));
        if (!resume) rd.raw = state_.view_mode == StageViewMode::Raw;
        if (!resume && state_.selected_page_id && selected != rd.index) {
            rd.index = selected;
            rd.offset = 0;
        }
    }
    state_.stage_active_bubble();
    rd.active = true;
    etch::request_redraw(ctx_);
}

void StudioApp::stop_search_() {
    bridge_.cancel_search();
    for (auto& g : state_.reading.groups)
        if (g.request) {
            g.request = 0;
            g.error = tr_cstr(state_.ui_lang, "已停止", "Stopped");
        }
}

void StudioApp::start_search_() {
    auto& hub = state_.reading;
    auto& sd = state_.source_draft;
    std::string query = sd.query;
    const auto first = query.find_first_not_of(" \r\n\t");
    if (first == std::string::npos)
        return;
    query = query.substr(first, query.find_last_not_of(" \r\n\t") - first + 1);
    stop_search_();
    std::erase_if(hub.covers, [](const auto& row) { return !row.second; });
    hub.header_rows.clear();
    hub.query = query;
    hub.groups.clear();
    hub.filter.clear();
    ++hub.generation;
    hub.tab = ReadingTab::Search;
    hub.shelf_request = 0;
    sd.show_bookmark = false;
    std::fill(std::begin(sd.authorization), std::end(sd.authorization), 0);
    sd.path.clear();
    sd.error.clear();
    sd.probe_request = reader_chapter_request_ = book_request_ = 0;
    if (state_.demo_mode || !state_.daemon_online)
        return;
    for (const auto& src : state_.sources) {
        if (src.id <= 0 || hub.disabled_sources.contains(source_key(src)))
            continue;
        auto& group = hub.groups.emplace_back();
        group.key = source_key(src);
        auto& view = group.view;
        view.source_id = src.id;
        view.label = src.name;
        view.profile = src.default_profile.empty() ? "auto" : src.default_profile;
        view.request = JsonValue::object(
            {{"source_id", src.id}, {"query", query}, {"action", "search"}, {"language", sd.language}});

        group.request = bridge_.search_source(view.request);
    }
}

InlayImageResult StudioApp::resolve_cover_(int64_t page, int64_t source, const std::string& url) {
    auto& hub = state_.reading;
    const auto key =
        state_.server_url + "/shelf/" + std::to_string(page) + "/" + std::to_string(source) + "/" + url;
    InlayImageResult cover{};
    if (state_.demo_mode && page > 0) {
        const auto tex = canvas_.reader_texture(false);
        cover.texture = tex.texture;
        cover.width_px = float(tex.width);
        cover.height_px = float(tex.height);
    } else if ((page > 0 || !url.empty()) && !inlay_panels_.resolve_thumb(key, &cover) &&
               inlay_panels_.thumb_status(key) == INLAY_IMAGE_STATUS_IDLE && !hub.covers.contains(key)) {
        if (auto request = bridge_.load_cover(key, page, source, url))
            hub.covers.emplace(key, request);
    }
    return cover;
}

void StudioApp::render_cover_(int64_t page, int64_t source, const std::string& url, float width, float height,
                              size_t index) {
    const auto& p = palette_;
    const auto cover = resolve_cover_(page, source, url);
    const auto tint = index % 3 == 0 ? p.primary : index % 3 == 1 ? p.impact : p.cyan;
    etch::begin_box({.axis = etch::Axis::Col,
                     .width = etch::Sizing::fixed(width),
                     .height = etch::Sizing::fixed(height),
                     .align_x = etch::AlignX::Center,
                     .align_y = etch::AlignY::Center,
                     .background = with_alpha(tint, 26),
                     .border_color = p.border,
                     .border_width = 1,
                     .radius = etch::Corners::all(7),
                     .clip_children = true});
    if (cover.texture)
        etch::image({.texture = cover.texture,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::grow(),
                     .fit = etch::ImageFit::Cover,
                     .source_size = {cover.width_px, cover.height_px}});
    else
        etch::icon({.icon_id = icons_.manga_page, .size_px = width * .38f, .color = tint});
    etch::end_box();
}

void StudioApp::render_bookshelf_(std::span<const Work* const> matches) {
    const auto lang = state_.ui_lang;
    auto& hub = state_.reading;
    const auto& p = palette_;
    const bool search = hub.tab == ReadingTab::Search;
    const size_t total = search ? matches.size() : state_.works.size();
    if (total == 0) {
        if (search)
            return;
        etch::begin_box({.axis = etch::Axis::Col,
                         .width = etch::Sizing::grow(),
                         .height = etch::Sizing::grow(),
                         .gap = 16,
                         .align_x = etch::AlignX::Center,
                         .align_y = etch::AlignY::Center,
                         .background = p.surface,
                         .border_color = p.border,
                         .border_width = 1,
                         .radius = etch::Corners::all(16)});
        const bool failed = state_.library_refresh_failed || state_.daemon_launch_failed;
        const bool loading = !failed && !state_.library_loaded;
        etch::icon({.icon_id = failed ? icons_.alert_circle : loading ? icons_.clock : icons_.manga_page,
                    .size_px = 48, .color = failed ? p.danger : p.primary});
        if (failed) {
            line(tr(lang, "无法加载书架", "Could not load your library"), p.ink, 22, fonts_.bold);
            line(tr(lang, "检查服务地址和访问令牌，然后重试。", "Check the server address and access token, then retry."),
                 p.ink_secondary, 14, fonts_.sans);
            etch::begin_box({.axis = etch::Axis::Row, .gap = 12});
            if (comic_button(etch::id("shelf_retry"), tr(lang, "重试", "Retry"), icons_.refresh,
                             ComicBtnStyle::Primary, p, fonts_)) {
                state_.library_refresh_failed = false;
                if (!state_.daemon_online && is_local_server_url(state_.server_url)) launch_daemon_now_();
                else bridge_.refresh_bootstrap();
            }
            if (comic_button(etch::id("shelf_settings"), tr(lang, "连接设置", "Connection settings"), icons_.settings,
                             ComicBtnStyle::Secondary, p, fonts_)) {
                state_.settings_draft.active_tab = SettingsTab::Network;
                open_modal(ActiveModal::Settings);
            }
            etch::end_box();
        } else if (loading) {
            line(tr(lang, "正在加载书架…", "Loading library…"), p.ink, 18, fonts_.bold);
        } else {
            line(tr(lang, "从第一本漫画开始", "Start with a comic"), p.ink, 22, fonts_.bold);
            line(tr(lang, "拖入图片、文件夹、CBZ 或 ZIP，也可以添加图源。",
                    "Drop images, a folder, a CBZ or a ZIP here, or add a source."), p.ink_secondary, 14, fonts_.sans);
            if (comic_button(etch::id("empty_open"), tr(lang, "打开本地漫画", "Open local comic"), icons_.folder,
                             ComicBtnStyle::Primary, p, fonts_, &fx_, state_.viewport, !state_.daemon_online, 36))
                open_modal(ActiveModal::ImportTranslate);
        }
        etch::end_box();
        return;
    }
    constexpr int cols = 2;
    if (state_.library_refresh_failed)
        line(tr(lang, "刷新失败，仍显示上次加载的书架。", "Refresh failed. Showing the last loaded library."),
             p.danger, 13, fonts_.sans);
    if (!search && !hub.compact_list) {
        render_shelf_rows_();
        return;
    }
    const auto count = uint32_t((total + cols - 1) / cols);
    const float height = search ? 112.f : 162.f;
    auto slice = etch::begin_virtual_list({.id = search ? etch::id("reading_matches") : etch::id("reading_list"),
                                           .item_count = count,
                                           .item_height_px = height,
                                           .row_gap_px = 16,
                                           .width = etch::Sizing::grow(),
                                           .height = etch::Sizing::grow(),
                                           .padding = etch::Padding::all(4)});
    for (uint32_t row = slice.first_index; row < slice.end_index; ++row) {
        etch::begin_box({.axis = etch::Axis::Row,
                         .width = etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(height),
                         .gap = 18});
        for (int col = 0; col < cols; ++col) {
            const auto i = size_t(row) * cols + col;
            if (i >= total) {
                spacer();
                continue;
            }
            const auto& work = search ? *matches[i] : state_.works[i];
            auto id = etch::id_index(etch::id("shelf_work"), uint32_t(work.id));
            begin_card(id, height, p);
            render_cover_(work.cover_page_id, 0, {}, (height - 24) * .70f, height - 24, i);
            etch::begin_box({.axis = etch::Axis::Col,
                             .width = etch::Sizing::grow(),
                             .height = etch::Sizing::grow(),
                             .padding = etch::Padding::xy(0, 5),
                             .gap = 9,
                             .shrink_width = true});
            if (!search)
                comic_badge(str_sv(tr_format_profile(lang, work.format_profile)), p.chrome, p.primary, p.border,
                            fonts_);
            etch::text(str_sv(work.title), {.color = p.ink,
                                            .font_size_px = search ? 15.f : 18.f,
                                            .font_id = fonts_.bold,
                                            .wrap = true,
                                            .ellipsis = true,
                                            .max_lines = 2});
            const auto meta = std::to_string(work.chapter_count) + tr_cstr(lang, " 话   /   ", " ch.   /   ") +
                              std::to_string(work.page_count) + tr_cstr(lang, " 页", " pages");
            line(str_sv(meta), p.ink_secondary, 12, fonts_.mono);
            if (!search) {
                etch::box({.height = etch::Sizing::grow()});
                etch::begin_box({.axis = etch::Axis::Row, .gap = 6, .align_y = etch::AlignY::Center});
                etch::icon({.icon_id = icons_.play, .size_px = 14, .color = p.primary});
                const int position = shelf_position_(work);
                const auto action = hub.shelf_request && hub.opening_work == work.id
                                        ? std::string(tr_cstr(lang, "正在打开…", "Opening…"))
                                    : position > 0
                                        ? tr_cstr(lang, "继续阅读 · ", "Resume · ") + std::to_string(position) +
                                              " / " + std::to_string(work.page_count)
                                        : tr_cstr(lang, "开始阅读", "Read");
                line(str_sv(action), p.primary, 14, fonts_.bold);
                etch::end_box();
            }
            etch::end_box();
            etch::end_box();
            if (activate(id, str_sv(work.title)))
                read_work_(work);
        }
        etch::end_box();
    }
    etch::end_virtual_list();
}
void StudioApp::render_reading_hub_() {
    auto& hub = state_.reading;
    auto& sd = state_.source_draft;
    const auto lang = state_.ui_lang;
    const auto& p = palette_;
    const auto choose = [&](ReadingTab tab) {
        hub.tab = tab;
        hub.shelf_request = 0;
        sd.path.clear();
        sd.probe_request = reader_chapter_request_ = book_request_ = 0;
        sd.error.clear();
        std::fill(std::begin(sd.authorization), std::end(sd.authorization), 0);
        sd.show_bookmark = false;
        if (tab == ReadingTab::Search)
            hub.focus_search = true;
        etch::request_redraw(ctx_);
    };
    etch::begin_box({.id = etch::id("reading_hub"),
                     .axis = etch::Axis::Col,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::grow(),
                     .background = hub.tab == ReadingTab::Shelf ? p.surface : p.canvas,
                     .clip_children = true});
    etch::begin_box({.axis = etch::Axis::Row,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::fixed(56),
                     .padding = etch::Padding::xy(26, 0),
                     .gap = 14,
                     .align_y = etch::AlignY::Center,
                     .background = p.surface,
                     .border_color = p.border,
                     .border_sides = {0, 0, 0, 1}});
    const uint32_t tabs[] = {etch::id("read_shelf"), etch::id("prismt_src_search"), etch::id("prismt_src_links")};
    uint32_t selected = tabs[int(hub.tab)];
    if (etch::begin_tab_bar({.id = etch::id("reading_tabs"),
                             .active_tab = &selected,
                             .width = etch::Sizing::fit(),
                             .height_px = 38,
                             .font_size_px = 14,
                             .background = p.surface,
                             .active_bg = p.surface,
                             .hover_bg = p.chrome,
                             .accent = p.primary,
                             .text_color = p.ink_secondary,
                             .active_text_color = p.primary})) {
        auto shelf =
            etch::tab_item({.id = tabs[0], .label = tr(lang, "书架", "Shelf"), .icon_id = icons_.manga_page});
        auto search =
            etch::tab_item({.id = tabs[1], .label = tr(lang, "多源搜索", "Search"), .icon_id = icons_.search});
        auto sources =
            etch::tab_item({.id = tabs[2], .label = tr(lang, "图源管理", "Sources"), .icon_id = icons_.globe});
        etch::end_tab_bar();
        if (selected != tabs[int(hub.tab)] || shelf.clicked || search.clicked || sources.clicked)
            choose(selected == tabs[0]   ? ReadingTab::Shelf
                   : selected == tabs[1] ? ReadingTab::Search
                                         : ReadingTab::Sources);
    }
    spacer();
    etch::begin_box({.width = etch::Sizing::fixed(std::clamp(state_.viewport.x - 612.f, 150.f, 390.f))});
    auto field = styled_input_desc(etch::id("reading_query"), sd.query, sizeof(sd.query),
                                   state_.sources.empty()
                                       ? tr(lang, "搜索我的书架…", "Search my library…")
                                       : tr(lang, "搜索书架与已选图源…", "Search library and selected sources…"),
                                   p, fonts_, 38);
    field.submit_on_enter = true;
    field.leading_icon_id = icons_.search;
    field.clear_button = true;
    field.font_size_px = 14;
    field.radius = etch::Corners::all(14);
    field.background = p.canvas;
    if (hub.focus_search) {
        etch::request_focus(field.id);
        hub.focus_search = false;
    }
    auto edit = etch::text_input(field);
    etch::end_box();
    if (edit.changed && !sd.query[0] && hub.tab == ReadingTab::Search && sd.path.empty()) {
        stop_search_();
        hub.query.clear();
        hub.filter.clear();
        hub.groups.clear();
        hub.shelf_request = 0;
        ++hub.generation;
    }
    const bool searchable = std::string_view(sd.query).find_first_not_of(" \t\r\n") != std::string_view::npos;
    if ((comic_button(etch::id("reading_search_go"), tr(lang, "搜索", "Search"), icons_.search,
                      ComicBtnStyle::Ghost, p, fonts_, nullptr, state_.viewport, !searchable, 36) ||
         edit.submitted) &&
        searchable)
        start_search_();
    if (comic_button(etch::id("reading_local"), tr(lang, "打开本地", "Open files"), icons_.folder,
                     ComicBtnStyle::Secondary, p, fonts_, nullptr, state_.viewport,
                     state_.demo_mode || !state_.daemon_online, 36))
        open_modal(ActiveModal::ImportTranslate);
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Col,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::grow(),
                     .padding = etch::Padding::xy(30, 20),
                     .gap = 18,
                     .clip_children = true});
    if (!sd.path.empty())
        render_source_library_();
    else if (hub.tab == ReadingTab::Search)
        render_search_results_();
    else {
        const bool shelf = hub.tab == ReadingTab::Shelf;
        etch::begin_box(
            {.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 12, .align_y = etch::AlignY::Center});
        line(shelf ? tr(lang, "我的书架", "My library") : tr(lang, "漫画图源", "Comic sources"), p.ink, 25,
             fonts_.bold);
        auto count = std::to_string(shelf ? state_.works.size() : state_.sources.size()) +
                     (shelf ? tr_cstr(lang, " 部作品", " titles") : tr_cstr(lang, " 个已保存", " saved"));
        if (!shelf || state_.library_loaded) line(str_sv(count), p.ink_secondary, 14, fonts_.sans);
        spacer();
        if (shelf && !state_.works.empty() &&
            comic_button(etch::id("shelf_layout"), hub.compact_list ? tr(lang, "书架视图", "Bookshelf") : tr(lang, "列表视图", "List"),
                         hub.compact_list ? icons_.layout_grid : icons_.file_text, ComicBtnStyle::Ghost, p, fonts_))
            hub.compact_list = !hub.compact_list;
        if (comic_button(etch::id("reading_refresh"), tr(lang, "刷新", "Refresh"), icons_.refresh,
                         ComicBtnStyle::Ghost, p, fonts_, nullptr, state_.viewport, state_.demo_mode)) {
            hub.covers.clear();
            bridge_.refresh_bootstrap();
        }
        etch::end_box();
        if (shelf)
            render_bookshelf_();
        else
            render_source_library_();
    }
    etch::end_box();
    etch::end_box();
}

void StudioApp::render_search_results_() {
    const auto lang = state_.ui_lang;
    const auto& p = palette_;
    auto& hub = state_.reading;
    auto& sd = state_.source_draft;
    const auto& sources = state_.sources;
    const auto button = [&](uint32_t id, etch::Str label, uint16_t icon,
                            ComicBtnStyle style = ComicBtnStyle::Ghost) {
        return comic_button(id, label, icon, style, p, fonts_, nullptr, state_.viewport, false, 30);
    };
    size_t waiting = 0, done = 0, found = 0;
    std::vector<const Work*> matches;
    for (const auto& work : state_.works)
        if (contains_case_insensitive(work.title, hub.query))
            matches.push_back(&work);
    const size_t local = matches.size();
    for (const auto& group : hub.groups) {
        waiting += group.request != 0;
        done += group.request == 0;
        found += group.size();
    }
    etch::begin_box(
        {.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .height = etch::Sizing::grow(), .gap = 24});
    etch::begin_box({.id = etch::id("reading_filters"),
                     .axis = etch::Axis::Col,
                     .width = etch::Sizing::fixed(242),
                     .height = etch::Sizing::grow(),
                     .padding = etch::Padding::all(16),
                     .gap = 14,
                     .background = p.surface,
                     .border_color = p.border,
                     .border_width = 1,
                     .radius = etch::Corners::all(12),
                     .clip_children = true,
                     .scroll_y = true});
    line(tr(lang, "搜索范围", "Search in"), p.ink, 17, fonts_.bold);
    if (sources.empty()) {
        line(tr(lang, "仅搜索本地书架", "Local library only"), p.primary, 14, fonts_.bold);
        etch::text(tr(lang, "添加自己的图源后，可以同时搜索多个目录。",
                      "Add your own sources to search multiple catalogs at once."),
                   {.color = p.ink_secondary, .font_size_px = 13, .font_id = fonts_.sans, .wrap = true});
    } else {
        etch::begin_box({.axis = etch::Axis::Row, .gap = 6});
        if (button(etch::id("search_all"), tr(lang, "全选", "All"), icons_.check))
            hub.disabled_sources.clear();
        if (button(etch::id("search_none"), tr(lang, "仅书架", "Local only"), icons_.folder))
            for (const auto& src : sources)
                hub.disabled_sources.insert(source_key(src));
        etch::end_box();
        for (const auto& src : sources) {
            bool enabled = !hub.disabled_sources.contains(source_key(src));
            if (etch::checkbox({.id = etch::id(source_key(src).c_str(), etch::id("search_source")),
                                .label = str_sv(src.name),
                                .checked = &enabled,
                                .box_size_px = 16,
                                .font_size_px = 13,
                                .accent = p.primary})) {
                if (enabled)
                    hub.disabled_sources.erase(source_key(src));
                else
                    hub.disabled_sources.insert(source_key(src));
            }
        }
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1), .background = p.border});
        line(tr(lang, "章节语言", "Chapter language"), p.ink, 13, fonts_.bold);
        etch::text_input(styled_input_desc(etch::id("prismt_src_language"), sd.language, sizeof(sd.language),
                                           tr(lang, "全部 · 例如 zh、ja、en", "Any · zh, ja, en"), p, fonts_, 32));
        etch::text(tr(lang, "点击搜索后，将书名发送给勾选的搜索服务。普通目录仅匹配当前目录页。",
                      "Search sends the title to selected providers. Static feeds match their current page."),
                   {.color = p.ink_muted, .font_size_px = 12, .font_id = fonts_.sans, .wrap = true});
    }
    if (button(etch::id("search_add"),
               sources.empty() ? tr(lang, "添加图源", "Add sources") : tr(lang, "管理图源", "Manage sources"),
               icons_.plus, ComicBtnStyle::Secondary))
        hub.tab = ReadingTab::Sources;
    etch::end_box();

    etch::begin_box({.axis = etch::Axis::Col,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::grow(),
                     .gap = 14,
                     .shrink_width = true});
    etch::begin_box(
        {.axis = etch::Axis::Row, .width = etch::Sizing::grow(), .gap = 10, .align_y = etch::AlignY::Center});
    const auto title = hub.query.empty() ? tr_cstr(lang, "多源搜索", "Search comics")
                                         : tr_cstr(lang, "搜索 · ", "Results · ") + hub.query;
    etch::begin_box({.width = etch::Sizing::grow(), .shrink_width = true});
    line(str_sv(title), p.ink, 23, fonts_.bold);
    etch::end_box();
    if (!hub.query.empty()) {
        const auto count = hub.groups.empty()
                               ? std::to_string(local) + tr_cstr(lang, " 项书架结果", " library matches")
                               : std::to_string(local + found) + tr_cstr(lang, " 项   ·   ", " hits   ·   ") +
                                     std::to_string(done) + " / " + std::to_string(hub.groups.size()) +
                                     tr_cstr(lang, " 个图源", " sources");
        line(str_sv(count), p.ink_secondary, 13, fonts_.mono);
        if (waiting && button(etch::id("stop_search"), tr(lang, "停止", "Stop"), icons_.square))
            stop_search_();
    }
    etch::end_box();
    if (hub.query.empty()) {
        line(sources.empty() ? tr(lang, "输入书名，按 Enter 搜索书架。", "Enter a title to search your library.")
                             : tr(lang, "输入作品名，按 Enter 同时搜索所选图源。",
                                  "Enter a title and press Enter to search selected sources."),
             p.ink_secondary, 14, fonts_.sans);
    } else if (!sources.empty() && (state_.demo_mode || !state_.daemon_online)) {
        line(tr(lang, "当前仅显示书架结果，在线搜索需要连接服务。",
                "Showing library matches only. Connect to search online."),
             p.amber, 13, fonts_.sans);
    }
    if (!hub.query.empty() && !hub.groups.empty()) {
        etch::begin_box({.id = etch::id("search_filters"),
                         .axis = etch::Axis::Row,
                         .width = etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(42),
                         .padding = etch::Padding::xy(2, 3),
                         .gap = 8,
                         .clip_children = true,
                         .scroll_x = true});
        const auto filter = [&](std::string key, std::string name) {
            if (button(etch::id(key.c_str(), etch::id("provider_filter")), str_sv(name), etch::kInvalidIcon,
                       hub.filter == key ? ComicBtnStyle::Primary : ComicBtnStyle::Secondary))
                hub.filter = key;
        };
        filter("", tr_cstr(lang, "全部", "All"));
        filter("shelf", tr_cstr(lang, "书架 · ", "Library · ") + std::to_string(local));
        for (auto& g : hub.groups) {
            auto label = g.view.label + " · " +
                         (g.request         ? "…"
                          : g.error.empty() ? std::to_string(g.size())
                                            : "!");
            filter(g.key, label);
        }
        etch::end_box();
    }
    if (hub.filter == "shelf" || hub.query.empty() || hub.groups.empty()) {
        if (local)
            render_bookshelf_(matches);
        else
            line(hub.query.empty() ? tr(lang, "书架暂无作品", "Your library is empty")
                                   : tr(lang, "书架中暂无匹配作品", "No library matches"),
                 p.ink_muted, 14, fonts_.sans);
    } else {
        // Store only section boundaries. A long catalog costs O(sources + visible items) per frame.
        std::vector<SearchGroup*> groups;
        std::vector<uint32_t> headers;
        uint32_t count = hub.filter.empty() ? uint32_t(matches.size()) : 0;
        for (auto& group : hub.groups) {
            if (!hub.filter.empty() && group.key != hub.filter)
                continue;
            headers.push_back(count);
            groups.push_back(&group);
            count += 1 + uint32_t(group.size());
        }
        if (!count)
            line(tr(lang, "没有匹配的作品", "No matching comics"), p.ink_muted, 14, fonts_.sans);
        const auto list_id = etch::id(hub.filter.c_str(), etch::id("search_rows"));
        if (hub.header_rows != headers) {
            hub.header_rows = std::move(headers);
            etch::virtual_list_invalidate_heights(list_id);
        }
        if (hub.scroll_generation[list_id] != hub.generation) {
            hub.scroll_generation[list_id] = hub.generation;
            etch::set_virtual_list_scroll_offset(list_id, 0);
            etch::virtual_list_invalidate_heights(list_id);
        }
        const auto measure = [](uint32_t row, void* user) noexcept -> float {
            const auto& starts = static_cast<ReadingHub*>(user)->header_rows;
            return std::binary_search(starts.begin(), starts.end(), row) ? 62.f : 106.f;
        };
        const auto list = etch::begin_virtual_list({.id = list_id,
                                                    .item_count = count,
                                                    .item_height_px = 106,
                                                    .row_gap_px = 10,
                                                    .padding = etch::Padding::all(4),
                                                    .measure_height_fn = measure,
                                                    .measure_user_data = &hub,
                                                    .variable_height = true});
        for (uint32_t i = list.first_index; i < list.end_index; ++i) {
            const auto it = std::upper_bound(hub.header_rows.begin(), hub.header_rows.end(), i);
            const Work* work = it == hub.header_rows.begin() ? matches[i] : nullptr;
            auto* g = work ? nullptr : groups[size_t(it - hub.header_rows.begin() - 1)];
            const auto offset = work ? 0 : i - *(it - 1);
            if (g && offset == 0) {
                etch::begin_box({.axis = etch::Axis::Row,
                                 .width = etch::Sizing::grow(),
                                 .height = etch::Sizing::fixed(62),
                                 .padding = etch::Padding::xy(12, 8),
                                 .gap = 10,
                                 .align_y = etch::AlignY::Center,
                                 .background = p.chrome,
                                 .radius = etch::Corners::all(10)});
                etch::icon({.icon_id = icons_.globe, .size_px = 18, .color = p.primary});
                etch::begin_box(
                    {.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 6, .shrink_width = true});
                line(str_sv(g->view.label), p.ink, 16, fonts_.bold);
                auto msg = g->request          ? tr_cstr(lang, "正在搜索…", "Searching…")
                           : !g->error.empty() ? g->error
                           : g->size()         ? std::to_string(g->size()) + tr_cstr(lang, " 项结果", " matches")
                                               : tr_cstr(lang, "没有找到匹配项", "No matches");
                line(str_sv(msg), g->error.empty() ? p.ink_secondary : p.danger, 12, fonts_.sans);
                etch::end_box();
                const auto id = etch::id(g->key.c_str(), etch::id("group_action"));
                if (!g->error.empty() &&
                    button(id, tr(lang, "重试", "Retry"), icons_.refresh, ComicBtnStyle::Secondary)) {
                    g->error.clear();
                    g->request = bridge_.search_source(g->view.request);
                } else if (!g->request && g->error.empty() &&
                           (g->size() || g->view.result.next_offset || !g->view.result.next_url.empty()) &&
                           button(id, tr(lang, "浏览全部", "Browse all"), icons_.arrow_right,
                                  ComicBtnStyle::Secondary)) {
                    hub.shelf_request = 0;
                    sd.path.push_back(g->view);
                    sync_source_titles_();
                }
                etch::end_box();
                continue;
            }
            const size_t j = work ? 0 : offset - 1;
            const SourceComicEntry* comic =
                g && j < g->view.result.comics.size() ? &g->view.result.comics[j] : nullptr;
            const SourceChapterEntry* chapter =
                g && !comic && j - g->view.result.comics.size() < g->view.result.chapters.size()
                    ? &g->view.result.chapters[j - g->view.result.comics.size()]
                    : nullptr;
            const auto& name = work      ? work->title
                               : comic   ? comic->title
                               : chapter ? chapter->title
                                         : g->view.result.title;
            const auto id = work ? etch::id_index(etch::id("shelf_work"), uint32_t(work->id))
                                 : etch::id_index(etch::id(g->key.c_str(), etch::id("search_hit")), uint32_t(j));
            begin_card(id, 106, p);
            render_cover_(work ? work->cover_page_id : 0, g ? g->view.source_id : 0, comic ? comic->cover_url : "",
                          58, 82, i);
            etch::begin_box(
                {.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .gap = 6, .shrink_width = true});
            line(work ? tr(lang, "我的书架", "Library") : str_sv(g->view.label), p.primary, 12, fonts_.bold);
            line(str_sv(name), p.ink, 16, fonts_.bold);
            if (comic && !comic->description.empty())
                line(str_sv(comic->description), p.ink_secondary, 12, fonts_.sans);
            if (chapter && !chapter->unavailable_reason.empty())
                line(str_sv(chapter->unavailable_reason), p.danger, 12, fonts_.sans);
            etch::end_box();
            const bool readable = !chapter || chapter->readable();
            line(!readable ? tr(lang, "不可用", "Unavailable")
                 : comic   ? tr(lang, "章节目录", "Chapters")
                           : tr(lang, "阅读", "Read"),
                 readable ? p.primary : p.ink_muted, 13, fonts_.bold);
            etch::icon({.icon_id = icons_.chevron_right, .size_px = 16, .color = p.primary});
            etch::end_box();
            if (readable && activate(id, str_sv(name))) {
                hub.shelf_request = 0;
                if (work)
                    read_work_(*work);
                else if (comic)
                    open_source_view_(g->view.comic(j));
                else if (chapter) {
                    sd.path.push_back(g->view);
                    auto child = g->view.chapter(j - g->view.result.comics.size());
                    open_source_view_(std::move(child));
                    if (sd.probe_request)
                        reader_chapter_request_ = sd.probe_request;
                    else
                        open_reader_(true);
                } else {
                    sd.path.push_back(g->view);
                    sync_source_titles_();
                    open_reader_(true);
                }
            }
        }
        etch::end_virtual_list();
    }
    etch::end_box();
    etch::end_box();
}
} // namespace prismt