#include "studio_app.h"
#include <SDL3/SDL.h>
#include <cmath>

namespace prismt {

void ReaderFrame::release(etch::Context* ctx) {
    for (auto& tile : tiles)
        etch::destroy_texture(ctx, &tile.image);
    tiles.clear();
}

void StudioApp::open_reader_(bool online) {
    if (reader_.active || state_.active_modal != ActiveModal::None)
        return;
    if (!online) {
        const auto* work = current_work_();
        enter_book_(state_.selected_work_id, work ? work->title : "", state_.pages, false);
        return;
    }
    auto& rd = reader_;
    rd = ReaderState{};
    rd.online = true;
    std::string key = state_.server_url, profile;
    auto& sd = state_.source_draft;
    if (sd.path.empty() || book_request_)
        return;
    const auto& view = sd.path.back();
    if (view.result.pages.empty()) {
        if (!view.result.archive_url.empty()) {
            book_url_ = view.result.archive_url;
            book_request_ =
                bridge_.open_book({}, view.source_id, book_url_, sd.work_title, sd.chapter_title, view.profile);
        }
        return;
    }
    rd.source_id = view.source_id;
    rd.title = sd.work_title;
    profile = view.profile;
    for (const auto& asset : view.result.pages)
        rd.pages.push_back({0, asset, sd.chapter_title});
    key += "/online/" + std::to_string(view.source_id) + "/" + rd.title + "/" + sd.chapter_title + "/" +
           view.request.dump();
    if (!view.request.is_object())
        key += rd.pages.front().asset.url;
    rd.auto_layout = profile != "webtoon_vertical";
    rd.mode = profile == "webtoon_vertical" ? ReaderMode::Strip : ReaderMode::Single;
    rd.rtl = profile == "manga_rtl";
    if (!state_.headless_mode && !state_.demo_mode)
        progress_.resume(rd, key);
    state_.stage_active_bubble();
    rd.active = true;
    etch::request_redraw(ctx_);
}

void StudioApp::clear_reader_frames_() {
    bridge_.cancel_reader_requests();
    // Toolbar clicks can close a chapter after draw_image has submitted its textures.
    for (auto& [_, frame] : reader_.frames)
        retired_frames_.push_back(std::move(frame));
    reader_.frames.clear();
}

void StudioApp::close_reader_() {
    if (!reader_.active)
        return;
    progress_.save(reader_);
    if (reader_.work_id && !reader_.progress_path.empty())
        state_.reading.bookmarks[reader_.work_id] = reader_.index + 1;
    if (!reader_.book.empty())
        bridge_.release_book(reader_.book);
    if (reader_.fullscreen && window_)
        SDL_SetWindowFullscreen(window_, false);
    clear_reader_frames_();
    reader_ = ReaderState{};
    etch::request_redraw(ctx_);
}

void StudioApp::reader_loaded_(uint32_t id, ReaderImagePayload& p, const std::string& error) {
    for (auto& [index, frame] : reader_.frames) {
        if (frame.request != id || !id)
            continue;
        frame.request = 0;
        if (!p.pixels) {
            frame.error = error.empty() ? "Decode failed" : error;
            return;
        }
        const auto& img = *p.pixels;
        frame.width = float(img.w);
        frame.height = float(img.h);
        if (reader_.auto_layout && index == reader_.index) {
            const float fit = state_.viewport.y / frame.height;
            // Long strips would still leave more than half the viewport blank at 4x zoom.
            if (fit * frame.width * 4 < state_.viewport.x / 2)
                reader_.mode = ReaderMode::Strip;
            reader_.auto_layout = false;
        }
        // Each tile uses the source surface pitch, with no additional page copy.
        constexpr uint32_t edge = 4096;
        const auto* pixels = static_cast<const uint8_t*>(img.pixels);
        for (uint32_t y = 0; y < uint32_t(img.h); y += edge) {
            for (uint32_t x = 0; x < uint32_t(img.w); x += edge) {
                auto tex = etch::create_texture_rgba(ctx_, {.rgba_pixels = pixels + size_t(y) * img.pitch + x * 4,
                                                            .width = std::min(edge, uint32_t(img.w) - x),
                                                            .height = std::min(edge, uint32_t(img.h) - y),
                                                            .row_pitch_bytes = uint32_t(img.pitch),
                                                            .srgb = true,
                                                            .debug_name = "Prism reader page",
                                                            .generate_mipmaps = true});
                if (!tex) {
                    frame.release(ctx_);
                    frame.error = "GPU texture allocation failed";
                    return;
                }
                frame.tiles.push_back({tex, x, y});
            }
        }
        etch::flush_texture_uploads(ctx_);
        return;
    }
}

void StudioApp::reader_prefetch_() {
    auto& rd = reader_;
    if (state_.demo_mode)
        return;
    // The working set follows the cursor. A far jump invalidates queued work
    // rather than making the reader wait behind obsolete downloads.
    if (!rd.frames.empty() && !rd.frames.contains(rd.index))
        clear_reader_frames_();
    for (auto it = rd.frames.begin(); it != rd.frames.end();) {
        if (it->first < rd.index - 2 || it->first > rd.index + (rd.mode == ReaderMode::Strip ? 10 : 3)) {
            it->second.release(ctx_);
            it = rd.frames.erase(it);
        } else
            ++it;
    }
    // Limit speculative GPU allocations (including the mip chain). Current
    // pages are always eligible, even for a very tall vertical chapter.
    constexpr size_t budget = 192u << 20;
    size_t used = 0;
    int pending = 0;
    for (const auto& [index, frame] : rd.frames) {
        if (!frame.tiles.empty())
            used += frame.bytes();
        pending += frame.request != 0;
    }
    const int keep = rd.mode == ReaderMode::Single ? 1 : 2;
    const auto essential = [&](int i) {
        return (i >= rd.index && i < rd.index + keep) ||
               (rd.mode == ReaderMode::Strip && i == rd.index - 1 && rd.offset < .2f);
    };
    while (used > budget) {
        auto victim = rd.frames.end();
        for (auto it = rd.frames.begin(); it != rd.frames.end(); ++it) {
            if (essential(it->first) || it->second.tiles.empty())
                continue;
            if (victim == rd.frames.end() || std::abs(it->first - rd.index) > std::abs(victim->first - rd.index))
                victim = it;
        }
        if (victim == rd.frames.end())
            break;
        auto& frame = victim->second;
        used -= frame.bytes();
        frame.release(ctx_); // Retain dimensions to avoid repeatedly requesting a page over budget.
    }
    for (int delta : {0, 1, -1, 2, -2, 3, 4, 5, 6, 7, 8, 9, 10}) {
        if (delta > 3 && (rd.mode != ReaderMode::Strip || delta > rd.visible_ahead + 2))
            break;
        const int i = rd.index + delta;
        if (i < 0 || i >= rd.count())
            continue;
        auto it = rd.frames.find(i);
        if (it != rd.frames.end() && (it->second.request || !it->second.tiles.empty() || !it->second.error.empty()))
            continue;
        if (!essential(i) && (used >= budget * 3 / 4 || pending >= 2 ||
                              (it != rd.frames.end() && used + it->second.bytes() > budget)))
            continue;
        ++pending;
        const auto& page = rd.pages[i];
        rd.frames[i].request = bridge_.reader_image(page.library_id, rd.raw, rd.source_id, page.asset, rd.book);
    }
}

void StudioApp::reader_chapter_(int delta) {
    auto& rd = reader_;
    if (!rd.online) {
        int i = rd.index;
        const auto& current = rd.pages[i].chapter;
        while (i >= 0 && i < rd.count() && rd.pages[i].chapter == current)
            i += delta;
        if (i < 0 || i >= rd.count())
            return;
        while (i > 0 && rd.pages[i - 1].chapter == rd.pages[i].chapter)
            --i;
        rd.index = i;
        rd.reset_camera();
        return;
    }
    auto& path = state_.source_draft.path;
    if (path.size() < 2 || path.back().chapter_index < 0)
        return;
    auto& parent = path[path.size() - 2];
    const int i = path.back().chapter_index + delta;
    if (i < 0 || i >= int(parent.result.chapters.size()) || !parent.result.chapters[i].readable())
        return;
    auto view = parent.chapter(i);
    close_reader_();
    path.pop_back();
    open_source_view_(std::move(view));
    if (state_.source_draft.probe_request)
        reader_chapter_request_ = state_.source_draft.probe_request;
    else
        open_reader_(true);
}

void StudioApp::render_reader_(float dt) {
    auto& r = reader_;
    const auto lang = state_.ui_lang;
    const auto key = [](uint32_t k) { return etch::key_pressed(k, true); };
    if (key(SDLK_ESCAPE)) {
        close_reader_();
        return;
    }
    if (etch::key_pressed(SDLK_H))
        r.hidden = !r.hidden;
    const auto jump = [&](int n) {
        r.index = std::clamp(n, 0, r.count() - 1);
        r.offset = r.pending = r.pan_x = 0;
        r.pan_y = 0;
        r.align_top = true;
    };
    const auto turn = [&](int delta) {
        if (delta > 0 && r.index + r.stride() >= r.count())
            return;
        jump(r.index + delta * r.stride());
    };
    const auto zoom = [&](float amount) {
        r.zoom = std::clamp(r.zoom * amount, .5f, 4.f);
        etch::request_redraw(ctx_);
    };
    const auto full = [&]() {
        if (window_ && SDL_SetWindowFullscreen(window_, !r.fullscreen))
            r.fullscreen = !r.fullscreen;
    };
    if (etch::key_pressed(SDLK_F11))
        full();

    if (key(SDLK_EQUALS) || key(SDLK_KP_PLUS))
        zoom(1.15f);
    if (key(SDLK_MINUS) || key(SDLK_KP_MINUS))
        zoom(1 / 1.15f);
    if (key(SDLK_0)) {
        r.fit_width = false;
        r.reset_camera();
    }
    const auto bg = etch::Color::rgb_hex(0x11101D);
    const auto p = midnight_ink_palette();
    const auto icon = etch::kInvalidIcon;
    const bool compact = state_.viewport.x < 1100;
    auto button = [&](const char* name, etch::Str title, uint16_t symbol, bool on = false) {
        const uint32_t id = etch::id(name);
        bool clicked = comic_button(id, title, symbol, on ? ComicBtnStyle::Primary : ComicBtnStyle::Ghost, p,
                                    fonts_, nullptr, state_.viewport, false, 28);
        if (!title.length) {
            if (symbol == icons_.chevron_left || symbol == icons_.chevron_right)
                title = ((symbol == icons_.chevron_right) != r.rtl) ? tr(lang, "下一页", "Next page")
                                                                    : tr(lang, "上一页", "Previous page");
            else if (symbol == icons_.plus)
                title = tr(lang, "放大", "Zoom in");
            else if (symbol == icons_.minus)
                title = tr(lang, "缩小", "Zoom out");
            else if (symbol == icons_.square)
                title = tr(lang, "全屏", "Full screen");
            else
                title = tr(lang, "隐藏工具栏", "Hide controls");
            etch::set_tooltip(id, title);
        }
        etch::emit_a11y_node(
            id, etch::A11yRole::Button, title, {}, on ? etch::A11yState_Selected : etch::A11yState_None,
            etch::a11y_action_bit(etch::A11yAction::Press) | etch::a11y_action_bit(etch::A11yAction::Focus));
        return etch::take_a11y_action(id, etch::A11yAction::Press) || clicked;
    };
    bool exit = false, to_translate = false, edit_current = false;
    int chapter = 0;
    etch::begin_box({.id = etch::id("reader_root"),
                     .axis = etch::Axis::Col,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::grow(),
                     .background = bg,
                     .clip_children = true});
    if (!r.hidden) {
        etch::begin_box({.axis = etch::Axis::Row,
                         .width = etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(56),
                         .padding = etch::Padding::xy(12, 0),
                         .gap = 5,
                         .align_y = etch::AlignY::Center,
                         .background = p.surface, .border_color = p.border, .border_sides = {0, 0, 0, 1}});
        exit = button("reader_exit", tr(lang, "返回", "Back"), icons_.arrow_left);
        if (r.work_id > 0 && r.pages[r.index].library_id > 0)
            edit_current = button("reader_edit_current", tr(lang, "编辑本页", "Edit page"), icons_.edit);
        if (state_.selected_page_id != r.pages[r.index].library_id || !r.work_id)
            to_translate = button("reader_translate", tr(lang, "回工作台", "Studio"), icons_.layout_grid);
        const auto& chapter_name = r.pages[r.index].chapter;
        const bool subtitle = !chapter_name.empty() && chapter_name != r.title;
        etch::box({.width = etch::Sizing::fixed(1), .height = etch::Sizing::fixed(24), .background = p.border_strong});
        etch::begin_box({.axis = etch::Axis::Col, .width = etch::Sizing::grow(), .height = etch::Sizing::grow(),
                         .padding = etch::Padding::xy(10, 0), .gap = 2, .align_y = etch::AlignY::Center,
                         .clip_children = true, .shrink_width = true});
        etch::text(str_sv(r.title), {.color = p.ink, .font_size_px = 15, .font_id = fonts_.bold,
                                     .wrap = false, .ellipsis = true});
        if (subtitle)
            etch::text(str_sv(chapter_name), {.color = p.ink_secondary, .font_size_px = 12, .font_id = fonts_.sans,
                                              .wrap = false, .ellipsis = true});
        etch::end_box();
        if (!r.online && r.book.empty() &&
            button("reader_layer", r.raw ? tr(lang, "原图", "Raw") : tr(lang, "译图", "Final"), icons_.layers)) {
            r.raw = !r.raw;
            clear_reader_frames_();
        }
        constexpr uint32_t ids[] = {etch::id("reader_single"), etch::id("reader_double"), etch::id("reader_strip")};
        uint32_t selected = ids[static_cast<int>(r.mode)];
        if (etch::begin_tab_bar({.id = etch::id("reader_modes"),
                                 .active_tab = &selected,
                                 .width = etch::Sizing::fit(),
                                 .height_px = 32,
                                 .background = p.chrome,
                                 .active_bg = p.elevated,
                                 .hover_bg = p.subtle_tint,
                                 .accent = p.impact,
                                 .text_color = p.ink_secondary,
                                 .active_text_color = p.ink})) {
            etch::tab_item({.id = ids[0], .label = tr(lang, "单页", "Page")});
            etch::tab_item({.id = ids[1], .label = tr(lang, "双页", "Spread")});
            etch::tab_item({.id = ids[2], .label = tr(lang, "条漫", "Scroll")});
            etch::end_tab_bar();
            if (selected != ids[static_cast<int>(r.mode)]) {
                r.auto_layout = false;
                r.mode = selected == ids[0]   ? ReaderMode::Single
                         : selected == ids[1] ? ReaderMode::Spread
                                              : ReaderMode::Strip;
                r.reset_camera();
            }
        }
        etch::box({.width = etch::Sizing::fixed(1), .height = etch::Sizing::fixed(20), .background = p.border_strong});
        if (button("reader_dir", r.rtl ? tr(lang, "右起", "RTL") : tr(lang, "左起", "LTR"), icon))
            r.rtl = !r.rtl;
        if (button("reader_full", compact ? etch::Str{} : tr(lang, "全屏", "Full screen"), icons_.square,
                   r.fullscreen))
            full();
        if (button("reader_hide", {}, icons_.eye_off))
            r.hidden = true;
        etch::set_tooltip(etch::id("reader_hide"), tr(lang, "隐藏工具栏 · H 或点画面中央恢复",
                                                      "Hide controls · H or tap center to restore"));
        etch::end_box();
    }
    const bool nav =
        r.hidden || (!etch::focused(etch::id("reader_seek")) && !etch::focused(etch::id("reader_single")) &&
                     !etch::focused(etch::id("reader_double")) && !etch::focused(etch::id("reader_strip")));
    if (nav && key(SDLK_HOME))
        jump(0);
    if (nav && key(SDLK_END))
        jump(r.count() - 1);
    if (nav && etch::consume_key_pressed(SDLK_LEFT, true))
        turn(r.rtl ? 1 : -1);
    if (nav && etch::consume_key_pressed(SDLK_RIGHT, true))
        turn(r.rtl ? -1 : 1);
    constexpr auto area = etch::id("reader_area");
    etch::begin_box({.id = area,
                     .width = etch::Sizing::grow(),
                     .height = etch::Sizing::grow(),
                     .background = bg,
                     .clip_children = true});
    auto bounds = etch::element_bounds(area);
    const float w = bounds.w > 1 ? bounds.w : state_.viewport.x, h = bounds.h > 1 ? bounds.h : state_.viewport.y;
    const bool strip = r.mode == ReaderMode::Strip;
    if (!r.hidden && !strip) {
        const auto glow = etch::Color::rgb_hex(0x322C51);
        etch::draw_rect({.rect = {0, 0, w, h}, .fill = bg,
                         .gradient = {.kind = etch::GradientKind::Radial, .stop_count = 2,
                                      .stops = {{glow, 0}, {bg, 1}}}});
    }
    const bool hover = etch::hovered(area);
    const float wheel = hover ? etch::scroll_delta().y : 0;
    const bool drag = etch::dragging(area);
    if (drag) {
        r.dragging = true;
        r.align_top = false;
        r.pan_x += etch::pointer_delta().x;
    }
    if (etch::clicked(area) && !r.dragging) {
        const float x = (etch::pointer_pos().x - bounds.x) / w;
        if (x < .3f || x > .7f)
            turn((x > .7f) != r.rtl ? 1 : -1);
        else
            r.hidden = !r.hidden;
    }
    if (!etch::pressed(area))
        r.dragging = false;
    const int direction =
        int(key(SDLK_PAGEDOWN) || (nav && ((key(SDLK_SPACE) && !etch::focused_id()) || key(SDLK_DOWN)))) -
        int(key(SDLK_PAGEUP) || (nav && key(SDLK_UP)));
    const bool zoom_wheel = (etch::key_mods() & etch::Mod_Primary) != 0;
    if (zoom_wheel && wheel)
        zoom(std::pow(1.12f, wheel));
    if (!strip) {
        if (!zoom_wheel && wheel && SDL_GetTicks() >= r.next_turn_ms) {
            turn(wheel < 0 ? 1 : -1);
            r.next_turn_ms = SDL_GetTicks() + 160;
        }
        if (direction)
            turn(direction);
        if (drag)
            r.pan_y += etch::pointer_delta().y;
    }
    reader_prefetch_();
    const auto demo = canvas_.reader_texture(r.raw);
    auto dims = [&](int i) {
        if (state_.demo_mode)
            return etch::Vec2{float(demo.width), float(demo.height)};
        auto it = r.frames.find(i);
        return it == r.frames.end() ? etch::Vec2{} : etch::Vec2{it->second.width, it->second.height};
    };
    auto paint = [&](int i, float x, float y, float width, float height) {
        if (state_.demo_mode) {
            etch::draw_image({.texture = demo.texture, .rect = {x, y, width, height}});
            return;
        }
        auto it = r.frames.find(i);
        if (it == r.frames.end())
            return;
        auto& frame = it->second;
        if (frame.tiles.empty()) {
            const auto message = frame.error.empty() ? tr(lang, "正在载入…", "Loading…") : str_sv(frame.error);
            etch::draw_text({.text = message,
                             .pos = {x + width / 2, std::clamp(y + height / 2, 0.f, h)},
                             .font_id = fonts_.sans,
                             .size = 14,
                             .color = p.ink_secondary,
                             .align_x = etch::AlignX::Center,
                             .max_width_px = width * .9f,
                             .ellipsis = true});
        }
        for (const auto& tile : frame.tiles) {
            const float x0 = x + width * tile.x / frame.width, y0 = y + height * tile.y / frame.height;
            const float x1 = x + width * (tile.x + tile.image.width) / frame.width;
            const float y1 = y + height * (tile.y + tile.image.height) / frame.height;
            if (y0 < h && y1 > 0 && x0 < w && x1 > 0)
                etch::draw_image({.texture = tile.image.texture, .rect = {x0, y0, x1 - x0, y1 - y0}});
        }
    };
    if (strip) {
        const float width = (r.fit_width ? w : std::min(w, 1000.f)) * r.zoom;
        const float limit = std::max(0.f, (width - w) / 2);
        r.pan_x = std::clamp(r.pan_x, -limit, limit);
        const auto height = [&](int i) {
            const auto size = dims(i);
            return size.x > 0 ? width * size.y / size.x : h;
        };
        if (!zoom_wheel)
            r.pending -= wheel * h * .135f;
        r.pending += float(direction) * h * .82f;
        const float move =
            (state_.reduced_motion || std::abs(r.pending) < .5f) ? r.pending : r.pending * (1 - std::exp(-18 * dt));
        r.pending -= move;
        if (r.pending != 0)
            etch::request_redraw(ctx_);
        float top = r.offset * height(r.index) + move - (drag ? etch::pointer_delta().y : 0.f);
        while (top < 0 && r.index > 0 && dims(r.index - 1).x > 0)
            top += height(--r.index);
        while (top >= height(r.index) && r.index + 1 < r.count() && dims(r.index + 1).x > 0)
            top -= height(r.index++);
        const float max_top = r.index + 1 == r.count() && dims(r.index).x > 0 ? std::max(0.f, height(r.index) - h)
                                                                              : height(r.index) - 1;
        top = std::clamp(top, 0.f, std::max(0.f, max_top));
        r.offset = top / std::max(1.f, height(r.index));
        float y = -top;
        const int old_ahead = r.visible_ahead;
        r.visible_ahead = 0;
        for (int i = r.index; i < r.count() && y < h; ++i) {
            r.visible_ahead = i - r.index;
            const float ph = height(i);
            paint(i, (w - width) / 2 + r.pan_x, y, width, ph);
            y += ph;
        }
        if (r.visible_ahead > old_ahead)
            etch::request_redraw(ctx_);
    } else {
        const int slots = std::min(r.stride(), r.count() - r.index);
        float spread = 0, tallest = 0;
        etch::Vec2 sizes[2]{};
        for (int j = 0; j < slots; ++j) {
            auto size = dims(r.index + j);
            if (size.x <= 0)
                size = {.7f, 1.f};
            const float fit_x = w / slots / size.x;
            const float scale = (r.fit_width ? fit_x : std::min(fit_x, h / size.y)) * r.zoom;
            sizes[j] = {size.x * scale, size.y * scale};
            spread += sizes[j].x;
            tallest = std::max(tallest, sizes[j].y);
        }
        const float dx = std::max(0.f, (spread - w) / 2), dy = std::max(0.f, (tallest - h) / 2);
        if (r.fit_width && !r.dragging && r.align_top) {
            r.pan_y = dy;
            r.align_top = dims(r.index).x <= 0;
        }
        r.pan_x = std::clamp(r.pan_x, -dx, dx);
        r.pan_y = std::clamp(r.pan_y, -dy, dy);
        float x = (w - spread) / 2 + r.pan_x;
        if (!r.hidden && spread + 22 < w) {
            const float top = (h - tallest) / 2 + r.pan_y;
            for (int side : {-1, 1}) {
                const float edge = side < 0 ? x : x + spread;
                const auto shadow = etch::Color::rgba8(0, 0, 0, 140);
                etch::draw_rect({.rect = {edge - (side < 0 ? 22.f : 0.f), top + 4, 22, tallest}, .fill = shadow,
                    .gradient = {.kind = etch::GradientKind::Linear, .dir = {float(side), 0}, .stop_count = 2,
                                 .stops = {{shadow, 0}, {etch::Color::transparent(), 1}}}});
                for (int i = 0; i < 3; ++i) {
                    const float px = edge + side * (i * 1.5f + .75f);
                    etch::draw_line({.from = {px, top + i * 2 + 1}, .to = {px, top + tallest - i * 2 - 1},
                                     .color = etch::Color::rgba8(218, 211, 233, uint8_t(180 - 50 * i)), .thickness = 1});
                }
            }
        }
        for (int k = 0; k < slots; ++k) {
            const int j = r.rtl ? slots - 1 - k : k;
            auto size = sizes[j];
            paint(r.index + j, x, (h - size.y) / 2 + r.pan_y, size.x, size.y);
            x += size.x;
        }
    }
    etch::end_box();
    if (!r.hidden) {
        etch::begin_box({.axis = etch::Axis::Row,
                         .width = etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(48),
                         .padding = etch::Padding::xy(12, 0),
                         .gap = 6,
                         .align_y = etch::AlignY::Center,
                         .background = p.surface, .border_color = p.border, .border_sides = {0, 0, 1, 0}});
        const auto& path = state_.source_draft.path;
        const int ch = r.online && path.size() > 1 ? path.back().chapter_index : -1;
        const bool prev = r.online ? ch > 0 : r.pages.front().chapter != r.pages[r.index].chapter;
        const bool next = r.online ? ch >= 0 && ch + 1 < int(path[path.size() - 2].result.chapters.size())
                                   : r.pages.back().chapter != r.pages[r.index].chapter;
        if (prev && !compact && button("reader_ch_prev", tr(lang, "上一话", "Prev ch."), icon))
            chapter = -1;
        if (button("reader_prev", {}, icons_.chevron_left))
            turn(r.rtl ? 1 : -1);
        float page = float(r.seek_preview ? r.seek_preview : r.index + 1);
        bool committed = false;
        if (r.count() > 1 && etch::slider({.id = etch::id("reader_seek"),
                                           .value = &page,
                                           .min_value = 1,
                                           .max_value = float(r.count()),
                                           .step = 1,
                                           .format = "%.0f",
                                           .height_px = 24,
                                           .fill_color = p.primary,
                                           .text_color = p.ink,
                                           .track_color = p.border_strong,
                                           .thumb_color = p.impact,
                                           .track_height_px = 5,
                                           .thumb_size_px = 13,
                                           .show_value = false,
                                           .change_ended = &committed}))
            r.seek_preview = int(std::round(page));
        if (committed && r.seek_preview) {
            jump(r.seek_preview - 1);
            r.seek_preview = 0;
        }
        etch::set_a11y_override(
            {.element_id = etch::id("reader_seek"), .label = tr(lang, "页码", "Page"), .has_label = true});
        if (r.count() == 1)
            etch::box({.width = etch::Sizing::grow()});
        auto counter =
            std::to_string(r.seek_preview ? r.seek_preview : r.index + 1) + " / " + std::to_string(r.count());
        etch::begin_box({.padding = etch::Padding::xy(11, 5), .background = p.subtle_tint,
                         .radius = etch::Corners::all(7)});
        etch::text(str_sv(counter), {.color = p.ink, .font_size_px = 13, .font_id = fonts_.mono, .wrap = false,
                                     .opentype_flags = etch::OpenTypeFlag_TabularNums});
        etch::end_box();
        if (button("reader_next", {}, icons_.chevron_right))
            turn(r.rtl ? -1 : 1);
        if (next && !compact && button("reader_ch_next", tr(lang, "下一话", "Next ch."), icon))
            chapter = 1;
        etch::box({.width = etch::Sizing::fixed(1), .height = etch::Sizing::fixed(20), .background = p.border_strong});
        if (button("reader_fit", tr(lang, "适宽", "Fit width"), icon, r.fit_width)) {
            r.fit_width = !r.fit_width;
            r.zoom = 1;
            r.pan_x = 0;
            r.pan_y = 0;
            r.align_top = true;
            etch::request_redraw(ctx_);
        }
        if (button("reader_minus", {}, icons_.minus))
            zoom(1 / 1.15f);
        if (button("reader_scale", str_sv(std::to_string(int(std::round(100 * r.zoom))) + "%"), icon)) {
            r.zoom = 1;
            r.pan_x = r.pan_y = 0;
            r.align_top = true;
            etch::request_redraw(ctx_);
        }
        if (button("reader_plus", {}, icons_.plus))
            zoom(1.15f);
        for (int i = r.index; i < std::min(r.count(), r.index + (strip ? 1 + r.visible_ahead : r.stride())); ++i) {
            auto it = r.frames.find(i);
            if (it != r.frames.end() && !it->second.error.empty()) {
                if (button("reader_retry", tr(lang, "重试", "Retry"), icons_.refresh)) {
                    clear_reader_frames_();
                    etch::request_redraw(ctx_);
                }
                break;
            }
        }
        etch::end_box();
    }
    etch::end_box();
    if (edit_current) {
        const auto work_id = r.work_id, page_id = r.pages[r.index].library_id;
        close_reader_();
        edit_book_(work_id, page_id);
    } else if (exit || to_translate) {
        close_reader_();
        if (to_translate)
            switch_page_(StudioPage::Translate);
    } else if (chapter)
        reader_chapter_(chapter);
    else if (r.index != r.saved) {
        r.saved = r.index;
        progress_.save(r);
        etch::request_redraw(ctx_);
        const auto position = std::to_string(r.index + 1) + " / " + std::to_string(r.count());
        etch::announce_a11y(str_sv(position));
    }
}
} // namespace prismt