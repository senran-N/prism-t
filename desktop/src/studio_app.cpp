#include "studio_app.h"

#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numeric>

#ifdef _WIN32
#include <windows.h>
#endif

namespace prismt {

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

constexpr uint32_t kCmdPalette        = etch::id("prismt.cmd.palette");
constexpr uint32_t kCmdPaletteAlt     = etch::id("prismt.cmd.palette_alt");
constexpr uint32_t kCmdImport         = etch::id("prismt.cmd.import");
constexpr uint32_t kCmdSettings       = etch::id("prismt.cmd.settings");
constexpr uint32_t kCmdAbout          = etch::id("prismt.cmd.about");
constexpr uint32_t kCmdCheckUpdate    = etch::id("prismt.cmd.check_update");
constexpr uint32_t kCmdToggleLeft     = etch::id("prismt.cmd.toggle_left_dock");
constexpr uint32_t kCmdToggleRight    = etch::id("prismt.cmd.toggle_right_dock");
constexpr uint32_t kCmdToggleJobs     = etch::id("prismt.cmd.toggle_jobs_drawer");
constexpr uint32_t kCmdToggleTheme    = etch::id("prismt.cmd.toggle_theme");
constexpr uint32_t kCmdToggleLang     = etch::id("prismt.cmd.toggle_lang");
constexpr uint32_t kCmdCommitRerender = etch::id("prismt.cmd.commit_rerender");
constexpr uint32_t kCmdUndo           = etch::id("prismt.cmd.undo");
constexpr uint32_t kCmdRedo           = etch::id("prismt.cmd.redo");
constexpr uint32_t kCmdRedoAlt        = etch::id("prismt.cmd.redo_alt");
constexpr uint32_t kCmdPrevPage       = etch::id("prismt.cmd.prev_page");
constexpr uint32_t kCmdNextPage       = etch::id("prismt.cmd.next_page");
constexpr uint32_t kCmdViewFinal      = etch::id("prismt.cmd.view_final");
constexpr uint32_t kCmdViewRaw        = etch::id("prismt.cmd.view_raw");
constexpr uint32_t kCmdViewClean      = etch::id("prismt.cmd.view_clean");
constexpr uint32_t kCmdViewSplit      = etch::id("prismt.cmd.view_split");
constexpr uint32_t kCmdViewDiff       = etch::id("prismt.cmd.view_diff");
constexpr uint32_t kCmdToggleBoxes    = etch::id("prismt.cmd.toggle_boxes");
constexpr uint32_t kCmdToggleFlow     = etch::id("prismt.cmd.toggle_flow");
constexpr uint32_t kCmdToggleLoupe    = etch::id("prismt.cmd.toggle_loupe");
constexpr uint32_t kCmdToggleDrawBox  = etch::id("prismt.cmd.toggle_draw_box");
constexpr uint32_t kCmdFitZoom        = etch::id("prismt.cmd.fit_zoom");
constexpr uint32_t kCmdRetranslate    = etch::id("prismt.cmd.retranslate_page");
constexpr uint32_t kCmdExportPsd      = etch::id("prismt.cmd.export_psd");
constexpr uint32_t kCmdExportCbz      = etch::id("prismt.cmd.export_cbz");
constexpr uint32_t kCmdExportPng      = etch::id("prismt.cmd.export_png");
constexpr uint32_t kCmdExportBatchPng = etch::id("prismt.cmd.export_batch_png");
constexpr uint32_t kCmdRefresh        = etch::id("prismt.cmd.refresh_bootstrap");
constexpr uint32_t kCmdToggleVfx      = etch::id("prismt.cmd.toggle_vfx");

constexpr uint32_t kThemeSpringId     = etch::id("prismt.theme.blend");

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

etch::Str to_etch_str(const std::string& s) noexcept {
    return etch::Str{s.data(), static_cast<uint32_t>(s.size()), false};
}

std::filesystem::path utf8_to_fs_path(std::string_view s) {
#ifdef _WIN32
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring w(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), needed);
    return std::filesystem::path(std::move(w));
#else
    return std::filesystem::path(s);
#endif
}

std::string fs_path_to_utf8(const std::filesystem::path& p) {
#ifdef _WIN32
    const std::wstring w = p.wstring();
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
#else
    return p.string();
#endif
}

bool is_supported_image_ext(const std::filesystem::path& p) {
    std::string ext = fs_path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".bmp";
}

bool is_supported_drop_ext(const std::filesystem::path& p) {
    if (is_supported_image_ext(p)) return true;
    std::string ext = fs_path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return ext == ".cbz" || ext == ".zip";
}

bool natural_less(std::string_view a, std::string_view b) noexcept {
    size_t ia = 0u;
    size_t ib = 0u;
    while (ia < a.size() && ib < b.size()) {
        const unsigned char ca = static_cast<unsigned char>(a[ia]);
        const unsigned char cb = static_cast<unsigned char>(b[ib]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            size_t za = ia;
            while (za < a.size() && a[za] == '0') ++za;
            size_t zb = ib;
            while (zb < b.size() && b[zb] == '0') ++zb;
            size_t ea = za;
            while (ea < a.size() && std::isdigit(static_cast<unsigned char>(a[ea]))) ++ea;
            size_t eb = zb;
            while (eb < b.size() && std::isdigit(static_cast<unsigned char>(b[eb]))) ++eb;
            const size_t la = ea - za;
            const size_t lb = eb - zb;
            if (la != lb) return la < lb;
            for (size_t k = 0u; k < la; ++k) {
                if (a[za + k] != b[zb + k]) return a[za + k] < b[zb + k];
            }
            if ((ea - ia) != (eb - ib)) return (ea - ia) < (eb - ib);
            ia = ea;
            ib = eb;
        } else {
            const int la = std::tolower(ca);
            const int lb = std::tolower(cb);
            if (la != lb) return la < lb;
            ++ia;
            ++ib;
        }
    }
    return a.size() < b.size();
}

void collect_images_from_folder_impl(
    const std::filesystem::path& dir,
    int depth,
    int max_depth,
    std::vector<std::string>& out)
{
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) return;

    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> subdirs;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        std::error_code e2;
        if (entry.is_regular_file(e2) && is_supported_image_ext(entry.path())) {
            files.push_back(entry.path());
        } else if (depth < max_depth && entry.is_directory(e2)) {
            subdirs.push_back(entry.path());
        }
    }

    auto path_cmp = [](const std::filesystem::path& x, const std::filesystem::path& y) {
        return natural_less(fs_path_to_utf8(x.filename()), fs_path_to_utf8(y.filename()));
    };
    std::sort(files.begin(), files.end(), path_cmp);
    std::sort(subdirs.begin(), subdirs.end(), path_cmp);

    for (const auto& f : files) {
        out.push_back(fs_path_to_utf8(f));
    }
    for (const auto& sub : subdirs) {
        collect_images_from_folder_impl(sub, depth + 1, max_depth, out);
    }
}

std::vector<std::string> collect_images_from_folder(const std::filesystem::path& dir, int max_depth = 2) {
    std::vector<std::string> out;
    collect_images_from_folder_impl(dir, 0, max_depth, out);
    return out;
}

std::string strip_scheme_host_port(std::string_view url) {
    std::string_view s = url;
    if (const size_t pos = s.find("://"); pos != std::string_view::npos) {
        s.remove_prefix(pos + 3u);
    }
    if (const size_t slash = s.find('/'); slash != std::string_view::npos) {
        s = s.substr(0u, slash);
    }
    return s.empty() ? std::string("127.0.0.1:3090") : std::string(s);
}

void populate_demo_raw_dom(PageDomModel& dom) {
    JsonValue root = JsonValue::object();
    root.set("schema_version", 1);
    root.set("width", dom.width);
    root.set("height", dom.height);
    root.set("format_profile", dom.format_profile);
    root.set("target_lang", dom.target_lang);
    root.set("is_color", dom.is_color);
    root.set("is_spread", dom.is_spread);

    JsonValue::Array nodes_arr;
    for (const auto& n : dom.nodes) {
        JsonValue nj = JsonValue::object();
        nj.set("id", n.id);
        nj.set("reading_order", n.reading_order);
        if (n.panel_index.has_value()) nj.set("panel_index", *n.panel_index);
        nj.set("track", text_track_wire_name(n.track));
        nj.set("bbox", JsonValue(JsonValue::Array{n.bbox[0], n.bbox[1], n.bbox[2], n.bbox[3]}));
        nj.set("bubble_kind", n.bubble_kind);
        nj.set("fusion_mode", n.fusion_mode);
        nj.set("restoration_path", n.restoration_path);
        nj.set("speaker_cluster_id", n.speaker_cluster_id);
        nj.set("source_text", n.source_text);
        nj.set("ocr_text", n.source_text);
        nj.set("target_text", n.target_text);
        nj.set("target_segments", JsonValue::array());
        nj.set("char_budget_min", n.char_budget_min);
        nj.set("char_budget_max", n.char_budget_max);
        nj.set("keep_original", n.keep_original);

        JsonValue sj = JsonValue::object();
        sj.set("orientation", n.style.orientation);
        sj.set("font_category", n.style.font_category);
        sj.set("fg_color_rgba", JsonValue(JsonValue::Array{
            n.style.fg_color_rgba[0], n.style.fg_color_rgba[1],
            n.style.fg_color_rgba[2], n.style.fg_color_rgba[3]}));
        sj.set("outline_color_rgba", JsonValue(JsonValue::Array{
            n.style.outline_color_rgba[0], n.style.outline_color_rgba[1],
            n.style.outline_color_rgba[2], n.style.outline_color_rgba[3]}));
        sj.set("outline_width_px", n.style.outline_width_px);
        sj.set("blend_alpha", n.style.blend_alpha);
        sj.set("blend_mode", n.style.blend_mode);
        sj.set("font_weight", normalize_font_weight(n.style.font_weight));
        sj.set("source_font_size_px", n.style.source_font_size_px);
        nj.set("style", std::move(sj));

        JsonValue uj = JsonValue::object();
        uj.set("score", n.uncertainty.score);
        uj.set("needs_review", n.uncertainty.needs_review);
        JsonValue::Array reasons;
        for (const auto& r : n.uncertainty.reasons) reasons.emplace_back(r);
        uj.set("reasons", JsonValue(std::move(reasons)));
        nj.set("uncertainty", std::move(uj));

        nodes_arr.push_back(std::move(nj));
    }
    root.set("nodes", JsonValue(std::move(nodes_arr)));
    dom.raw_dom = std::move(root);
}

bool titlebar_icon_button(
    uint32_t elem_id,
    uint16_t icon_id,
    bool active,
    etch::Color active_accent,
    const MangaPalette& p,
    const char* tooltip) noexcept
{
    const bool hov = etch::hovered(elem_id);
    if (hov) etch::set_cursor(etch::Cursor::Hand);

    etch::begin_box({
        .id = elem_id,
        .width = etch::Sizing::fixed(26.0f),
        .height = etch::Sizing::fixed(26.0f),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = active ? with_alpha(active_accent, p.dark ? 48u : 28u) : etch::Color::transparent(),
        .border_color = active ? active_accent : (hov ? p.border_strong : etch::Color::transparent()),
        .border_width = (active || hov) ? 1.0f : 0.0f,
        .radius = etch::Corners::all(6.0f),
        .focusable = true,
        .continuous_corners = true,
        .hover_background = active ? with_alpha(active_accent, p.dark ? 66u : 42u) : p.subtle_tint,
        .press_scale = 0.94f,
        .transition = etch::SpringSpec::snappy(),
    });
    if (icon_id != etch::kInvalidIcon) {
        etch::icon({
            .icon_id = icon_id,
            .size_px = 14.0f,
            .color = active ? active_accent : (hov ? p.ink : p.ink_secondary),
        });
    }
    etch::end_box();

    if (tooltip && tooltip[0] != '\0') {
        etch::set_tooltip(elem_id, etch::str_cstr(tooltip));
    }
    return etch::clicked(elem_id);
}

}

void StudioState::sync_page_summary_into_catalog(const PageSummary& next_summary) noexcept {
    if (next_summary.id <= 0) return;

    int delta_review = 0;
    int delta_reviewed = 0;
    bool have_old = false;
    PageSummary merged = next_summary;

    for (auto& pg : pages) {
        if (pg.id == next_summary.id) {
            if (merged.work_id <= 0 && pg.work_id > 0) merged.work_id = pg.work_id;
            if (merged.filename.empty() && !pg.filename.empty()) merged.filename = pg.filename;
            if (merged.chapter_title.empty() && !pg.chapter_title.empty()) merged.chapter_title = pg.chapter_title;
            delta_review = (merged.needs_review ? 1 : 0) - (pg.needs_review ? 1 : 0);
            delta_reviewed = (merged.status == "reviewed" ? 1 : 0) - (pg.status == "reviewed" ? 1 : 0);
            pg = merged;
            have_old = true;
            break;
        }
    }

    if (!have_old && active_dom.has_value() && active_dom->summary.id == next_summary.id) {
        const PageSummary& old_s = active_dom->summary;
        if (merged.work_id <= 0 && old_s.work_id > 0) merged.work_id = old_s.work_id;
        if (merged.filename.empty() && !old_s.filename.empty()) merged.filename = old_s.filename;
        if (merged.chapter_title.empty() && !old_s.chapter_title.empty()) merged.chapter_title = old_s.chapter_title;
        delta_review = (merged.needs_review ? 1 : 0) - (old_s.needs_review ? 1 : 0);
        delta_reviewed = (merged.status == "reviewed" ? 1 : 0) - (old_s.status == "reviewed" ? 1 : 0);
        have_old = true;
    }

    if (have_old && (delta_review != 0 || delta_reviewed != 0)) {
        if (merged.work_id > 0) {
            for (auto& w : works) {
                if (w.id == merged.work_id) {
                    w.review_count = std::max(0, w.review_count + delta_review);
                    w.reviewed_count = std::max(0, w.reviewed_count + delta_reviewed);
                    if (!merged.updated_at.empty()) {
                        w.updated_at = merged.updated_at;
                    }
                    break;
                }
            }
        }
        stats.needs_review = std::max(0, stats.needs_review + delta_review);
    }

    if (active_dom.has_value() && active_dom->summary.id == merged.id) {
        active_dom->summary = merged;
    }
}

void StudioState::mark_active_page_reviewed_optimistic() noexcept {
    if (!active_dom.has_value()) return;
    PageDomModel& dom = *active_dom;

    for (auto& node : dom.nodes) {
        node.uncertainty.needs_review = false;
    }
    if (JsonValue* nodes_json = dom.raw_dom.find("nodes"); nodes_json && nodes_json->is_array()) {
        for (auto& nj : nodes_json->as_array()) {
            if (!nj.is_object()) continue;
            JsonValue* uj = nj.find("uncertainty");
            if (!uj || !uj->is_object()) {
                uj = &nj.set("uncertainty", JsonValue::object());
            }
            uj->set("needs_review", false);
        }
    }
    dom.metrics.needs_review_nodes = 0;
    if (JsonValue* mj = dom.raw_dom.find("metrics"); mj && mj->is_object()) {
        mj->set("needs_review_nodes", 0);
    }

    PageSummary next_summary = dom.summary;
    next_summary.needs_review = false;
    next_summary.status = "reviewed";
    if (next_summary.total_nodes == 0 && !dom.nodes.empty()) {
        next_summary.total_nodes = static_cast<int>(dom.nodes.size());
    }
    if (next_summary.id > 0) {
        sync_page_summary_into_catalog(next_summary);
    } else {
        dom.summary = next_summary;
    }
}

void StudioState::remove_page_from_catalog(int64_t page_id) noexcept {
    if (page_id <= 0) return;

    std::optional<PageSummary> removed;
    for (auto it = pages.begin(); it != pages.end(); ++it) {
        if (it->id == page_id) {
            removed = *it;
            pages.erase(it);
            break;
        }
    }
    if (!removed.has_value() && active_dom.has_value() && active_dom->summary.id == page_id) {
        removed = active_dom->summary;
    }

    if (removed.has_value()) {
        if (removed->work_id > 0) {
            for (auto& w : works) {
                if (w.id == removed->work_id) {
                    w.page_count = std::max(0, w.page_count - 1);
                    if (removed->needs_review) {
                        w.review_count = std::max(0, w.review_count - 1);
                    }
                    if (removed->status == "reviewed") {
                        w.reviewed_count = std::max(0, w.reviewed_count - 1);
                    }
                    break;
                }
            }
        }
        stats.pages = std::max(0, stats.pages - 1);
        if (removed->needs_review) {
            stats.needs_review = std::max(0, stats.needs_review - 1);
        }
    }

    if (selected_page_id == page_id) {
        selected_page_id = 0;
        selected_node_idx = -1;
        node_draft.clear();
        undo_stack.clear();
    }
    if (active_dom.has_value() && active_dom->summary.id == page_id) {
        active_dom.reset();
        active_raw_png.clear();
        active_clean_png.clear();
        active_comp_png.clear();
    }
}

void StudioState::remove_work_from_catalog(int64_t work_id) noexcept {
    if (work_id <= 0) return;

    for (auto it = works.begin(); it != works.end(); ++it) {
        if (it->id == work_id) {
            stats.works = std::max(0, stats.works - 1);
            stats.pages = std::max(0, stats.pages - std::max(0, it->page_count));
            stats.needs_review = std::max(0, stats.needs_review - std::max(0, it->review_count));
            works.erase(it);
            break;
        }
    }

    if (selected_work_id == work_id) {
        selected_work_id = 0;
        selected_page_id = 0;
        selected_node_idx = -1;
        pages.clear();
        active_dom.reset();
        active_raw_png.clear();
        active_clean_png.clear();
        active_comp_png.clear();
        node_draft.clear();
        undo_stack.clear();
        personas = WorkPersonas{};
    }
}

StudioApp::~StudioApp() noexcept {
    shutdown();
}

void StudioApp::init(etch::Context* ctx, SDL_Window* window, const LaunchOptions& opts) {
    if (initialized_) return;
    ctx_ = ctx;
    window_ = window;

    state_ = StudioState{};
    state_.headless_mode = (window == nullptr) || !opts.headless_png.empty();
    state_.dark_mode = opts.dark_mode;
    state_.theme_blend = opts.dark_mode ? 1.0f : 0.0f;
    state_.ui_lang = opts.ui_lang;
    state_.view_mode = opts.initial_view;
    state_.right_tab = opts.initial_right_tab;
    state_.left_tab = opts.initial_left_tab;
    state_.settings_draft.active_tab = opts.initial_settings_tab;
    state_.jobs_drawer_open = opts.open_jobs;
    state_.demo_mode = opts.demo_mode;
    state_.repo_root = opts.repo_root;
    state_.server_url = opts.server_url.empty() ? std::string("http://127.0.0.1:3090") : opts.server_url;
    state_.admin_token = !opts.admin_token.empty() ? opts.admin_token : discover_local_admin_token(opts.repo_root);
    copy_str_to_buf(state_.server_url, state_.settings_draft.server_url, sizeof(state_.settings_draft.server_url));
    copy_str_to_buf(state_.admin_token, state_.settings_draft.admin_token, sizeof(state_.settings_draft.admin_token));

    palette_ = state_.dark_mode ? midnight_ink_palette() : sakuga_paper_palette();
    etch::set_theme(to_etch_theme(palette_), ctx_);

    fonts_ = init_studio_fonts(ctx_);
    icons_ = init_studio_icons(ctx_);
    fx_.init(ctx_);
    canvas_.init(ctx_);
    inlay_panels_.init(ctx_, opts.initial_right_tab == RightDockTab::Quality);

    state_.reduced_motion = fx_.reduced_motion();

    apply_locale_strings_();
    register_commands_();

    bridge_.set_endpoint(state_.server_url, state_.admin_token);
    if (opts.demo_mode) {
        load_demo_workspace();
    } else {
        bridge_.start(ctx_, !state_.headless_mode);
        if (opts.autostart_daemon && is_local_server_url(state_.server_url)) {
            state_.daemon_launching = true;
            state_.daemon_launch_failed = false;
            state_.daemon_launch_error.clear();
            state_.daemon_launch_elapsed_s = 0.0f;
            state_.daemon_retry_accum_s = 0.0f;
            bridge_.ensure_local_daemon(state_.repo_root, state_.server_url, 80);
        }
        bridge_.refresh_bootstrap();
    }

    if (opts.open_palette) {
        open_modal(ActiveModal::CommandPalette);
    } else if (opts.initial_modal != ActiveModal::None) {
        open_modal(opts.initial_modal);
    }

    initialized_ = true;
}

void StudioApp::shutdown() {
    if (!initialized_) return;
    bridge_.stop();
    (void)bridge_.poll_events(1024u);
    managed_daemon_.terminate();
    inlay_panels_.shutdown();
    canvas_.shutdown(ctx_);
    fx_.shutdown(ctx_);
    ctx_ = nullptr;
    window_ = nullptr;
    initialized_ = false;
}

void StudioApp::apply_locale_strings_() noexcept {
    if (!ctx_) return;
    const bool zh = (state_.ui_lang == UiLang::Zh);
    etch::set_locale(ctx_, zh ? etch::str_lit("zh-CN") : etch::str_lit("en-US"));
    etch::UiStringsDesc ui = {};
    if (zh) {
        ui.cut = etch::str_lit("剪切");
        ui.copy = etch::str_lit("复制");
        ui.paste = etch::str_lit("粘贴");
        ui.select_all = etch::str_lit("全选");
        ui.undo = etch::str_lit("撤销");
        ui.redo = etch::str_lit("重做");
        ui.on = etch::str_lit("开");
        ui.off = etch::str_lit("关");
        ui.increase = etch::str_lit("增加");
        ui.decrease = etch::str_lit("减少");
    } else {
        ui.cut = etch::str_lit("Cut");
        ui.copy = etch::str_lit("Copy");
        ui.paste = etch::str_lit("Paste");
        ui.select_all = etch::str_lit("Select All");
        ui.undo = etch::str_lit("Undo");
        ui.redo = etch::str_lit("Redo");
        ui.on = etch::str_lit("On");
        ui.off = etch::str_lit("Off");
        ui.increase = etch::str_lit("Increase");
        ui.decrease = etch::str_lit("Decrease");
    }
    etch::set_ui_strings(ctx_, ui);
    inlay_panels_.set_locale(state_.ui_lang);
}

void StudioApp::refresh_local_token_if_needed_() {
    if (state_.demo_mode || !is_local_server_url(state_.server_url)) return;
    if (!state_.admin_token.empty()) return;
    const std::string discovered = discover_local_admin_token(state_.repo_root);
    if (!discovered.empty()) {
        state_.admin_token = discovered;
        copy_str_to_buf(state_.admin_token, state_.settings_draft.admin_token, sizeof(state_.settings_draft.admin_token));
        bridge_.set_endpoint(state_.server_url, state_.admin_token);
    }
}

void StudioApp::load_demo_workspace() {
    state_.demo_mode = true;
    state_.daemon_online = false;
    state_.sse_connected = false;
    state_.sse_status_text = "Demo";

    state_.health = HealthInfo{};
    state_.health.engine_connected = true;
    state_.health.device = "auto";
    state_.health.active_device = "cuda:0";
    state_.health.max_concurrency = 2;
    state_.health.llm_configured = true;
    state_.health.llm_model = "gpt-4.1-mini";
    state_.health.llm_vision = true;
    state_.health.llm_reasoning_effort = "medium";
    state_.health.default_target_lang = "zh-CN";
    state_.health.gpu_name = "RTX 4090 (24GB)";
    state_.health.vram_total_mb = 24564;
    state_.health.cuda_available = true;

    state_.stats = StoreStats{};
    state_.stats.works = 3;
    state_.stats.pages = 46;
    state_.stats.needs_review = 2;
    state_.stats.characters = 8;
    state_.stats.glossary_size = 19;

    state_.works = {
        Work{
            .id = 1,
            .title = "プリズム戦線 · Prism Frontline",
            .source_lang = "ja",
            .target_lang = "zh-CN",
            .format_profile = "manga_rtl",
            .page_count = 18,
            .review_count = 1,
            .reviewed_count = 17,
            .chapter_count = 2,
            .cover_page_id = 101,
            .updated_at = "2026-12-06T13:50:00Z",
        },
        Work{
            .id = 2,
            .title = "星屑クロニクル · Stardust Chronicle",
            .source_lang = "ja",
            .target_lang = "zh-CN",
            .format_profile = "manga_rtl",
            .page_count = 16,
            .review_count = 1,
            .reviewed_count = 15,
            .chapter_count = 2,
            .cover_page_id = 201,
            .updated_at = "2026-12-05T20:15:00Z",
        },
        Work{
            .id = 3,
            .title = "白銀の境界線 · Silver Horizon",
            .source_lang = "ko",
            .target_lang = "zh-CN",
            .format_profile = "webtoon",
            .page_count = 12,
            .review_count = 0,
            .reviewed_count = 12,
            .chapter_count = 1,
            .cover_page_id = 301,
            .updated_at = "2026-12-04T18:40:00Z",
        },
    };

    state_.pages = {
        PageSummary{
            .id = 101, .work_id = 1, .chapter_title = "第01話 · プリズム覚醒",
            .page_index = 0, .filename = "sakuga_demo_001.png",
            .width = 768, .height = 1080, .format_profile = "manga_rtl",
            .status = "translated", .needs_review = true, .total_nodes = 4,
            .bit_exact_unmasked_ratio = 1.0, .updated_at = "2026-12-06T13:50:00Z",
        },
        PageSummary{
            .id = 102, .work_id = 1, .chapter_title = "第01話 · プリズム覚醒",
            .page_index = 1, .filename = "sakuga_demo_002.png",
            .width = 768, .height = 1080, .format_profile = "manga_rtl",
            .status = "reviewed", .needs_review = false, .total_nodes = 5,
            .bit_exact_unmasked_ratio = 1.0, .updated_at = "2026-12-06T13:49:00Z",
        },
        PageSummary{
            .id = 103, .work_id = 1, .chapter_title = "第01話 · プリズム覚醒",
            .page_index = 2, .filename = "sakuga_demo_003.png",
            .width = 768, .height = 1080, .format_profile = "manga_rtl",
            .status = "reviewed", .needs_review = false, .total_nodes = 6,
            .bit_exact_unmasked_ratio = 1.0, .updated_at = "2026-12-06T13:48:00Z",
        },
        PageSummary{
            .id = 104, .work_id = 1, .chapter_title = "第02話 · 網点結界",
            .page_index = 3, .filename = "sakuga_demo_004.png",
            .width = 768, .height = 1080, .format_profile = "manga_rtl",
            .status = "reviewed", .needs_review = false, .total_nodes = 3,
            .bit_exact_unmasked_ratio = 1.0, .updated_at = "2026-12-06T13:45:00Z",
        },
    };

    state_.selected_work_id = 1;
    state_.selected_page_id = 101;
    state_.selected_node_idx = 0;

    PageDomModel dom = MangaCanvas::make_demo_dom();
    dom.nodes[0].char_budget_min = 6;
    dom.nodes[0].char_budget_max = 16;
    dom.nodes[1].char_budget_min = 5;
    dom.nodes[1].char_budget_max = 10;
    dom.nodes[2].char_budget_min = 10;
    dom.nodes[2].char_budget_max = 22;
    dom.nodes[3].char_budget_min = 3;
    dom.nodes[3].char_budget_max = 8;
    populate_demo_raw_dom(dom);
    state_.active_dom = std::move(dom);

    if (ctx_) {
        canvas_.set_synthetic_demo_page(ctx_);
        canvas_.set_split_pos(0.50f);
    }

    state_.personas = WorkPersonas{};
    state_.personas.characters = {
        Character{.id = 1, .work_id = 1, .cluster_key = "spk_0", .name_raw = "アキラ", .name_target = "明", .first_person = "俺", .speech_style = "决断・锋利"},
        Character{.id = 2, .work_id = 1, .cluster_key = "spk_1", .name_raw = "ユナ", .name_target = "由奈", .first_person = "私", .speech_style = "细腻・关切"},
        Character{.id = 3, .work_id = 1, .cluster_key = "spk_2", .name_raw = "レイ", .name_target = "零", .first_person = "僕", .speech_style = "冷静・理性"},
    };
    state_.personas.relations = {
        CharacterRelation{.work_id = 1, .from_char_id = 2, .to_char_id = 1, .honorific_target = "前辈", .register_note = "搭档"},
        CharacterRelation{.work_id = 1, .from_char_id = 1, .to_char_id = 3, .honorific_target = "零", .register_note = "对手"},
    };
    state_.personas.glossary = {
        GlossaryTerm{.id = 1, .work_id = 1, .source_term = "境界線", .target_term = "边界线", .ruby_override = "ボーダー"},
        GlossaryTerm{.id = 2, .work_id = 1, .source_term = "網点結界", .target_term = "网点结界", .ruby_override = "トーン"},
        GlossaryTerm{.id = 3, .work_id = 1, .source_term = "プリズム核", .target_term = "棱镜核", .ruby_override = "コア"},
        GlossaryTerm{.id = 4, .work_id = 1, .source_term = "残響斬", .target_term = "残响斩", .ruby_override = ""},
    };

    state_.builtin_sources = {
        BuiltinSourceKind{.kind = "mangadex", .name = "MangaDex", .base_url = "https://api.mangadex.org", .description = "MangaDex v5 Catalog"},
        BuiltinSourceKind{.kind = "opds", .name = "OPDS / Komga", .base_url = "http://127.0.0.1:25600/opds", .description = "Self-hosted OPDS"},
        BuiltinSourceKind{.kind = "direct", .name = "Direct URLs", .base_url = "", .description = "Direct gallery / CBZ URL"},
    };
    state_.sources = {
        ComicSource{.id = 1, .name = "Local Komga Library", .kind = "opds", .base_url = "http://127.0.0.1:25600/opds/v1.2/catalog", .default_profile = "manga_rtl"},
    };

    JobSnapshot running;
    running.id = "job_demo_active";
    running.version = 14u;
    running.status = "running";
    running.source_kind = "upload";
    running.work_title = "プリズム戦線 · Prism Frontline";
    running.chapter_title = "第02話 · 網点結界";
    running.work_id = 1;
    running.total_units = 4;
    running.downloaded_units = 4;
    running.completed_units = 2;
    running.current_stage = "translating";
    running.current_file = "sakuga_demo_003.png";
    running.message = "Narrative compiler batch 1/2 · injecting 8 personas & 19 glossary terms";
    running.avg_page_ms = 1420;
    running.eta_ms = 2840;
    running.elapsed_ms = 3180;
    running.units = {
        JobUnitState{.index = 0, .filename = "001.png", .page_id = 101, .stage = "page_done"},
        JobUnitState{.index = 1, .filename = "002.png", .page_id = 102, .stage = "page_done"},
        JobUnitState{.index = 2, .filename = "003.png", .page_id = 103, .stage = "translating"},
        JobUnitState{.index = 3, .filename = "004.png", .page_id = 104, .stage = "queued"},
    };
    running.logs = {
        JobLogEntry{.at = "13:50:01", .stage = "analyzing", .filename = "001.png", .level = "info", .message = "SWT + Levin matting solved 4 bubbles · Halftone FFT preserved 694,820 px (L_inf == 0)"},
        JobLogEntry{.at = "13:50:02", .stage = "rendering", .filename = "001.png", .level = "ok", .message = "Knuth-Plass SDF vertical typesetting finished in 6.4 ms · bit-exact seal verified"},
        JobLogEntry{.at = "13:50:03", .stage = "analyzing", .filename = "002.png", .level = "info", .message = "2-GMM BIC stripped 3 furigana pairs · reading-order DAG verified"},
        JobLogEntry{.at = "13:50:04", .stage = "translating", .filename = "003.png", .level = "info", .message = "OpenAI JSON batch (gpt-4.1-mini, vision=on) · sliding chapter window active"},
        JobLogEntry{.at = "13:50:04", .stage = "translating", .filename = "003.png", .level = "warn", .message = "Node #2 SDF budget tight (10 chars) -> applying secondary compression pass"},
    };

    JobSnapshot recent_done;
    recent_done.id = "job_demo_prev";
    recent_done.version = 9u;
    recent_done.status = "completed";
    recent_done.source_kind = "mangadex";
    recent_done.work_title = "星屑クロニクル · Stardust Chronicle";
    recent_done.chapter_title = "第04話";
    recent_done.work_id = 2;
    recent_done.total_units = 16;
    recent_done.completed_units = 16;
    recent_done.avg_page_ms = 1280;
    recent_done.elapsed_ms = 20480;

    state_.active_job = running;
    state_.jobs = {running, recent_done};

    SettingsBundle demo_bundle;
    demo_bundle.settings.device = "auto";
    demo_bundle.settings.max_concurrency = 2;
    demo_bundle.settings.llm_max_concurrency = 8;
    demo_bundle.settings.target_lang = "zh-CN";
    demo_bundle.settings.llm_base_url = "https://api.openai.com/v1";
    demo_bundle.settings.llm_model = "gpt-4.1-mini";
    demo_bundle.settings.llm_reasoning_effort = "omit";
    demo_bundle.settings.llm_timeout_seconds = 240;
    demo_bundle.settings.llm_vision = true;
    demo_bundle.settings.llm_source_prepass = true;
    demo_bundle.settings.llm_vision_audit = false;
    demo_bundle.settings.preserve_art_text = false;
    demo_bundle.settings.llm_batch_size = 32;
    demo_bundle.llm_api_key_set = true;
    demo_bundle.llm_api_key_masked = "sk-****7f9a";
    demo_bundle.engine_managed = true;
    demo_bundle.engine_connected = true;
    demo_bundle.llm_configured = true;
    demo_bundle.settings_file = "data/settings.json";
    demo_bundle.local_presets = {
        ModelPreset{.provider = "openai", .model_id = "gpt-4.1-mini", .display_name = "GPT-4.1 Mini (Vision)", .base_url = "https://api.openai.com/v1", .supports_vision = true, .has_api_key = true},
        ModelPreset{.provider = "deepseek", .model_id = "deepseek-chat", .display_name = "DeepSeek V3", .base_url = "https://api.deepseek.com/v1", .supports_vision = false, .has_api_key = true},
    };
    state_.settings_draft.sync_from_bundle(demo_bundle);

    state_.setup_status = SetupStatus{};
    state_.setup_status.ready = true;
    state_.setup_status.runtime_ready = true;
    state_.setup_status.models_ready = true;
    state_.setup_status.cuda_available = true;
    state_.setup_status.recommended_profile = "cuda";
    state_.setup_status.active_profile = "cuda";
    state_.setup_status.models = {
        SetupModelStatus{.id = "ctd", .name = "Comic Text Detector", .ready = true, .required = true},
        SetupModelStatus{.id = "lama", .name = "AnimeMangaInpainting (LaMa)", .ready = true, .required = true},
        SetupModelStatus{.id = "manga_ocr", .name = "manga-ocr-nar-small", .ready = true, .required = true},
    };
    state_.setup_loaded = true;
    state_.undo_stack.clear();

    sync_node_draft_if_needed_();
    inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, state_.ui_lang);
    if (inlay_panels_.quality_surface() != nullptr || state_.right_tab == RightDockTab::Quality) {
        inlay_panels_.ensure_quality_surface();
        inlay_panels_.sync_quality_state(state_.active_dom ? &(*state_.active_dom) : nullptr, state_.health, state_.stats, state_.setup_status, state_.setup_loaded, palette_, state_.ui_lang);
    }
}

void StudioApp::trigger_demo_burst(const char* custom_sfx) noexcept {
    const etch::Vec2 vp = state_.viewport;
    const etch::Rect cb = etch::element_bounds(etch::id("prismt_manga_stage_canvas"));
    const etch::Vec2 pos = (cb.w > 40.0f && cb.h > 40.0f)
        ? etch::Vec2{cb.x + cb.w * 0.50f, cb.y + cb.h * 0.48f}
        : etch::Vec2{vp.x * 0.48f, vp.y * 0.48f};
    fx_.trigger(SakugaBurstKind::CommitImpact, pos, vp, palette_, custom_sfx ? custom_sfx : "ドン!");
    canvas_.trigger_scan_sweep();
    canvas_.trigger_border_flash();
}

void StudioApp::open_modal(ActiveModal modal) noexcept {
    state_.active_modal = modal;
    if (modal == ActiveModal::CommandPalette) {
        state_.palette_state.query[0] = '\0';
        state_.palette_state.selected_row = 0;
        state_.palette_state.focus_input_next = true;
    } else if (modal == ActiveModal::Settings) {
        refresh_local_token_if_needed_();
        copy_str_to_buf(state_.server_url, state_.settings_draft.server_url, sizeof(state_.settings_draft.server_url));
        copy_str_to_buf(state_.admin_token, state_.settings_draft.admin_token, sizeof(state_.settings_draft.admin_token));
        if (!state_.demo_mode) {
            bridge_.fetch_settings();
            bridge_.fetch_setup_status();
        }
    } else if (modal == ActiveModal::About) {
        if (!state_.demo_mode && !state_.update_check.checked && !state_.checking_update) {
            trigger_update_check_(false);
        }
    }
    if (ctx_) etch::request_redraw(ctx_);
}

void StudioApp::close_modal() noexcept {
    if (state_.active_modal != ActiveModal::None) {
        state_.active_modal = ActiveModal::None;
        if (ctx_) etch::request_redraw(ctx_);
    }
}

void StudioApp::set_view_mode(StageViewMode mode, bool trigger_fx) noexcept {
    if (state_.view_mode == mode) return;
    state_.view_mode = mode;
    if (trigger_fx) {
        const etch::Rect cb = etch::element_bounds(etch::id("prismt_manga_stage_canvas"));
        const etch::Vec2 center = (cb.w > 10.0f)
            ? etch::Vec2{cb.x + cb.w * 0.5f, cb.y + cb.h * 0.5f}
            : etch::Vec2{state_.viewport.x * 0.5f, state_.viewport.y * 0.5f};
        if (mode == StageViewMode::Split) {
            fx_.trigger(SakugaBurstKind::SlashSwitch, center, state_.viewport, palette_, "シュッ!");
            canvas_.trigger_scan_sweep();
        } else if (mode == StageViewMode::OpticalDiff) {
            canvas_.trigger_scan_sweep();
            fx_.trigger(SakugaBurstKind::ClickSpark, center, state_.viewport, palette_, "L∞=0");
        }
    }
    if (ctx_) etch::request_redraw(ctx_);
}

void StudioApp::toggle_theme() noexcept {
    state_.dark_mode = !state_.dark_mode;
    const etch::Vec2 center = {state_.viewport.x * 0.5f, 38.0f};
    fx_.trigger(SakugaBurstKind::ClickSpark, center, state_.viewport,
                state_.dark_mode ? midnight_ink_palette() : sakuga_paper_palette());
    if (ctx_) etch::request_redraw(ctx_);
}

void StudioApp::set_language(UiLang lang, bool trigger_fx) noexcept {
    if (state_.ui_lang == lang) return;
    state_.ui_lang = lang;
    apply_locale_strings_();
    if (trigger_fx) {
        const etch::Rect tb = etch::element_bounds(etch::id("prismt_tb_lang"));
        const etch::Vec2 origin = (tb.w > 1.0f && tb.h > 1.0f)
            ? etch::Vec2{tb.x + tb.w * 0.5f, tb.y + tb.h * 0.5f}
            : etch::Vec2{state_.viewport.x - 160.0f, 19.0f};
        fx_.trigger(SakugaBurstKind::ClickSpark, origin, state_.viewport, palette_);
    }
    if (ctx_) etch::request_redraw(ctx_);
}

void StudioApp::toggle_language() noexcept {
    set_language(state_.ui_lang == UiLang::Zh ? UiLang::En : UiLang::Zh, true);
}

int32_t StudioApp::next_wait_timeout_ms() const noexcept {
    const int32_t surf_ms = inlay_panels_.quality_surface()
        ? inlay_surface_next_timer_ms(inlay_panels_.quality_surface())
        : -1;
    const float target_blend = state_.dark_mode ? 1.0f : 0.0f;
    const bool theme_animating = std::fabs(state_.theme_blend - target_blend) > 0.002f;
    const bool job_scanning = is_canvas_busy_for_active_job(state_);
    const bool has_live_job = state_.active_job.has_value() &&
                              (state_.active_job->status == "running" || state_.active_job->status == "queued");
    const bool bg_polling = state_.setup_status.installing ||
                            (state_.daemon_launching && !state_.daemon_online) ||
                            (has_live_job && (!state_.sse_connected || state_.jobs_drawer_open));

    if (fx_.is_active() || !state_.toasts.empty() || theme_animating || job_scanning) {
        if (surf_ms >= 0 && surf_ms < 16) return surf_ms;
        return 16;
    }
    if (bg_polling) {
        if (surf_ms >= 0 && surf_ms < 250) return surf_ms;
        return 250;
    }
    return surf_ms;
}

const std::vector<StudioApp::BilingualCommandMeta>& StudioApp::command_catalog() {
    static const std::vector<BilingualCommandMeta> kCatalog = {
        {kCmdPalette,        "palette.open",     "打开命令面板",                  "工作区", "Open Command Palette",              "Workspace", etch::Mod_Primary, SDLK_K, true,  false},
        {kCmdPaletteAlt,     "palette.open_alt", "命令面板（全部命令）",            "工作区", "Command Palette (All Commands)",    "Workspace", static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_P, true, true},
        {kCmdImport,         "import.open",      "导入并翻译漫画...",             "文件",   "Import & Translate Manga...",       "File",      etch::Mod_Primary, SDLK_O, true,  false},
        {kCmdSettings,       "settings.open",    "打开工作室与模型设置",            "工作区", "Open Studio & LLM Settings",        "Workspace", etch::Mod_Primary, SDLK_COMMA, true, false},
        {kCmdAbout,          "about.open",       "关于 Prism-T",                  "帮助",   "About Prism-T",                     "Help",      etch::Mod_None, 0u, true, false},
        {kCmdCheckUpdate,    "update.check",     "检查更新",                      "帮助",   "Check for Updates",                 "Help",      etch::Mod_None, 0u, true, false},
        {kCmdToggleLang,     "ui.toggle_lang",   "切换界面语言（简体中文 / English）","界面", "Switch UI Language (Chinese / English)","Interface", static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_G, true, false},
        {kCmdToggleLeft,     "dock.left",        "显示 / 隐藏左侧作品与页面栏",     "视图",   "Toggle Works & Pages Left Dock",    "View",      etch::Mod_Primary, SDLK_B, true,  false},
        {kCmdToggleRight,    "dock.right",       "显示 / 隐藏右侧检查器栏",         "视图",   "Toggle Right Inspector Dock",       "View",      etch::Mod_Primary, SDLK_I, true,  false},
        {kCmdToggleJobs,     "drawer.jobs",      "显示 / 隐藏任务管线与实时日志",    "视图",   "Toggle Jobs & Activity Drawer",     "View",      etch::Mod_Primary, SDLK_J, true,  false},
        {kCmdToggleTheme,    "theme.toggle",     "切换浅色作画纸 / 午夜墨黑主题",   "外观",   "Switch Sakuga Paper / Midnight Ink","Theme",     static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_L, true, false},
        {kCmdCommitRerender, "node.commit",      "提交气泡修改并重渲 Z1",          "排版",   "Commit Bubble Edit & Re-Render Z1", "Typeset",   etch::Mod_Primary, SDLK_RETURN, true, false},
        {kCmdUndo,           "edit.undo",        "撤销页面编辑",                  "编辑",   "Undo Page Edit",                    "Edit",      etch::Mod_Primary, SDLK_Z, false, false},
        {kCmdRedo,           "edit.redo",        "重做页面编辑",                  "编辑",   "Redo Page Edit",                    "Edit",      static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_Z, false, false},
        {kCmdRedoAlt,        "edit.redo_alt",    "重做页面编辑",                  "编辑",   "Redo Page Edit",                    "Edit",      etch::Mod_Primary, SDLK_Y, false, true},

        {kCmdPrevPage,       "page.prev",        "切换至上一页",                   "舞台",   "Previous Manga Page",               "Stage",     etch::Mod_None, SDLK_LEFTBRACKET,  false, false},
        {kCmdNextPage,       "page.next",        "切换至下一页",                   "舞台",   "Next Manga Page",                   "Stage",     etch::Mod_None, SDLK_RIGHTBRACKET, false, false},
        {kCmdViewFinal,      "stage.view_final", "舞台视图：成图预览",              "舞台",   "Stage View: Final Composite",       "Stage",     etch::Mod_None, SDLK_1, false, false},
        {kCmdViewRaw,        "stage.view_raw",   "舞台视图：原图对照",              "舞台",   "Stage View: Raw Source",            "Stage",     etch::Mod_None, SDLK_2, false, false},
        {kCmdViewClean,      "stage.view_clean", "舞台视图：去字底图 (Z0)",         "舞台",   "Stage View: Clean Z0 Plate",        "Stage",     etch::Mod_None, SDLK_3, false, false},
        {kCmdViewSplit,      "stage.view_split", "舞台视图：斜切对比幕帘",          "舞台",   "Stage View: Split Curtain",         "Stage",     etch::Mod_None, SDLK_4, false, false},
        {kCmdViewDiff,       "stage.view_diff",  "舞台视图：像素差异检查 (L_inf)",  "舞台",   "Stage View: Optical Diff (L_inf)",  "Stage",     etch::Mod_None, SDLK_5, false, false},
        {kCmdToggleBoxes,    "stage.boxes",      "显示 / 隐藏气泡边界框",           "舞台",   "Toggle Bubble Overlay Boxes",       "Stage",     etch::Mod_None, SDLK_B, false, false},
        {kCmdToggleFlow,     "stage.flow",       "显示 / 隐藏阅读顺序流",           "舞台",   "Toggle Reading-Order Flow",         "Stage",     etch::Mod_None, SDLK_F, false, false},
        {kCmdToggleLoupe,    "stage.loupe",      "开启 / 关闭光学像素放大镜",       "舞台",   "Toggle Optical Pixel Loupe",        "Stage",     etch::Mod_None, SDLK_Z, false, false},
        {kCmdToggleDrawBox,  "stage.draw_box",   "手动框选新建文本节点",            "舞台",   "Draw New Manual Text Box",          "Stage",     etch::Mod_None, SDLK_N, false, false},
        {kCmdFitZoom,        "stage.fit",        "画面缩放适应视口",                "舞台",   "Fit Manga Page to Viewport",        "Stage",     etch::Mod_None, SDLK_0, false, false},

        {kCmdRetranslate,    "page.retranslate", "使用 LLM 重新翻译当前页",         "翻译",   "Retranslate Active Page with LLM",  "Translate", etch::Mod_None, 0u, false, false},
        {kCmdExportPng,      "export.png",       "保存当前成图 (.png)",             "导出",   "Save Rendered Composite (.png)",    "Export",    etch::Mod_None, 0u, false, false},
        {kCmdExportPsd,      "export.psd",       "导出分层 Photoshop (.psd)",      "导出",   "Export Layered Photoshop (.psd)",   "Export",    etch::Mod_None, 0u, false, false},
        {kCmdExportBatchPng, "export.batch_png", "批量导出当前作品 PNG 文件夹...",   "导出",   "Batch Export Work PNGs to Folder...","Export",   etch::Mod_None, 0u, false, false},
        {kCmdExportCbz,      "export.cbz",       "导出当前作品归档 (.cbz)",         "导出",   "Export Active Work Archive (.cbz)", "Export",    etch::Mod_None, 0u, false, false},
        {kCmdRefresh,        "daemon.refresh",   "刷新作品库与引擎状态",             "服务",   "Refresh Catalog & Engine Status",   "Service",   etch::Mod_None, 0u, false, false},
        {kCmdToggleVfx,      "vfx.toggle",       "开启 / 关闭界面动效",             "外观",   "Toggle UI Animations",              "Theme",     etch::Mod_None, 0u, false, false},
    };
    return kCatalog;
}

void StudioApp::register_commands_() {
    if (!ctx_) return;
    for (const auto& cmd : command_catalog()) {
        etch::register_command(ctx_, etch::CommandDesc{
            .id = cmd.id,
            .name = etch::str_cstr(cmd.name),
            .title = etch::str_cstr(cmd.title_en),
            .category = etch::str_cstr(cmd.category_en),
            .shortcut_mods = cmd.shortcut_mods,
            .shortcut_keycode = cmd.shortcut_keycode,
            .enabled = true,
            .allow_when_typing = cmd.allow_when_typing,
        });
    }
}

void StudioApp::execute_command_id_(uint32_t cmd_id) {
    switch (cmd_id) {
        case kCmdPalette:
        case kCmdPaletteAlt:
            if (state_.active_modal == ActiveModal::CommandPalette) close_modal();
            else open_modal(ActiveModal::CommandPalette);
            break;
        case kCmdImport:
            open_modal(ActiveModal::ImportTranslate);
            break;
        case kCmdSettings:
            open_modal(ActiveModal::Settings);
            break;
        case kCmdAbout:
            open_modal(ActiveModal::About);
            break;
        case kCmdCheckUpdate:
            trigger_update_check_(true);
            break;
        case kCmdToggleLeft:
            state_.left_dock_open = !state_.left_dock_open;
            canvas_.reset_fit();
            break;
        case kCmdToggleRight:
            state_.right_dock_open = !state_.right_dock_open;
            canvas_.reset_fit();
            break;
        case kCmdToggleJobs:
            state_.jobs_drawer_open = !state_.jobs_drawer_open;
            canvas_.reset_fit();
            break;
        case kCmdToggleTheme:
            toggle_theme();
            break;
        case kCmdToggleLang:
            toggle_language();
            break;
        case kCmdCommitRerender:
            commit_node_edit_(false, true);
            break;
        case kCmdUndo:
            if (state_.active_modal == ActiveModal::None) undo_page_edit_();
            break;
        case kCmdRedo:
        case kCmdRedoAlt:
            if (state_.active_modal == ActiveModal::None) redo_page_edit_();
            break;
        case kCmdPrevPage:
            if (state_.active_modal == ActiveModal::None) step_page_(-1);
            break;
        case kCmdNextPage:
            if (state_.active_modal == ActiveModal::None) step_page_(+1);
            break;
        case kCmdViewFinal:
            if (state_.active_modal == ActiveModal::None) set_view_mode(StageViewMode::Final);
            break;
        case kCmdViewRaw:
            if (state_.active_modal == ActiveModal::None) set_view_mode(StageViewMode::Raw);
            break;
        case kCmdViewClean:
            if (state_.active_modal == ActiveModal::None) set_view_mode(StageViewMode::CleanZ0);
            break;
        case kCmdViewSplit:
            if (state_.active_modal == ActiveModal::None) set_view_mode(StageViewMode::Split);
            break;
        case kCmdViewDiff:
            if (state_.active_modal == ActiveModal::None) set_view_mode(StageViewMode::OpticalDiff);
            break;
        case kCmdToggleBoxes:
            if (state_.active_modal == ActiveModal::None) state_.show_boxes = !state_.show_boxes;
            break;
        case kCmdToggleFlow:
            if (state_.active_modal == ActiveModal::None) state_.show_flow_dag = !state_.show_flow_dag;
            break;
        case kCmdToggleLoupe:
            if (state_.active_modal == ActiveModal::None) state_.loupe_enabled = !state_.loupe_enabled;
            break;
        case kCmdToggleDrawBox:
            if (state_.active_modal == ActiveModal::None) {
                state_.tool = (state_.tool == CanvasTool::DrawBox) ? CanvasTool::Select : CanvasTool::DrawBox;
            }
            break;
        case kCmdFitZoom:
            if (state_.active_modal == ActiveModal::None) canvas_.reset_fit();
            break;
        case kCmdRetranslate:
            retranslate_active_page_();
            break;
        case kCmdExportPsd:
            start_export_dialog_(PendingDialogKind::SavePsd);
            break;
        case kCmdExportCbz:
            start_export_dialog_(PendingDialogKind::SaveCbz);
            break;
        case kCmdExportPng:
            start_export_dialog_(PendingDialogKind::SaveCompositePng);
            break;
        case kCmdExportBatchPng:
            start_export_dialog_(PendingDialogKind::BatchExportFolder);
            break;
        case kCmdRefresh:
            if (!state_.demo_mode) {
                refresh_local_token_if_needed_();
                bridge_.refresh_bootstrap();
                push_toast_(tr_cstr(state_.ui_lang, "正在同步服务", "Syncing Service"),
                            tr_cstr(state_.ui_lang, "正在刷新作品库、统计与引擎状态", "Refreshing works, stats, and engine status"),
                            ToastLevel::Info, 2.5f);
            }
            break;
        case kCmdToggleVfx:
            state_.vfx_enabled = !state_.vfx_enabled;
            fx_.set_enabled(state_.vfx_enabled);
            break;
        default:
            break;
    }
}

void StudioApp::handle_triggered_commands_() {
    for (int guard = 0; guard < 8; ++guard) {
        const uint32_t cid = etch::poll_triggered_command(ctx_);
        if (cid == 0u) break;
        execute_command_id_(cid);
    }

    if (etch::consume_key_pressed(SDLK_ESCAPE)) {
        if (state_.active_modal != ActiveModal::None) {
            close_modal();
        } else if (state_.work_rename.work_id != 0) {
            state_.work_rename.work_id = 0;
        } else if (state_.tool == CanvasTool::DrawBox) {
            state_.tool = CanvasTool::Select;
        }
    }
}

std::string StudioApp::format_shortcut_hint_(uint16_t mods, uint32_t keycode) const {
    if (keycode == 0u) return {};
    std::string out;
    if (mods & etch::Mod_Primary) out += "Ctrl+";
    if (mods & etch::Mod_Shift)   out += "Shift+";
    if (mods & etch::Mod_Alt)     out += "Alt+";
    switch (keycode) {
        case SDLK_RETURN:       out += "Enter"; break;
        case SDLK_ESCAPE:       out += "Esc"; break;
        case SDLK_COMMA:        out += ","; break;
        case SDLK_LEFTBRACKET:  out += "["; break;
        case SDLK_RIGHTBRACKET: out += "]"; break;
        case SDLK_F12:          out += "F12"; break;
        default:
            if (keycode >= 'a' && keycode <= 'z') {
                out.push_back(static_cast<char>(keycode - 'a' + 'A'));
            } else if (keycode >= '0' && keycode <= '9') {
                out.push_back(static_cast<char>(keycode));
            }
            break;
    }
    return out;
}

void StudioApp::drain_daemon_events_() {
    const auto events = bridge_.poll_events(64u);
    for (auto ev : events) {
        handle_daemon_event_(std::move(ev));
    }
}

void StudioApp::handle_daemon_event_(DaemonEvent&& ev) {
    const etch::Vec2 vp_center = {state_.viewport.x * 0.5f, state_.viewport.y * 0.5f};
    const UiLang lang = state_.ui_lang;

    std::visit(Overloaded{
        [&](LocalDaemonReadyPayload& p) {
            if (!ev.ok) {
                state_.daemon_launching = false;
                state_.daemon_launch_failed = true;
                state_.daemon_launch_error = ev.error;
                if (!state_.headless_mode) {
                    push_toast_(tr_cstr(lang, "服务启动失败", "Service Launch Failed"), ev.error, ToastLevel::Error);
                }
                return;
            }
            if (p.process) {
                managed_daemon_ = std::move(*p.process);
            }
            if (p.launched && !state_.daemon_online) {
                state_.daemon_launching = true;
                state_.daemon_launch_failed = false;
                state_.daemon_launch_error.clear();
                state_.daemon_retry_accum_s = 0.0f;
                bridge_.refresh_bootstrap();
            }
        },
        [&](BootstrapLoadedPayload& p) {
            state_.daemon_online = ev.ok;
            if (!ev.ok) {
                state_.sse_status_text = tr_cstr(lang, "服务启动中", "Service Offline");
                if (!state_.headless_mode && !state_.daemon_launching && state_.works.empty()) {
                    push_toast_(tr_cstr(lang, "本地服务未连接", "Local Service Offline"), ev.error, ToastLevel::Warn, 4.5f);
                }
                return;
            }
            state_.daemon_launching = false;
            state_.daemon_launch_failed = false;
            state_.daemon_launch_error.clear();
            refresh_local_token_if_needed_();

            state_.health = std::move(p.health);
            state_.stats = p.stats;
            state_.works = std::move(p.works);
            state_.jobs = std::move(p.jobs);
            state_.active_job = std::move(p.active_job);
            if (state_.active_job.has_value()) {
                if (state_.active_job->id == state_.last_active_job_id) {
                    state_.last_active_job_completed_units = std::max(
                        state_.last_active_job_completed_units, state_.active_job->completed_units);
                } else {
                    state_.last_active_job_id = state_.active_job->id;
                    state_.last_active_job_status = state_.active_job->status;
                    state_.last_active_job_completed_units = state_.active_job->completed_units;
                }
            }
            state_.sources = std::move(p.sources);
            state_.builtin_sources = std::move(p.builtin_sources);
            if (p.setup_status.has_value()) {
                state_.setup_status = std::move(*p.setup_status);
                state_.setup_loaded = true;
                state_.setup_was_installing = state_.setup_status.installing;
                state_.setup_profile_idx = find_cstr_index(
                    kSetupProfiles.data(), kSetupProfiles.size(),
                    state_.setup_status.recommended_profile, 0);
            }
            update_window_progress_();

            if (state_.previewing_job_id.empty()) {
                bool found_work = false;
                for (const auto& w : state_.works) {
                    if (w.id == state_.selected_work_id) {
                        found_work = true;
                        break;
                    }
                }
                if (!found_work && !state_.works.empty()) {
                    select_work_(state_.works[0].id, true);
                } else if (found_work && state_.pages.empty()) {
                    bridge_.fetch_pages(state_.selected_work_id, state_.pages_review_only);
                }
            }
        },
        [&](PagesLoadedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "页面列表加载失败", "Pages Fetch Failed"), ev.error, ToastLevel::Error);
                return;
            }
            if (p.work_id > 0 && state_.selected_work_id > 0 && p.work_id != state_.selected_work_id) {
                return;
            }
            state_.pages = std::move(p.pages);
            if (!state_.previewing_job_id.empty()) {
                return;
            }
            bool found_page = false;
            for (const auto& pg : state_.pages) {
                if (pg.id == state_.selected_page_id) {
                    found_page = true;
                    break;
                }
            }
            if (!found_page && !state_.pages.empty()) {
                select_page_(state_.pages[0].id);
            } else if (state_.pages.empty()) {
                state_.selected_page_id = 0;
                state_.active_dom.reset();
                state_.selected_node_idx = -1;
                state_.node_draft.clear();
                canvas_.clear_images(ctx_);
            }
        },
        [&](PageFullLoadedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "页面加载失败", "Page Load Failed"), ev.error, ToastLevel::Error);
                return;
            }
            if (!state_.previewing_job_id.empty() && state_.selected_page_id == 0) {
                return;
            }
            if (state_.selected_page_id > 0 && p.page_id != state_.selected_page_id) {
                return;
            }
            state_.selected_page_id = p.page_id;
            if (p.dom_model.summary.id <= 0 && p.page_id > 0) {
                p.dom_model.summary.id = p.page_id;
            }
            if (p.dom_model.summary.work_id <= 0 && p.work_id > 0) {
                p.dom_model.summary.work_id = p.work_id;
            }
            state_.sync_page_summary_into_catalog(p.dom_model.summary);
            state_.active_dom = std::move(p.dom_model);
            state_.active_raw_png = std::move(p.raw_png);
            state_.active_clean_png = std::move(p.clean_png);
            state_.active_comp_png = std::move(p.composite_png);
            state_.undo_stack.clear();
            state_.personas = std::move(p.personas);
            state_.selected_node_idx = state_.active_dom->nodes.empty() ? -1 : 0;
            state_.node_draft.synced_page_id = -1;
            sync_node_draft_if_needed_();

            if (!state_.active_raw_png.empty() || !state_.active_comp_png.empty() || !state_.active_clean_png.empty()) {
                canvas_.set_page_images(ctx_, state_.active_raw_png, state_.active_comp_png, state_.active_clean_png);
                inlay_panels_.request_thumb_memory(
                    "page:" + std::to_string(p.page_id),
                    !state_.active_comp_png.empty() ? state_.active_comp_png : state_.active_raw_png,
                    true);
            }
            inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, lang);
        },
        [&](SettingsLoadedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "读取设置失败", "Settings Fetch Failed"), ev.error, ToastLevel::Error);
                return;
            }
            state_.settings_draft.sync_from_bundle(p.settings_bundle);
        },
        [&](SettingsSavedPayload& p) {
            state_.settings_draft.saving = false;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "保存设置失败", "Save Settings Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            state_.settings_draft.sync_from_bundle(p.settings_bundle);
            state_.health = p.health;
            push_toast_(tr_cstr(lang, "设置已应用", "Settings Applied"),
                        p.settings_bundle.warning.empty()
                            ? tr_cstr(lang, "运行时配置已保存", "Runtime settings saved")
                            : p.settings_bundle.warning,
                        p.settings_bundle.warning.empty() ? ToastLevel::Success : ToastLevel::Warn);
            fx_.trigger(SakugaBurstKind::ExportFlash, vp_center, state_.viewport, palette_, "OK!");
            bridge_.refresh_bootstrap();
        },
        [&](LlmTestedPayload& p) {
            state_.settings_draft.testing = false;
            state_.settings_draft.test_result = p.outcome;
            if (ev.ok) {
                char buf[96] = {};
                std::snprintf(buf, sizeof(buf), "%s · %lld ms",
                              p.outcome.model.c_str(),
                              static_cast<long long>(p.outcome.latency_ms));
                push_toast_(tr_cstr(lang, "LLM 端点已就绪", "LLM Endpoint Ready"), buf, ToastLevel::Success);
                fx_.trigger(SakugaBurstKind::ExportFlash, vp_center, state_.viewport, palette_, "OK!");
            } else {
                push_toast_(tr_cstr(lang, "LLM 连通性测试失败", "LLM Probe Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
            }
        },
        [&](JobStartedPayload& p) {
            state_.import_draft.submitting = false;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "任务启动失败", "Job Launch Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            state_.active_job = p.job;
            state_.jobs_drawer_open = true;
            state_.last_active_job_id = p.job.id;
            state_.last_active_job_status = p.job.status;
            state_.last_active_job_completed_units = p.job.completed_units;
            state_.last_auto_loaded_page_id = 0;
            if (!p.preview_image_bytes.empty() &&
                ctx_ != nullptr &&
                canvas_.set_page_images(ctx_, p.preview_image_bytes, {}, {})) {
                state_.previewing_job_id = p.job.id;
                state_.previewing_work_title = p.job.work_title;
                state_.previewing_filename = p.preview_filename;
                state_.active_dom.reset();
                state_.active_raw_png.clear();
                state_.active_clean_png.clear();
                state_.active_comp_png.clear();
                state_.selected_page_id = 0;
                state_.selected_node_idx = -1;
                state_.node_draft.clear();
                state_.undo_stack.clear();
                state_.view_mode = StageViewMode::Raw;
            } else {
                state_.clear_preview();
            }
            close_modal();
            push_toast_(tr_cstr(lang, "翻译任务已启动", "Translation Job Started"), p.job.work_title + " · " + p.job.chapter_title, ToastLevel::Info);
            fx_.trigger(SakugaBurstKind::SlashSwitch, vp_center, state_.viewport, palette_, "開始!");
            update_window_progress_();
        },
        [&](JobCanceledPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "取消任务失败", "Cancel Job Failed"), ev.error, ToastLevel::Error);
                return;
            }
            if (!state_.previewing_job_id.empty() &&
                (p.job.id.empty() || state_.previewing_job_id == p.job.id)) {
                state_.clear_preview();
                if (state_.selected_work_id > 0) {
                    bridge_.fetch_pages(state_.selected_work_id, state_.pages_review_only);
                } else if (!state_.works.empty()) {
                    select_work_(state_.works[0].id, true);
                } else {
                    canvas_.clear_images(ctx_);
                }
            }
            push_toast_(tr_cstr(lang, "任务已取消", "Job Canceled"), p.job.id, ToastLevel::Warn);
            bridge_.refresh_bootstrap();
        },
        [&](JobsUpdatedPayload& p) {
            if (!ev.ok) {
                return;
            }
            const std::string prev_id = state_.last_active_job_id;
            const std::string prev_status = state_.last_active_job_status;
            const int prev_completed = state_.last_active_job_completed_units;

            state_.jobs = std::move(p.jobs);
            state_.active_job = std::move(p.active_job);
            update_window_progress_();

            if (state_.active_job.has_value()) {
                const bool same_job = (state_.active_job->id == prev_id);
                const int baseline_completed = same_job ? prev_completed : 0;
                const bool units_advanced = (state_.active_job->completed_units > baseline_completed);

                state_.last_active_job_id = state_.active_job->id;
                state_.last_active_job_status = state_.active_job->status;
                state_.last_active_job_completed_units = state_.active_job->completed_units;

                bool triggered_refresh = false;
                if (state_.active_job->status == "running" &&
                    !state_.previewing_job_id.empty() &&
                    state_.previewing_job_id == state_.active_job->id) {
                    for (const auto& u : state_.active_job->units) {
                        if (u.stage == "page_done" && u.page_id > 0 && u.page_id != state_.last_auto_loaded_page_id) {
                            state_.last_auto_loaded_page_id = u.page_id;
                            if (state_.active_job->work_id > 0) {
                                state_.selected_work_id = state_.active_job->work_id;
                                state_.pages_review_only = false;
                                state_.left_tab = LeftDockTab::Pages;
                                bridge_.refresh_bootstrap();
                                bridge_.fetch_pages(state_.active_job->work_id, false);
                                triggered_refresh = true;
                            }
                            state_.view_mode = StageViewMode::Split;
                            select_page_(u.page_id);
                            break;
                        }
                    }
                }

                if (!triggered_refresh &&
                    !state_.demo_mode &&
                    state_.active_job->status == "running" &&
                    units_advanced) {
                    bridge_.refresh_bootstrap();
                    const int64_t job_work_id = state_.active_job->work_id;
                    if (job_work_id > 0 &&
                        (state_.selected_work_id == 0 || state_.selected_work_id == job_work_id)) {
                        bridge_.fetch_pages(job_work_id, state_.pages_review_only);
                    }
                }
            } else if (!prev_id.empty() && (prev_status == "running" || prev_status == "queued")) {
                state_.last_active_job_completed_units = 0;
                for (const auto& j : state_.jobs) {
                    if (j.id == prev_id) {
                        state_.last_active_job_status = j.status;
                        if (j.status == "completed") {
                            state_.clear_preview();
                            state_.pages_review_only = false;
                            const std::string detail = (lang == UiLang::Zh)
                                ? (j.work_title + "（共 " + std::to_string(j.completed_units) + " 页）")
                                : (j.work_title + " (" + std::to_string(j.completed_units) + " pages)");
                            push_toast_(tr_cstr(lang, "翻译任务已完成", "Translation Complete"), detail, ToastLevel::Success, 5.5f);
                            fx_.trigger(SakugaBurstKind::JobComplete, vp_center, state_.viewport, palette_, "完了!");
                            if (window_) etch::flash_window(window_, etch::WindowFlashKind::Brief);
                            if (j.work_id > 0) {
                                state_.selected_work_id = j.work_id;
                                state_.left_tab = LeftDockTab::Pages;
                            }
                            bridge_.refresh_bootstrap();
                            if (j.work_id > 0) {
                                bridge_.fetch_pages(j.work_id, false);
                            }
                            if (!j.page_ids.empty()) {
                                state_.selected_page_id = j.page_ids[0];
                                state_.last_auto_loaded_page_id = j.page_ids[0];
                                state_.view_mode = StageViewMode::Split;
                                bridge_.fetch_page_full(j.page_ids[0]);
                            }
                        } else if (j.status == "failed" || j.status == "canceled") {
                            if (j.status == "failed") {
                                push_toast_(tr_cstr(lang, "翻译任务失败", "Job Failed"), j.error.empty() ? j.message : j.error, ToastLevel::Error, 6.0f);
                                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                            }
                            if (!state_.previewing_job_id.empty() && state_.previewing_job_id == j.id) {
                                state_.clear_preview();
                                if (state_.selected_work_id > 0) {
                                    bridge_.fetch_pages(state_.selected_work_id, state_.pages_review_only);
                                } else if (!state_.works.empty()) {
                                    select_work_(state_.works[0].id, true);
                                } else {
                                    canvas_.clear_images(ctx_);
                                }
                            }
                        }
                        break;
                    }
                }
            }
        },
        [&](SseStatusChangedPayload& p) {
            state_.sse_connected = p.connected;
            state_.sse_status_text = p.status_text.empty()
                ? tr_cstr(lang, p.connected ? "SSE 实时连接" : "SSE 重连中", p.connected ? "SSE Live" : "SSE Reconnecting")
                : p.status_text;
            if (p.connected && !state_.daemon_online) {
                bridge_.refresh_bootstrap();
            }
        },
        [&](PageRerenderedPayload& p) {
            state_.busy_rerender = false;
            if (!ev.ok) {
                push_toast_(p.review_only
                                ? tr_cstr(lang, "标记已审失败", "Mark Reviewed Failed")
                                : tr_cstr(lang, "Z1 重渲失败", "Z1 Re-Render Failed"),
                            ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                if (!state_.demo_mode) {
                    if (p.page_id > 0) {
                        bridge_.fetch_page_full(p.page_id);
                    }
                    if (state_.selected_work_id > 0) {
                        bridge_.fetch_pages(state_.selected_work_id, state_.pages_review_only);
                    }
                    bridge_.refresh_bootstrap();
                }
                return;
            }
            if (p.dom_model.summary.id <= 0 && p.page_id > 0) {
                p.dom_model.summary.id = p.page_id;
            }
            if (p.dom_model.summary.work_id <= 0 && p.work_id > 0) {
                p.dom_model.summary.work_id = p.work_id;
            }
            state_.sync_page_summary_into_catalog(p.dom_model.summary);

            const bool is_active_page = (state_.selected_page_id == 0 || p.page_id <= 0 || p.page_id == state_.selected_page_id);
            const std::string filename = p.dom_model.summary.filename;
            const double render_ms = p.dom_model.metrics.render_ms;
            const int unmasked_linf = p.dom_model.metrics.unmasked_linf;

            if (is_active_page) {
                state_.active_dom = std::move(p.dom_model);
                if (!p.composite_png.empty()) {
                    state_.active_comp_png = std::move(p.composite_png);
                    canvas_.set_page_images(ctx_, state_.active_raw_png, state_.active_comp_png, state_.active_clean_png);
                    inlay_panels_.request_thumb_memory("page:" + std::to_string(p.page_id), state_.active_comp_png, true);
                }
                if (state_.selected_node_idx >= static_cast<int>(state_.active_dom->nodes.size())) {
                    state_.selected_node_idx = state_.active_dom->nodes.empty()
                        ? -1
                        : static_cast<int>(state_.active_dom->nodes.size()) - 1;
                }
                state_.node_draft.dirty = false;
                state_.node_draft.synced_page_id = -1;
                sync_node_draft_if_needed_();
                inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, lang);
            }

            if (p.review_only) {
                fx_.trigger(SakugaBurstKind::ClickSpark, vp_center, state_.viewport, palette_, "確認!");
                push_toast_(tr_cstr(lang, "已标记已审", "Marked Reviewed"),
                            filename.empty() ? ("#" + std::to_string(p.page_id)) : filename,
                            ToastLevel::Success, 2.8f);
            } else {
                if (is_active_page) {
                    canvas_.trigger_scan_sweep();
                    canvas_.trigger_border_flash();
                }
                fx_.trigger(SakugaBurstKind::CommitImpact, vp_center, state_.viewport, palette_, "ドン!");
                char ms_buf[80] = {};
                if (lang == UiLang::Zh) {
                    std::snprintf(ms_buf, sizeof(ms_buf), "Z1 排版耗时 %.1f ms · L_inf == %d",
                                  render_ms, unmasked_linf);
                } else {
                    std::snprintf(ms_buf, sizeof(ms_buf), "Z1 rendered in %.1f ms · L_inf == %d",
                                  render_ms, unmasked_linf);
                }
                push_toast_(tr_cstr(lang, "Z1 排版已提交", "Z1 Typeset Committed"), ms_buf, ToastLevel::Success);
            }
        },
        [&](PageRetranslatedPayload& p) {
            state_.busy_retranslate = false;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "整页重译失败", "Retranslate Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            if (p.dom_model.summary.id <= 0 && p.page_id > 0) {
                p.dom_model.summary.id = p.page_id;
            }
            if (p.dom_model.summary.work_id <= 0 && p.work_id > 0) {
                p.dom_model.summary.work_id = p.work_id;
            }
            state_.sync_page_summary_into_catalog(p.dom_model.summary);

            const bool is_active_page = (state_.selected_page_id == 0 || p.page_id <= 0 || p.page_id == state_.selected_page_id);
            const std::string filename = p.dom_model.summary.filename;
            if (is_active_page) {
                state_.active_dom = std::move(p.dom_model);
                if (!p.composite_png.empty()) {
                    state_.active_comp_png = std::move(p.composite_png);
                    canvas_.set_page_images(ctx_, state_.active_raw_png, state_.active_comp_png, state_.active_clean_png);
                }
                if (state_.selected_node_idx >= static_cast<int>(state_.active_dom->nodes.size())) {
                    state_.selected_node_idx = state_.active_dom->nodes.empty()
                        ? -1
                        : static_cast<int>(state_.active_dom->nodes.size()) - 1;
                }
                state_.node_draft.synced_page_id = -1;
                sync_node_draft_if_needed_();
                canvas_.trigger_scan_sweep();
                inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, lang);
            }
            fx_.trigger(SakugaBurstKind::JobComplete, vp_center, state_.viewport, palette_, "再訳!");
            push_toast_(tr_cstr(lang, "当前页已重新翻译", "Page Retranslated"), filename, ToastLevel::Success);
        },
        [&](BoxTranslatedPayload& p) {
            state_.busy_translate_box = false;
            const int target_idx = state_.pending_box_node_idx;
            state_.pending_box_node_idx = -1;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "视觉识字失败", "Vision Box OCR Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            if (state_.active_dom && target_idx >= 0 && static_cast<size_t>(target_idx) < state_.active_dom->nodes.size()) {
                TextNodeView updated = state_.active_dom->nodes[static_cast<size_t>(target_idx)];
                updated.source_text = p.result.source_text;
                updated.ocr_text = p.result.source_text;
                updated.target_text = p.result.target_text;
                updated.target_segments = p.result.target_segments;
                state_.active_dom->apply_node_edit(static_cast<size_t>(target_idx), updated);
                state_.selected_node_idx = target_idx;
                state_.node_draft.synced_page_id = -1;
                sync_node_draft_if_needed_();
                push_toast_(tr_cstr(lang, "视觉识字完成", "Vision OCR Complete"),
                            updated.target_text.empty() ? tr_cstr(lang, "未检测到有效文本", "No text detected") : updated.target_text,
                            ToastLevel::Success);
                fx_.trigger(SakugaBurstKind::SlashSwitch, vp_center, state_.viewport, palette_, "読取!");
                if (p.result.is_text && !updated.target_text.empty()) {
                    commit_node_edit_(false, false);
                }
            }
        },
        [&](PageDeletedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "删除页面失败", "Delete Page Failed"), ev.error, ToastLevel::Error);
                return;
            }
            const bool was_selected = (state_.selected_page_id == p.page_id);
            state_.remove_page_from_catalog(p.page_id);
            if (was_selected) {
                canvas_.clear_images(ctx_);
                for (const auto& pg : state_.pages) {
                    if (!state_.pages_review_only || pg.needs_review) {
                        select_page_(pg.id);
                        break;
                    }
                }
            }
            inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
            push_toast_(tr_cstr(lang, "页面已删除", "Page Deleted"),
                        (lang == UiLang::Zh) ? ("已移除页面 #" + std::to_string(p.page_id)) : ("Page #" + std::to_string(p.page_id) + " removed"),
                        ToastLevel::Info);
            if (!state_.demo_mode) {
                if (state_.selected_work_id > 0) {
                    bridge_.fetch_pages(state_.selected_work_id, state_.pages_review_only);
                }
                bridge_.refresh_bootstrap();
            }
        },
        [&](WorkRenamedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "重命名失败", "Rename Failed"), ev.error, ToastLevel::Error);
                return;
            }
            for (auto& w : state_.works) {
                if (w.id == p.work_id && !p.work.title.empty()) {
                    w.title = p.work.title;
                }
            }
            inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
            push_toast_(tr_cstr(lang, "作品已重命名", "Work Renamed"), p.work.title, ToastLevel::Success);
        },
        [&](WorkDeletedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "删除作品失败", "Delete Work Failed"), ev.error, ToastLevel::Error);
                return;
            }
            const bool was_selected = (state_.selected_work_id == p.work_id);
            state_.remove_work_from_catalog(p.work_id);
            if (was_selected) {
                canvas_.clear_images(ctx_);
                if (!state_.works.empty()) {
                    select_work_(state_.works[0].id, true);
                }
            }
            inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
            push_toast_(tr_cstr(lang, "作品已删除", "Work Removed"),
                        (lang == UiLang::Zh) ? ("已删除作品 #" + std::to_string(p.work_id)) : ("Deleted work #" + std::to_string(p.work_id)),
                        ToastLevel::Info);
            if (!state_.demo_mode) {
                bridge_.refresh_bootstrap();
            }
        },
        [&](PersonasUpdatedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "更新叙事档案失败", "Update Narrative Failed"), ev.error, ToastLevel::Error);
                return;
            }
            if (p.work_id <= 0 || state_.selected_work_id == 0 || p.work_id == state_.selected_work_id) {
                const int prev_chars = static_cast<int>(state_.personas.characters.size());
                const int prev_gloss = static_cast<int>(state_.personas.glossary.size());
                state_.personas = std::move(p.personas);
                const int delta_chars = static_cast<int>(state_.personas.characters.size()) - prev_chars;
                const int delta_gloss = static_cast<int>(state_.personas.glossary.size()) - prev_gloss;
                state_.stats.characters = std::max(0, state_.stats.characters + delta_chars);
                state_.stats.glossary_size = std::max(0, state_.stats.glossary_size + delta_gloss);
            }
            push_toast_(tr_cstr(lang, "叙事术语库已更新", "Narrative Lexicon Updated"), p.label, ToastLevel::Success);
            inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, lang);
            if (!state_.demo_mode) {
                bridge_.refresh_bootstrap();
            }
        },
        [&](SourcesUpdatedPayload& p) {
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "更新在线源失败", "Source Update Failed"), ev.error, ToastLevel::Error);
                return;
            }
            state_.sources = std::move(p.sources);
            state_.builtin_sources = std::move(p.builtin_sources);
            push_toast_(tr_cstr(lang, "在线源已更新", "Sources Updated"), p.label, ToastLevel::Success);
        },
        [&](SourceProbedPayload& p) {
            state_.source_draft.probing = false;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "图源探测失败", "Source Probe Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            state_.source_draft.result = std::move(p.browse_result);
            push_toast_(tr_cstr(lang, "图源探测成功", "Source Probed"),
                        state_.source_draft.result.title.empty()
                            ? std::string(source_browse_kind_label(state_.source_draft.result.kind))
                            : state_.source_draft.result.title,
                        ToastLevel::Success);
        },
        [&](FileExportedPayload& p) {
            state_.busy_export = false;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "文件导出失败", "Export Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            char sz_buf[64] = {};
            std::snprintf(sz_buf, sizeof(sz_buf), "%.1f KB -> %s",
                          static_cast<double>(p.bytes_written) / 1024.0,
                          fs_path_to_utf8(utf8_to_fs_path(p.saved_path).filename()).c_str());
            push_toast_(p.label + tr_cstr(lang, " 已导出", " Exported"), sz_buf, ToastLevel::Success, 5.0f);
            fx_.trigger(SakugaBurstKind::ExportFlash, vp_center, state_.viewport, palette_, "ピカッ!");
        },
        [&](BatchExportedPayload& p) {
            state_.busy_export = false;
            if (!ev.ok) {
                push_toast_(tr_cstr(lang, "批量导出失败", "Batch Export Failed"), ev.error, ToastLevel::Error);
                fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                return;
            }
            char detail[128] = {};
            if (lang == UiLang::Zh) {
                std::snprintf(detail, sizeof(detail), "已导出 %d 页 PNG（跳过 %d 页，共 %.1f MB）",
                              p.exported_count, p.skipped_count, static_cast<double>(p.total_bytes) / (1024.0 * 1024.0));
            } else {
                std::snprintf(detail, sizeof(detail), "Exported %d PNGs (%d skipped, %.1f MB)",
                              p.exported_count, p.skipped_count, static_cast<double>(p.total_bytes) / (1024.0 * 1024.0));
            }
            push_toast_(tr_cstr(lang, "批量导出完成", "Batch Export Complete"), detail, ToastLevel::Success, 5.5f);
            fx_.trigger(SakugaBurstKind::ExportFlash, vp_center, state_.viewport, palette_, "完了!");
        },
        [&](SetupStatusLoadedPayload& p) {
            if (!ev.ok) {
                if (p.from_install_start) {
                    push_toast_(tr_cstr(lang, "初始化启动失败", "Setup Start Failed"), ev.error, ToastLevel::Error);
                    fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                } else if (p.from_install_cancel) {
                    push_toast_(tr_cstr(lang, "取消初始化失败", "Cancel Setup Failed"), ev.error, ToastLevel::Error);
                    fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                }
                return;
            }
            const bool prev_installing = state_.setup_was_installing;
            state_.setup_status = std::move(p.status);
            state_.setup_loaded = true;
            state_.setup_was_installing = state_.setup_status.installing;
            if (p.from_install_start) {
                state_.setup_status.installing = true;
                state_.setup_was_installing = true;
                state_.setup_poll_accum_s = 0.0f;
                push_toast_(tr_cstr(lang, "正在初始化运行环境与模型", "Initializing Engine & Models"),
                            state_.setup_status.message.empty()
                                ? tr_cstr(lang, "正在后台准备视觉引擎与权重...", "Preparing visual runtime and weights...")
                                : state_.setup_status.message,
                            ToastLevel::Info, 4.0f);
            } else if (p.from_install_cancel) {
                state_.setup_poll_accum_s = 0.0f;
                push_toast_(tr_cstr(lang, "已取消初始化", "Setup Canceled"),
                            state_.setup_status.message.empty()
                                ? tr_cstr(lang, "已中止当前初始化任务", "Setup initialization canceled")
                                : state_.setup_status.message,
                            ToastLevel::Info, 4.0f);
            } else if (prev_installing && !state_.setup_status.installing) {
                if (state_.setup_status.ready) {
                    push_toast_(tr_cstr(lang, "环境与模型初始化完成", "Setup Complete"),
                                tr_cstr(lang, "视觉引擎与模型已全部就绪", "Visual runtime and models are ready"),
                                ToastLevel::Success, 5.5f);
                    fx_.trigger(SakugaBurstKind::JobComplete, vp_center, state_.viewport, palette_, "完了!");
                    bridge_.refresh_bootstrap();
                } else if (state_.setup_status.stage == "canceled") {
                    push_toast_(tr_cstr(lang, "已取消初始化", "Setup Canceled"),
                                state_.setup_status.message.empty()
                                    ? tr_cstr(lang, "已中止当前初始化任务", "Setup initialization canceled")
                                    : state_.setup_status.message,
                                ToastLevel::Info, 4.0f);
                } else if (!state_.setup_status.error.empty()) {
                    push_toast_(tr_cstr(lang, "环境初始化遇到错误", "Setup Error"), state_.setup_status.error, ToastLevel::Error, 6.0f);
                    fx_.trigger(SakugaBurstKind::ErrorShake, vp_center, state_.viewport, palette_);
                }
            }
        },
        [&](UpdateCheckedPayload& p) {
            state_.checking_update = false;
            state_.update_check = std::move(p.result);
            state_.update_check.checked = true;
            if (state_.update_check.current_version.empty()) {
                state_.update_check.current_version = PRISMT_APP_VERSION;
            }
            if (state_.update_check.release_url.empty()) {
                state_.update_check.release_url = PRISMT_RELEASES_URL;
            }
            if (!ev.ok) {
                if (state_.update_check.error.empty()) state_.update_check.error = ev.error;
                return;
            }
            if (state_.update_check.update_available) {
                push_toast_(tr_cstr(lang, "发现新版本", "Update Available"),
                            "Prism-T " + state_.update_check.latest_version,
                            ToastLevel::Info, 5.0f);
            }
        },
        [&](ToastErrorPayload&) {
            push_toast_(tr_cstr(lang, "工作台错误", "Studio Error"), ev.error, ToastLevel::Error);
        },
    }, ev.payload);
}

void StudioApp::poll_file_dialogs_() {
    const etch::FileDialogResult res = etch::poll_file_dialog(ctx_);
    if (!res.ready) return;

    const PendingDialogKind kind = static_cast<PendingDialogKind>(res.request_tag);
    state_.pending_dialog = PendingDialogKind::None;
    if (res.cancelled || res.error || res.paths.empty()) return;

    switch (kind) {
        case PendingDialogKind::ImportFiles: {
            state_.import_draft.files.clear();
            for (const etch::Str& p : res.paths) {
                if (p.chars && p.length > 0u) {
                    state_.import_draft.files.emplace_back(p.chars, p.length);
                }
            }
            if (state_.import_draft.work_title[0] == '\0' && !state_.import_draft.files.empty()) {
                const std::string stem = fs_path_to_utf8(utf8_to_fs_path(state_.import_draft.files[0]).stem());
                copy_str_to_buf(stem, state_.import_draft.work_title, sizeof(state_.import_draft.work_title));
            }
            break;
        }
        case PendingDialogKind::ImportFolder: {
            const std::string dir_utf8(res.paths[0].chars, res.paths[0].length);
            const std::filesystem::path dir_p = utf8_to_fs_path(dir_utf8);
            std::vector<std::string> found = collect_images_from_folder(dir_p, 2);
            if (found.empty()) {
                push_toast_(tr_cstr(state_.ui_lang, "文件夹无可用图片", "No Images Found"),
                            tr_cstr(state_.ui_lang, "所选文件夹中未找到 PNG / JPG / WebP / BMP 图片",
                                    "Selected folder contains no PNG / JPG / WebP / BMP images"),
                            ToastLevel::Warn);
                break;
            }
            state_.import_draft.files = std::move(found);
            const std::string folder_name = fs_path_to_utf8(dir_p.filename());
            if (!folder_name.empty()) {
                copy_str_to_buf(folder_name, state_.import_draft.work_title, sizeof(state_.import_draft.work_title));
            }
            if (state_.active_modal != ActiveModal::ImportTranslate) {
                open_modal(ActiveModal::ImportTranslate);
            }
            break;
        }
        case PendingDialogKind::ImportRefFiles: {
            state_.import_draft.ref_files.clear();
            for (const etch::Str& p : res.paths) {
                if (p.chars && p.length > 0u) {
                    state_.import_draft.ref_files.emplace_back(p.chars, p.length);
                }
            }
            break;
        }
        case PendingDialogKind::SavePsd: {
            const std::string path(res.paths[0].chars, res.paths[0].length);
            if (state_.demo_mode) {
                push_toast_(tr_cstr(state_.ui_lang, "演示模式", "Demo Mode"),
                            tr_cstr(state_.ui_lang, "导入真实漫画后可导出原生分层 PSD", "Import a real manga page to export binary PSD layers"),
                            ToastLevel::Info);
            } else if (state_.selected_page_id > 0) {
                state_.busy_export = true;
                bridge_.export_file("/api/v1/pages/" + std::to_string(state_.selected_page_id) + "/export/psd", path, "PSD");
            }
            break;
        }
        case PendingDialogKind::SaveCbz: {
            const std::string path(res.paths[0].chars, res.paths[0].length);
            if (state_.demo_mode) {
                push_toast_(tr_cstr(state_.ui_lang, "演示模式", "Demo Mode"),
                            tr_cstr(state_.ui_lang, "导入真实漫画后可导出整部作品 CBZ", "Import a real work to export a CBZ archive"),
                            ToastLevel::Info);
            } else if (state_.selected_work_id > 0) {
                state_.busy_export = true;
                bridge_.export_file("/api/v1/works/" + std::to_string(state_.selected_work_id) + "/export/cbz?skip_incomplete=1", path, "CBZ");
            }
            break;
        }
        case PendingDialogKind::SaveCompositePng: {
            const std::string path(res.paths[0].chars, res.paths[0].length);
            if (state_.demo_mode) {
                push_toast_(tr_cstr(state_.ui_lang, "演示模式", "Demo Mode"),
                            tr_cstr(state_.ui_lang, "导入真实漫画后可保存合成 PNG", "Import a real manga page to save composite PNG"),
                            ToastLevel::Info);
            } else if (state_.selected_page_id > 0) {
                state_.busy_export = true;
                bridge_.export_file("/api/v1/pages/" + std::to_string(state_.selected_page_id) + "/composite?download=1", path, "PNG");
            }
            break;
        }
        case PendingDialogKind::BatchExportFolder: {
            const std::string dir_utf8(res.paths[0].chars, res.paths[0].length);
            if (state_.demo_mode) {
                push_toast_(tr_cstr(state_.ui_lang, "演示模式", "Demo Mode"),
                            tr_cstr(state_.ui_lang, "导入真实漫画后可批量导出整部作品 PNG", "Import a real work to batch export PNGs"),
                            ToastLevel::Info);
            } else if (state_.selected_work_id > 0) {
                state_.busy_export = true;
                bridge_.batch_export_work_pngs(state_.selected_work_id, state_.pages, dir_utf8);
            }
            break;
        }
        case PendingDialogKind::None:
            break;
    }
}

void StudioApp::poll_dropped_files_() {
    const auto drops = etch::dropped_files();
    if (drops.empty()) return;

    std::vector<std::string> accepted;
    std::string suggested_title;
    for (const etch::Str& s : drops) {
        if (!s.chars || s.length == 0u) continue;
        const std::string p_utf8(s.chars, s.length);
        const std::filesystem::path fsp = utf8_to_fs_path(p_utf8);
        std::error_code ec;
        if (std::filesystem::is_directory(fsp, ec)) {
            auto found = collect_images_from_folder(fsp, 2);
            if (!found.empty() && suggested_title.empty()) {
                suggested_title = fs_path_to_utf8(fsp.filename());
            }
            for (auto& img : found) {
                accepted.push_back(std::move(img));
            }
        } else if (is_supported_drop_ext(fsp)) {
            accepted.push_back(p_utf8);
        }
    }
    if (accepted.empty()) {
        push_toast_(tr_cstr(state_.ui_lang, "不支持的文件格式", "Unsupported Drop"),
                    tr_cstr(state_.ui_lang, "请拖入图片文件夹或 PNG、JPG、WebP、CBZ、ZIP 文件",
                            "Drop an image folder or PNG, JPG, WebP, CBZ, ZIP files"),
                    ToastLevel::Warn);
        return;
    }

    state_.import_draft.files = std::move(accepted);
    if (!suggested_title.empty()) {
        copy_str_to_buf(suggested_title, state_.import_draft.work_title, sizeof(state_.import_draft.work_title));
    } else if (state_.import_draft.work_title[0] == '\0' && !state_.import_draft.files.empty()) {
        copy_str_to_buf(fs_path_to_utf8(utf8_to_fs_path(state_.import_draft.files[0]).stem()),
                        state_.import_draft.work_title, sizeof(state_.import_draft.work_title));
    }
    open_modal(ActiveModal::ImportTranslate);
    fx_.trigger(SakugaBurstKind::ClickSpark, etch::os_drop_pos(), state_.viewport, palette_, "DROP!");
}

void StudioApp::tick_background_polls_(float dt) {
    if (state_.demo_mode || state_.headless_mode) return;
    const float safe_dt = (std::isfinite(dt) && dt > 0.0f) ? std::min(dt, 0.25f) : 0.0f;

    if (state_.daemon_launching && !state_.daemon_online) {
        state_.daemon_launch_elapsed_s += safe_dt;
        state_.daemon_retry_accum_s += safe_dt;
        const float retry_interval = (state_.daemon_launch_elapsed_s < 3.0f) ? 0.25f : 0.45f;
        if (state_.daemon_retry_accum_s >= retry_interval) {
            state_.daemon_retry_accum_s = 0.0f;
            refresh_local_token_if_needed_();
            bridge_.refresh_bootstrap();
        }
        if (state_.daemon_launch_elapsed_s >= 15.0f) {
            state_.daemon_launching = false;
            state_.daemon_launch_failed = true;
            if (state_.daemon_launch_error.empty()) {
                state_.daemon_launch_error = tr_cstr(state_.ui_lang, "本地服务启动超时", "Local service startup timed out");
            }
        }
    }

    if (state_.setup_status.installing) {
        state_.setup_poll_accum_s += safe_dt;
        if (state_.setup_poll_accum_s >= 1.0f) {
            state_.setup_poll_accum_s = 0.0f;
            bridge_.fetch_setup_status();
        }
    }

    const bool has_live_job = state_.active_job.has_value() &&
                              (state_.active_job->status == "running" || state_.active_job->status == "queued");
    if (has_live_job && !state_.sse_connected) {
        state_.jobs_poll_accum_s += safe_dt;
        if (state_.jobs_poll_accum_s >= 2.5f) {
            state_.jobs_poll_accum_s = 0.0f;
            bridge_.fetch_jobs();
        }
    } else {
        state_.jobs_poll_accum_s = 0.0f;
    }
}

void StudioApp::tick_toasts_(float dt) noexcept {
    if (state_.toasts.empty()) return;
    const float safe_dt = (std::isfinite(dt) && dt > 0.0f) ? std::min(dt, 0.1f) : 0.0f;
    size_t dst = 0u;
    for (size_t i = 0u; i < state_.toasts.size(); ++i) {
        state_.toasts[i].age += safe_dt;
        if (state_.toasts[i].age < state_.toasts[i].life) {
            if (dst != i) state_.toasts[dst] = std::move(state_.toasts[i]);
            ++dst;
        }
    }
    state_.toasts.resize(dst);
    if (!state_.toasts.empty() && ctx_) {
        etch::request_redraw(ctx_);
    }
}

void StudioApp::sync_node_draft_if_needed_() noexcept {
    if (!state_.active_dom || state_.selected_node_idx < 0 ||
        static_cast<size_t>(state_.selected_node_idx) >= state_.active_dom->nodes.size()) {
        if (state_.node_draft.synced_node_idx != -1) {
            state_.node_draft.clear();
        }
        return;
    }
    const int64_t pid = state_.active_dom->summary.id;
    if (state_.node_draft.synced_page_id != pid || state_.node_draft.synced_node_idx != state_.selected_node_idx) {
        state_.node_draft.sync_from(pid, state_.selected_node_idx,
                                    state_.active_dom->nodes[static_cast<size_t>(state_.selected_node_idx)]);
    }
}

const Work* StudioApp::current_work_() const noexcept {
    for (const auto& w : state_.works) {
        if (w.id == state_.selected_work_id) return &w;
    }
    return nullptr;
}

const PageSummary* StudioApp::current_page_summary_() const noexcept {
    for (const auto& p : state_.pages) {
        if (p.id == state_.selected_page_id) return &p;
    }
    return state_.active_dom ? &state_.active_dom->summary : nullptr;
}

TextNodeView* StudioApp::current_node_mut_() noexcept {
    if (!state_.active_dom || state_.selected_node_idx < 0) return nullptr;
    const size_t idx = static_cast<size_t>(state_.selected_node_idx);
    if (idx >= state_.active_dom->nodes.size()) return nullptr;
    return &state_.active_dom->nodes[idx];
}

const TextNodeView* StudioApp::current_node_() const noexcept {
    if (!state_.active_dom || state_.selected_node_idx < 0) return nullptr;
    const size_t idx = static_cast<size_t>(state_.selected_node_idx);
    if (idx >= state_.active_dom->nodes.size()) return nullptr;
    return &state_.active_dom->nodes[idx];
}

void StudioApp::select_work_(int64_t work_id, bool auto_load_first_page) {
    state_.clear_preview();
    state_.selected_work_id = work_id;
    if (state_.demo_mode) {
        for (auto& p : state_.pages) p.work_id = work_id;
        inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, state_.ui_lang);
        return;
    }
    if (auto_load_first_page) {
        state_.selected_page_id = 0;
    }
    bridge_.fetch_pages(work_id, state_.pages_review_only);
}

void StudioApp::select_page_(int64_t page_id) {
    state_.clear_preview();
    state_.selected_page_id = page_id;
    state_.undo_stack.clear();
    if (state_.demo_mode) {
        if (state_.active_dom) {
            for (const auto& p : state_.pages) {
                if (p.id == page_id) {
                    state_.active_dom->summary = p;
                    break;
                }
            }
            canvas_.trigger_scan_sweep();
            inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, state_.ui_lang);
        }
        return;
    }
    bridge_.fetch_page_full(page_id);
}

void StudioApp::step_page_(int delta) {
    if (state_.pages.empty()) return;
    int cur = 0;
    for (size_t i = 0u; i < state_.pages.size(); ++i) {
        if (state_.pages[i].id == state_.selected_page_id) {
            cur = static_cast<int>(i);
            break;
        }
    }
    const int next = std::clamp(cur + delta, 0, static_cast<int>(state_.pages.size()) - 1);
    if (next != cur) {
        select_page_(state_.pages[static_cast<size_t>(next)].id);
    }
}

void StudioApp::select_node_(int node_idx) noexcept {
    if (!state_.active_dom || node_idx < 0 || static_cast<size_t>(node_idx) >= state_.active_dom->nodes.size()) {
        state_.selected_node_idx = -1;
        state_.node_draft.clear();
        return;
    }
    state_.selected_node_idx = node_idx;
    state_.node_draft.synced_node_idx = -1;
    sync_node_draft_if_needed_();
}

void StudioApp::push_undo_snapshot_() {
    if (!state_.active_dom) return;
    state_.undo_stack.push(*state_.active_dom, state_.selected_node_idx);
}

void StudioApp::undo_page_edit_() {
    if (!state_.active_dom || !state_.undo_stack.can_undo()) return;
    if (!state_.undo_stack.undo(*state_.active_dom, state_.selected_node_idx)) return;
    if (state_.selected_node_idx >= static_cast<int>(state_.active_dom->nodes.size())) {
        state_.selected_node_idx = state_.active_dom->nodes.empty() ? -1 : static_cast<int>(state_.active_dom->nodes.size()) - 1;
    }
    state_.node_draft.synced_page_id = -1;
    sync_node_draft_if_needed_();
    state_.sync_page_summary_into_catalog(state_.active_dom->summary);
    inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, state_.ui_lang);
    if (state_.demo_mode) {
        canvas_.trigger_scan_sweep();
        push_toast_(tr_cstr(state_.ui_lang, "已撤销", "Undone"),
                    tr_cstr(state_.ui_lang, "已恢复上一版页面编辑状态", "Restored previous page state"),
                    ToastLevel::Info, 2.2f);
        return;
    }
    state_.busy_rerender = true;
    bridge_.rerender_page(state_.active_dom->summary.id,
                          state_.active_dom->build_rerender_payload(state_.active_dom->target_lang, false));
}

void StudioApp::redo_page_edit_() {
    if (!state_.active_dom || !state_.undo_stack.can_redo()) return;
    if (!state_.undo_stack.redo(*state_.active_dom, state_.selected_node_idx)) return;
    if (state_.selected_node_idx >= static_cast<int>(state_.active_dom->nodes.size())) {
        state_.selected_node_idx = state_.active_dom->nodes.empty() ? -1 : static_cast<int>(state_.active_dom->nodes.size()) - 1;
    }
    state_.node_draft.synced_page_id = -1;
    sync_node_draft_if_needed_();
    state_.sync_page_summary_into_catalog(state_.active_dom->summary);
    inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, state_.ui_lang);
    if (state_.demo_mode) {
        canvas_.trigger_scan_sweep();
        push_toast_(tr_cstr(state_.ui_lang, "已重做", "Redone"),
                    tr_cstr(state_.ui_lang, "已恢复重做状态", "Restored redone page state"),
                    ToastLevel::Info, 2.2f);
        return;
    }
    state_.busy_rerender = true;
    bridge_.rerender_page(state_.active_dom->summary.id,
                          state_.active_dom->build_rerender_payload(state_.active_dom->target_lang, false));
}

void StudioApp::move_selected_node_order_(int delta) {
    if (!state_.active_dom || state_.selected_node_idx < 0 || delta == 0) return;
    auto& nodes = state_.active_dom->nodes;
    const size_t sel = static_cast<size_t>(state_.selected_node_idx);
    if (sel >= nodes.size() || nodes.size() < 2u) return;

    std::vector<size_t> order(nodes.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return nodes[a].reading_order < nodes[b].reading_order;
    });

    size_t pos = 0u;
    for (size_t k = 0u; k < order.size(); ++k) {
        if (order[k] == sel) {
            pos = k;
            break;
        }
    }
    const int target_pos = static_cast<int>(pos) + (delta < 0 ? -1 : 1);
    if (target_pos < 0 || static_cast<size_t>(target_pos) >= order.size()) return;

    const size_t other = order[static_cast<size_t>(target_pos)];
    push_undo_snapshot_();
    TextNodeView na = nodes[sel];
    TextNodeView nb = nodes[other];
    if (na.reading_order == nb.reading_order) {
        for (size_t k = 0u; k < order.size(); ++k) {
            TextNodeView normalized = nodes[order[k]];
            normalized.reading_order = state_.active_dom->zero_based_reading_order
                ? static_cast<int>(k)
                : static_cast<int>(k + 1u);
            state_.active_dom->apply_node_edit(order[k], normalized);
        }
        na = nodes[sel];
        nb = nodes[other];
    }
    std::swap(na.reading_order, nb.reading_order);
    state_.active_dom->apply_node_edit(sel, na);
    state_.active_dom->apply_node_edit(other, nb);
    inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, state_.ui_lang);

    if (!state_.demo_mode) {
        state_.busy_rerender = true;
        bridge_.rerender_page(state_.active_dom->summary.id,
                              state_.active_dom->build_rerender_payload(state_.active_dom->target_lang, false));
    }
}

void StudioApp::commit_node_edit_(bool mark_reviewed, bool push_undo) {
    if (!state_.active_dom) return;

    const bool has_valid_node = (state_.selected_node_idx >= 0 &&
                                 static_cast<size_t>(state_.selected_node_idx) < state_.active_dom->nodes.size());
    if (!mark_reviewed && !has_valid_node) return;

    const bool had_dirty_draft = has_valid_node && state_.node_draft.dirty;
    if (push_undo && (!mark_reviewed || had_dirty_draft)) {
        push_undo_snapshot_();
    }

    std::string detail_text;
    if (has_valid_node) {
        const size_t idx = static_cast<size_t>(state_.selected_node_idx);
        TextNodeView updated = state_.active_dom->nodes[idx];
        if (!mark_reviewed || had_dirty_draft) {
            state_.node_draft.apply_to(updated);
            state_.active_dom->apply_node_edit(idx, updated);
        }
        detail_text = updated.target_text.empty() ? updated.id : updated.target_text;
    } else {
        detail_text = state_.active_dom->summary.filename;
    }
    state_.node_draft.dirty = false;

    if (mark_reviewed) {
        state_.mark_active_page_reviewed_optimistic();
    }
    inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, state_.ui_lang);

    if (state_.demo_mode) {
        if (!mark_reviewed || had_dirty_draft) {
            canvas_.trigger_scan_sweep();
            canvas_.trigger_border_flash();
        }
        trigger_demo_burst(mark_reviewed ? "確認!" : "ドン!");
        push_toast_(mark_reviewed
                        ? tr_cstr(state_.ui_lang, "已标记已审", "Marked Reviewed")
                        : tr_cstr(state_.ui_lang, "Z1 排版已更新（演示）", "Z1 Typeset Updated (Demo)"),
                    detail_text.empty() ? state_.active_dom->summary.filename : detail_text,
                    ToastLevel::Success);
        return;
    }

    const int64_t page_id = (state_.active_dom->summary.id > 0)
        ? state_.active_dom->summary.id
        : state_.selected_page_id;
    if (page_id <= 0) return;

    state_.busy_rerender = true;
    if (mark_reviewed && !had_dirty_draft) {
        bridge_.mark_page_reviewed(page_id);
    } else {
        const JsonValue payload = state_.active_dom->build_rerender_payload(state_.active_dom->target_lang, mark_reviewed);
        bridge_.rerender_page(page_id, payload);
    }
}

void StudioApp::delete_selected_node_() {
    if (!state_.active_dom || state_.selected_node_idx < 0) return;
    const size_t idx = static_cast<size_t>(state_.selected_node_idx);
    push_undo_snapshot_();
    if (!state_.active_dom->delete_node(idx)) return;

    if (state_.active_dom->nodes.empty()) {
        state_.selected_node_idx = -1;
        state_.node_draft.clear();
    } else {
        select_node_(std::min(static_cast<int>(idx), static_cast<int>(state_.active_dom->nodes.size()) - 1));
    }

    if (state_.demo_mode) {
        push_toast_(tr_cstr(state_.ui_lang, "节点已删除（演示）", "Node Deleted (Demo)"),
                    tr_cstr(state_.ui_lang, "已从当前页 DOM 中移除该文本节点", "Removed text node from page DOM"),
                    ToastLevel::Info);
        inlay_panels_.sync_narrative_doc(current_work_(), &(*state_.active_dom), &state_.personas, state_.ui_lang);
        return;
    }
    state_.busy_rerender = true;
    bridge_.rerender_page(state_.active_dom->summary.id,
                          state_.active_dom->build_rerender_payload(state_.active_dom->target_lang, false));
}

void StudioApp::vision_ocr_selected_node_() {
    const TextNodeView* n = current_node_();
    if (!state_.active_dom || !n) return;
    if (state_.demo_mode) {
        const int ord = display_reading_order(*state_.active_dom, static_cast<size_t>(state_.selected_node_idx));
        const std::string detail = (state_.ui_lang == UiLang::Zh)
            ? ("节点 #" + std::to_string(ord) + " 已与洁净 Z0 底图核验完成")
            : ("Node #" + std::to_string(ord) + " verified against clean Z0");
        push_toast_(tr_cstr(state_.ui_lang, "视觉识字（演示）", "Vision OCR (Demo)"), detail, ToastLevel::Success);
        trigger_demo_burst("読取!");
        return;
    }
    state_.busy_translate_box = true;
    state_.pending_box_node_idx = state_.selected_node_idx;
    bridge_.translate_box(state_.active_dom->summary.id, n->bbox, n->style.orientation, state_.active_dom->target_lang);
}

void StudioApp::retranslate_active_page_() {
    if (!state_.active_dom) return;
    if (state_.demo_mode) {
        trigger_demo_burst("再訳!");
        push_toast_(tr_cstr(state_.ui_lang, "整页重译（演示）", "Demo Retranslate"),
                    tr_cstr(state_.ui_lang, "连接 prismtd 与 LLM 端点后可执行真实重译", "Connect prismtd + LLM endpoint for live chapter retranslation"),
                    ToastLevel::Info);
        return;
    }
    state_.busy_retranslate = true;
    bridge_.retranslate_page(state_.active_dom->summary.id, state_.active_dom->target_lang);
}

void StudioApp::open_folder_import_dialog_() {
    if (!ctx_) return;
    state_.pending_dialog = PendingDialogKind::ImportFolder;
    etch::open_folder_dialog(ctx_, window_, nullptr, static_cast<uint32_t>(PendingDialogKind::ImportFolder), false);
}

void StudioApp::start_export_dialog_(PendingDialogKind kind) {
    if (!ctx_) return;
    if (kind == PendingDialogKind::SavePsd) {
        if (!state_.active_dom) {
            push_toast_(tr_cstr(state_.ui_lang, "未选择页面", "No Page Selected"),
                        tr_cstr(state_.ui_lang, "请先选择漫画页面再导出 PSD", "Select a manga page before exporting PSD"),
                        ToastLevel::Warn);
            return;
        }
        static constexpr etch::FileDialogFilter kPsdFilter[] = {{"Adobe Photoshop", "psd"}};
        state_.pending_dialog = kind;
        etch::open_save_file_dialog(ctx_, window_, kPsdFilter, nullptr, static_cast<uint32_t>(kind));
    } else if (kind == PendingDialogKind::SaveCbz) {
        if (state_.selected_work_id <= 0) {
            push_toast_(tr_cstr(state_.ui_lang, "未选择作品", "No Work Selected"),
                        tr_cstr(state_.ui_lang, "请先选择作品再导出 CBZ 归档", "Select a work before exporting CBZ archive"),
                        ToastLevel::Warn);
            return;
        }
        static constexpr etch::FileDialogFilter kCbzFilter[] = {{"Comic Book Archive", "cbz"}};
        state_.pending_dialog = kind;
        etch::open_save_file_dialog(ctx_, window_, kCbzFilter, nullptr, static_cast<uint32_t>(kind));
    } else if (kind == PendingDialogKind::SaveCompositePng) {
        if (!state_.active_dom) {
            push_toast_(tr_cstr(state_.ui_lang, "未选择页面", "No Page Selected"),
                        tr_cstr(state_.ui_lang, "请先选择漫画页面再导出 PNG", "Select a manga page before exporting PNG"),
                        ToastLevel::Warn);
            return;
        }
        static constexpr etch::FileDialogFilter kPngFilter[] = {{"PNG Image", "png"}};
        state_.pending_dialog = kind;
        etch::open_save_file_dialog(ctx_, window_, kPngFilter, nullptr, static_cast<uint32_t>(kind));
    } else if (kind == PendingDialogKind::BatchExportFolder) {
        if (state_.selected_work_id <= 0) {
            push_toast_(tr_cstr(state_.ui_lang, "未选择作品", "No Work Selected"),
                        tr_cstr(state_.ui_lang, "请先选择作品再批量导出 PNG", "Select a work before batch exporting PNGs"),
                        ToastLevel::Warn);
            return;
        }
        state_.pending_dialog = kind;
        etch::open_folder_dialog(ctx_, window_, nullptr, static_cast<uint32_t>(kind), false);
    }
}

void StudioApp::launch_daemon_now_() {
    std::string err;
    const bool ok = launch_local_prismtd(state_.repo_root, strip_scheme_host_port(state_.server_url), &err, &managed_daemon_);
    if (ok) {
        state_.daemon_launching = true;
        state_.daemon_launch_failed = false;
        state_.daemon_launch_error.clear();
        state_.daemon_launch_elapsed_s = 0.0f;
        state_.daemon_retry_accum_s = 0.0f;
        push_toast_(tr_cstr(state_.ui_lang, "正在启动本地服务", "Starting Local Service"),
                    tr_cstr(state_.ui_lang, "正在拉起本地翻译服务，请稍候...", "Starting local translation service..."),
                    ToastLevel::Info);
        if (state_.demo_mode) {
            state_.demo_mode = false;
            bridge_.start(ctx_, !state_.headless_mode);
        }
        bridge_.refresh_bootstrap();
    } else {
        state_.daemon_launch_failed = true;
        state_.daemon_launch_error = err;
        push_toast_(tr_cstr(state_.ui_lang, "服务启动失败", "Service Launch Failed"), err, ToastLevel::Error);
    }
}

void StudioApp::trigger_setup_install_() {
    if (state_.demo_mode) {
        push_toast_(tr_cstr(state_.ui_lang, "演示模式", "Demo Mode"),
                    tr_cstr(state_.ui_lang, "演示模式下环境已模拟就绪", "Runtime and models are simulated ready in demo mode"),
                    ToastLevel::Info);
        return;
    }
    refresh_local_token_if_needed_();
    const char* profile = kSetupProfiles[static_cast<size_t>(std::clamp(state_.setup_profile_idx, 0, static_cast<int>(kSetupProfiles.size()) - 1))];
    const bool need_runtime = !state_.setup_status.runtime_ready;
    const bool need_models = !state_.setup_status.models_ready;
    const char* mirror = state_.setup_use_cn_mirror ? "cn" : "official";
    bridge_.start_setup_install(profile, need_runtime || !need_models, need_models || !need_runtime, mirror);
}

void StudioApp::trigger_setup_cancel_() {
    if (state_.demo_mode) {
        return;
    }
    refresh_local_token_if_needed_();
    bridge_.cancel_setup_install();
}

void StudioApp::trigger_update_check_(bool open_about_modal) {
    if (open_about_modal && state_.active_modal != ActiveModal::About) {
        state_.active_modal = ActiveModal::About;
    }
    if (state_.demo_mode) {
        state_.checking_update = false;
        state_.update_check = UpdateCheckResult{};
        state_.update_check.checked = true;
        state_.update_check.current_version = PRISMT_APP_VERSION;
        state_.update_check.latest_version = PRISMT_APP_VERSION;
        state_.update_check.update_available = false;
        state_.update_check.release_url = PRISMT_RELEASES_URL;
        return;
    }
    state_.checking_update = true;
    bridge_.check_for_updates();
}

void StudioApp::trigger_source_probe_(const std::string& manga_id_override) {
    auto& sd = state_.source_draft;
    if (state_.demo_mode) {
        sd.result = SourceBrowseResult{};
        if (manga_id_override.empty()) {
            sd.result.kind = SourceBrowseKind::Comics;
            sd.result.title = tr_cstr(state_.ui_lang, "MangaDex 搜索（演示）", "MangaDex Search (Demo)");
            sd.result.source_kind = "mangadex";
            sd.result.comics = {
                SourceComicEntry{.id = "demo_md_1", .title = "Prism Frontline (RAW)", .source_kind = "mangadex", .format_profile = "manga_rtl", .languages = {"ja"}},
                SourceComicEntry{.id = "demo_md_2", .title = "Stardust Chronicle", .source_kind = "mangadex", .format_profile = "manga_rtl", .languages = {"ja"}},
            };
        } else {
            sd.result.kind = SourceBrowseKind::Chapters;
            sd.result.title = sd.selected_manga_title.empty() ? tr_cstr(state_.ui_lang, "已选漫画", "Selected Manga") : sd.selected_manga_title;
            sd.result.source_kind = "mangadex";
            sd.result.chapters = {
                SourceChapterEntry{.id = "ch_demo_1", .title = "Ch.01 Awakening", .chapter_num = "1", .language = "ja", .page_count = 18, .source_kind = "mangadex"},
                SourceChapterEntry{.id = "ch_demo_2", .title = "Ch.02 Halftone Barrier", .chapter_num = "2", .language = "ja", .page_count = 20, .source_kind = "mangadex"},
            };
        }
        push_toast_(tr_cstr(state_.ui_lang, "图源探测完成（演示）", "Source Probed (Demo)"), sd.result.title, ToastLevel::Success);
        return;
    }

    JsonValue payload = JsonValue::object();
    const char* kind = kSourceProbeKinds[static_cast<size_t>(std::clamp(sd.kind_idx, 0, static_cast<int>(kSourceProbeKinds.size()) - 1))];
    payload.set("kind", kind);
    if (sd.query[0] != '\0') payload.set("query", std::string(sd.query));
    if (sd.url[0] != '\0') payload.set("url", std::string(sd.url));
    if (!manga_id_override.empty()) payload.set("manga_id", manga_id_override);
    if (sd.language[0] != '\0') payload.set("language", std::string(sd.language));
    payload.set("data_saver", sd.data_saver);

    sd.probing = true;
    bridge_.probe_source(payload);
}

void StudioApp::start_source_chapter_translate_(const SourceChapterEntry& ch) {
    if (state_.demo_mode) {
        push_toast_(tr_cstr(state_.ui_lang, "在线源翻译（演示）", "Demo Source Job"),
                    (state_.ui_lang == UiLang::Zh) ? ("连接 prismtd 后可拉取并翻译 " + ch.title) : ("Connect prismtd to download & translate " + ch.title),
                    ToastLevel::Info);
        return;
    }
    JsonValue payload = JsonValue::object();
    payload.set("source_kind", ch.source_kind.empty() ? std::string("mangadex") : ch.source_kind);
    payload.set("work_title", state_.source_draft.selected_manga_title.empty() ? ch.title : state_.source_draft.selected_manga_title);
    payload.set("chapter_title", ch.title.empty() ? ("Ch." + ch.chapter_num) : ch.title);
    payload.set("format_profile", "auto");
    payload.set("target_lang", state_.health.default_target_lang.empty() ? std::string("zh-CN") : state_.health.default_target_lang);
    payload.set("data_saver", state_.source_draft.data_saver);
    if (ch.source_kind == "mangadex" && !ch.id.empty()) {
        payload.set("mangadex_chapter_id", ch.id);
    }
    if (!ch.archive_url.empty()) {
        payload.set("archive_url", ch.archive_url);
    } else if (!ch.url.empty()) {
        payload.set("direct_input", ch.url);
    }
    bridge_.start_source_translate_job(payload);
}

void StudioApp::push_toast_(std::string title, std::string detail, ToastLevel level, float life) {
    StudioToast t;
    t.id = state_.next_toast_id++;
    t.title = std::move(title);
    t.detail = std::move(detail);
    t.level = level;
    t.age = 0.0f;
    t.life = life;
    state_.toasts.push_back(std::move(t));
    if (state_.toasts.size() > 4u) {
        state_.toasts.erase(state_.toasts.begin());
    }
    if (ctx_) etch::request_redraw(ctx_);
}

void StudioApp::update_window_progress_() noexcept {
    if (!window_) return;
    if (state_.active_job && (state_.active_job->status == "running" || state_.active_job->status == "queued")) {
        const float frac = (state_.active_job->total_units > 0)
            ? static_cast<float>(state_.active_job->completed_units) / static_cast<float>(state_.active_job->total_units)
            : 0.0f;
        etch::set_window_progress(window_,
                                  state_.active_job->total_units > 0 ? etch::WindowProgressState::Normal : etch::WindowProgressState::Indeterminate,
                                  std::clamp(frac, 0.0f, 1.0f));
    } else {
        etch::set_window_progress(window_, etch::WindowProgressState::None, 0.0f);
    }
}

void StudioApp::tick_and_render(float dt, etch::Vec2 viewport_size) {
    if (!ctx_) return;
    state_.viewport = viewport_size;

    drain_daemon_events_();
    poll_file_dialogs_();
    poll_dropped_files_();
    inlay_panels_.poll_thumbs(4u);
    handle_triggered_commands_();
    sync_node_draft_if_needed_();
    tick_background_polls_(dt);

    const float target_theme = state_.dark_mode ? 1.0f : 0.0f;
    const float next_blend = etch::spring(kThemeSpringId, target_theme, state_.theme_blend, etch::SpringSpec::fluid());
    state_.theme_blend = std::clamp(next_blend, 0.0f, 1.0f);
    palette_ = lerp_palette(sakuga_paper_palette(), midnight_ink_palette(), state_.theme_blend);
    palette_.dark = (state_.theme_blend >= 0.5f);
    etch::set_theme(to_etch_theme(palette_), ctx_);

    fx_.tick(dt, ctx_);
    tick_toasts_(dt);

    inlay_panels_.sync_narrative_doc(current_work_(), state_.active_dom ? &(*state_.active_dom) : nullptr, &state_.personas, state_.ui_lang);
    if (inlay_panels_.quality_surface() != nullptr || state_.right_tab == RightDockTab::Quality) {
        inlay_panels_.ensure_quality_surface();
        inlay_panels_.sync_quality_state(state_.active_dom ? &(*state_.active_dom) : nullptr, state_.health, state_.stats, state_.setup_status, state_.setup_loaded, palette_, state_.ui_lang);
    }

    const etch::Vec2 shake = fx_.shake_offset();
    const bool apply_shake = (std::fabs(shake.x) > 0.05f || std::fabs(shake.y) > 0.05f);
    if (apply_shake) {
        etch::push_layer({.translate = shake});
    }

    etch::begin_box({
        .id = etch::id("prismt_studio_root"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(viewport_size.x),
        .height = etch::Sizing::fixed(viewport_size.y),
        .background = palette_.canvas,
        .clip_children = true,
    });
    etch::set_a11y_override({
        .element_id = etch::id("prismt_studio_root"),
        .role = etch::A11yRole::Window,
        .label = etch::str_lit("Prism-T Studio"),
        .has_role = true,
        .has_label = true,
    });

    render_title_bar_();
    render_workspace_();
    render_status_bar_();

    render_modals_();
    render_drag_drop_overlay_();
    render_toasts_();
    fx_.render_overlay(ctx_, {0.0f, 0.0f, viewport_size.x, viewport_size.y}, palette_, &fonts_);

    etch::end_box();

    if (apply_shake) {
        etch::pop_layer();
    }
}

void StudioApp::render_title_bar_() {
    const uint32_t kTitleBarId = etch::id("prismt_title_bar");
    bool titlebar_open = false;
    if (window_ != nullptr) {
        titlebar_open = etch::begin_title_bar({
            .id = kTitleBarId,
            .height_px = 38.0f,
            .padding = {.left = 10.0f, .right = 0.0f, .top = 0.0f, .bottom = 0.0f},
            .gap = 8.0f,
            .background = palette_.chrome,
            .border_bottom_color = palette_.border,
            .show_bottom_border = true,
            .window = window_,
        });
    } else {
        etch::begin_box({
            .id = kTitleBarId,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(38.0f),
            .padding = {.left = 10.0f, .right = 10.0f, .top = 0.0f, .bottom = 0.0f},
            .gap = 8.0f,
            .align_y = etch::AlignY::Center,
            .background = palette_.chrome,
            .border_color = palette_.border,
            .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
        });
        titlebar_open = true;
    }

    if (!titlebar_open) return;

    etch::set_a11y_override({
        .element_id = kTitleBarId,
        .role = etch::A11yRole::Toolbar,
        .label = etch::str_lit("Studio Title Bar"),
        .has_role = true,
        .has_label = true,
    });

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(24.0f),
        .padding = etch::Padding::xy(5.0f, 0.0f),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.surface,
        .border_color = palette_.dark ? palette_.primary : palette_.ink,
        .border_width = 1.5f,
        .radius = etch::Corners::all(6.0f),
        .continuous_corners = true,
        .shadows = {{.offset = {2.0f, 2.0f}, .blur_px = 0.0f, .color = palette_.offset_shadow}},
        .shadow_count = 1u,
    });
    etch::icon({.icon_id = icons_.prism_logo, .size_px = 14.0f, .color = palette_.primary});
    etch::end_box();

    etch::text(etch::str_lit("PRISM-T"), {
        .color = palette_.ink,
        .font_size_px = 13.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.9f,
        .wrap = false,
    });

    etch::box({
        .width = etch::Sizing::fixed(1.0f),
        .height = etch::Sizing::fixed(14.0f),
        .background = palette_.border_strong,
    });

    const UiLang lang = state_.ui_lang;
    const Work* w = current_work_();
    const PageSummary* pg = current_page_summary_();
    std::string crumb;
    if (!state_.previewing_job_id.empty()) {
        crumb = !state_.previewing_work_title.empty()
                    ? state_.previewing_work_title
                    : tr_cstr(lang, "正在导入翻译", "Importing Translation");
        if (!state_.previewing_filename.empty()) {
            crumb += "  /  " + state_.previewing_filename;
        }
    } else {
        crumb = w ? w->title
                  : (state_.demo_mode ? tr_cstr(lang, "演示工作区", "Demo Workspace")
                                      : tr_cstr(lang, "未选择作品", "No Work Selected"));
        if (pg && !pg->filename.empty()) {
            crumb += "  /  " + pg->filename;
        }
    }
    etch::begin_box({
        .width = etch::Sizing::fit(0.0f, 260.0f),
        .height = etch::Sizing::fixed(24.0f),
        .align_y = etch::AlignY::Center,
        .shrink_width = true,
    });
    etch::text(to_etch_str(crumb), {
        .color = palette_.ink_secondary,
        .font_size_px = 12.0f,
        .font_id = fonts_.sans,
        .wrap = false,
        .ellipsis = true,
    });
    etch::end_box();

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f), .window_drag_passthrough = true});

    const uint32_t kCmdBarId = etch::id("prismt_title_cmd_bar");
    if (etch::hovered(kCmdBarId)) etch::set_cursor(etch::Cursor::Hand);
    const float cmd_w = std::clamp(state_.viewport.x * 0.24f, 220.0f, 340.0f);
    etch::begin_box({
        .id = kCmdBarId,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fixed(cmd_w),
        .height = etch::Sizing::fixed(26.0f),
        .padding = etch::Padding::xy(9.0f, 0.0f),
        .gap = 7.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.surface,
        .border_color = etch::hovered(kCmdBarId) ? palette_.primary : palette_.border_strong,
        .border_width = 1.0f,
        .radius = etch::Corners::all(7.0f),
        .focusable = true,
        .continuous_corners = true,
        .hover_background = palette_.elevated,
        .press_scale = 0.99f,
        .transition = etch::SpringSpec::snappy(),
    });
    etch::icon({.icon_id = icons_.search, .size_px = 12.5f, .color = palette_.ink_muted});
    etch::text(tr(lang, "搜索命令、作品、页面...", "Search commands, works, pages..."), {
        .color = palette_.ink_muted,
        .font_size_px = 11.5f,
        .font_id = fonts_.sans,
        .wrap = false,
        .ellipsis = true,
    });
    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
    etch::begin_box({
        .padding = etch::Padding::xy(5.0f, 1.5f),
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(4.0f),
    });
    etch::text(etch::str_lit("Ctrl+K"), {
        .color = palette_.ink_muted,
        .font_size_px = 10.0f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();
    etch::end_box();
    if (etch::clicked(kCmdBarId)) {
        open_modal(ActiveModal::CommandPalette);
    }

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f), .window_drag_passthrough = true});

    if (state_.active_job && (state_.active_job->status == "running" || state_.active_job->status == "queued")) {
        const uint32_t kJobPillId = etch::id("prismt_title_job_pill");
        if (etch::hovered(kJobPillId)) etch::set_cursor(etch::Cursor::Hand);
        const std::string_view stage_sv = tr_stage(lang, state_.active_job->current_stage);
        char job_buf[64] = {};
        std::snprintf(job_buf, sizeof(job_buf), "%d/%d · %.*s",
                      state_.active_job->completed_units,
                      std::max(1, state_.active_job->total_units),
                      static_cast<int>(stage_sv.size()), stage_sv.data());
        etch::begin_box({
            .id = kJobPillId,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::fit(),
            .height = etch::Sizing::fixed(24.0f),
            .padding = etch::Padding::xy(8.0f, 0.0f),
            .gap = 6.0f,
            .align_y = etch::AlignY::Center,
            .background = with_alpha(palette_.impact, palette_.dark ? 44u : 26u),
            .border_color = palette_.impact,
            .border_width = 1.0f,
            .radius = etch::Corners::all(999.0f),
            .focusable = true,
        });
        etch::box({
            .width = etch::Sizing::fixed(6.0f),
            .height = etch::Sizing::fixed(6.0f),
            .background = palette_.impact,
            .radius = etch::Corners::all(3.0f),
        });
        etch::text(etch::str_cstr(job_buf), {
            .color = palette_.dark ? palette_.ink : palette_.impact,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::end_box();
        if (etch::clicked(kJobPillId)) {
            state_.jobs_drawer_open = !state_.jobs_drawer_open;
            canvas_.reset_fit();
        }
    }

    const uint32_t kStatusPillId = etch::id("prismt_title_daemon_pill");
    if (etch::hovered(kStatusPillId)) etch::set_cursor(etch::Cursor::Hand);
    const bool online = state_.daemon_online && state_.health.engine_connected;
    const etch::Color dot_col = state_.demo_mode ? palette_.cyan : (online ? palette_.emerald : palette_.amber);
    etch::Str pill_txt = state_.daemon_launching
        ? tr(lang, "服务启动中...", "Starting...")
        : tr(lang, "等待服务", "Standby");
    if (state_.demo_mode) {
        pill_txt = tr(lang, "演示模式", "Demo");
    } else if (online) {
        pill_txt = state_.health.cuda_available
            ? tr(lang, "引擎就绪 · CUDA", "Engine · CUDA")
            : tr(lang, "引擎就绪 · CPU", "Engine · CPU");
    } else if (state_.daemon_online) {
        pill_txt = (state_.setup_loaded && !state_.setup_status.ready)
            ? tr(lang, "需初始化模型", "Setup Required")
            : tr(lang, "引擎待机", "Engine Standby");
    }
    etch::begin_box({
        .id = kStatusPillId,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(24.0f),
        .padding = etch::Padding::xy(8.0f, 0.0f),
        .gap = 6.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.surface,
        .border_color = online || state_.demo_mode ? palette_.border_strong : palette_.amber,
        .border_width = 1.0f,
        .radius = etch::Corners::all(999.0f),
        .focusable = true,
        .hover_background = palette_.subtle_tint,
    });
    etch::box({
        .width = etch::Sizing::fixed(6.5f),
        .height = etch::Sizing::fixed(6.5f),
        .background = dot_col,
        .radius = etch::Corners::all(3.25f),
    });
    etch::text(pill_txt, {
        .color = palette_.ink,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();
    if (etch::clicked(kStatusPillId)) {
        if (!state_.daemon_online && !state_.demo_mode && !state_.daemon_launching) {
            launch_daemon_now_();
        } else {
            open_modal(ActiveModal::Settings);
        }
    }

    {
        const uint32_t kLangBtnId = etch::id("prismt_tb_lang");
        const bool hov = etch::hovered(kLangBtnId);
        if (hov) etch::set_cursor(etch::Cursor::Hand);
        etch::BoxDesc lang_pill = {};
        lang_pill.id = kLangBtnId;
        lang_pill.axis = etch::Axis::Row;
        lang_pill.width = etch::Sizing::fixed(32.0f);
        lang_pill.height = etch::Sizing::fixed(24.0f);
        lang_pill.align_x = etch::AlignX::Center;
        lang_pill.align_y = etch::AlignY::Center;
        lang_pill.background = palette_.surface;
        lang_pill.hover_background = palette_.subtle_tint;
        lang_pill.border_color = hov ? palette_.impact : (palette_.dark ? palette_.primary : palette_.ink);
        lang_pill.border_width = 1.25f;
        lang_pill.radius = etch::Corners::all(999.0f);
        lang_pill.focusable = true;
        lang_pill.continuous_corners = true;
        lang_pill.press_scale = 0.94f;
        lang_pill.transition = etch::SpringSpec::snappy();
        lang_pill.shadow_count = 1u;
        lang_pill.shadows[0] = etch::ShadowLayer{
            .offset = {1.5f, 1.5f},
            .blur_px = 0.0f,
            .spread_px = 0.0f,
            .color = palette_.offset_shadow,
            .inset = false,
        };
        etch::begin_box(lang_pill);
        etch::text(tr(lang, "中", "EN"), {
            .color = palette_.primary,
            .font_size_px = (lang == UiLang::Zh) ? 11.5f : 10.5f,
            .font_id = fonts_.bold,
            .wrap = false,
        });
        etch::end_box();
        etch::set_tooltip(kLangBtnId, tr(lang, "切换界面语言：中 / EN (Ctrl+Shift+G)", "Switch UI Language: 中 / EN (Ctrl+Shift+G)"));
        if (etch::clicked(kLangBtnId)) {
            toggle_language();
        }
    }

    if (titlebar_icon_button(etch::id("prismt_tb_vfx"), icons_.spark_vfx, state_.vfx_enabled, palette_.impact, palette_,
                             tr_cstr(lang, "开启/关闭作画 VFX 特效", "Toggle Sakuga VFX"))) {
        state_.vfx_enabled = !state_.vfx_enabled;
        fx_.set_enabled(state_.vfx_enabled);
    }
    if (titlebar_icon_button(etch::id("prismt_tb_theme"), state_.dark_mode ? icons_.sun : icons_.moon, false, palette_.primary, palette_,
                             tr_cstr(lang, "切换浅色作画纸 / 午夜墨黑主题 (Ctrl+Shift+L)", "Toggle Paper / Midnight Ink (Ctrl+Shift+L)"))) {
        toggle_theme();
    }
    if (titlebar_icon_button(etch::id("prismt_tb_settings"), icons_.settings, state_.active_modal == ActiveModal::Settings, palette_.primary, palette_,
                             tr_cstr(lang, "工作室与模型设置 (Ctrl+,)", "Studio & LLM Settings (Ctrl+,)"))) {
        open_modal(ActiveModal::Settings);
    }
    if (titlebar_icon_button(etch::id("prismt_tb_about"), icons_.info, state_.active_modal == ActiveModal::About, palette_.impact, palette_,
                             tr_cstr(lang, "关于 Prism-T 与检查更新", "About Prism-T & Updates"))) {
        open_modal(ActiveModal::About);
    }

    if (window_ != nullptr) {
        const auto cap = etch::window_caption_buttons({
            .id = etch::id("prismt_win_caption"),
            .button_width_px = 44.0f,
            .height_px = 38.0f,
            .icon_color = palette_.ink_secondary,
            .hover_bg = palette_.subtle_tint,
            .active_bg = palette_.border,
            .window = window_,
        });
        if (cap.close_clicked) {
            state_.should_quit = true;
        }
        etch::end_title_bar();
    } else {
        etch::end_box();
    }
}

void StudioApp::render_workspace_() {
    etch::begin_box({
        .id = etch::id("prismt_workspace_body"),
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .clip_children = true,
    });

    auto render_center_and_right = [&]() {
        if (state_.right_dock_open) {
            etch::begin_split({
                .id = etch::id("prismt_split_center_right"),
                .axis = etch::Axis::Row,
                .width = etch::Sizing::grow(),
                .height = etch::Sizing::grow(),
                .min_first_px = 360.0f,
                .min_second_px = 290.0f,
                .divider_size_px = 1.0f,
                .divider_color = palette_.border,
                .divider_hover_color = palette_.primary,
                .divider_active_color = palette_.impact,
                .divider_hit_px = 7.0f,
                .sizing = etch::SplitSizing::SecondFixedPx,
                .extent_px = &state_.right_dock_width,
                .default_extent_px = 356.0f,
                .show_grip = false,
                .hover_highlight_px = 3.0f,
            });
            render_center_column_();
            etch::split_second();
            render_right_dock_();
            etch::end_split();
        } else {
            render_center_column_();
        }
    };

    if (state_.left_dock_open) {
        etch::begin_split({
            .id = etch::id("prismt_split_left_main"),
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::grow(),
            .min_first_px = 210.0f,
            .min_second_px = 460.0f,
            .divider_size_px = 1.0f,
            .divider_color = palette_.border,
            .divider_hover_color = palette_.primary,
            .divider_active_color = palette_.impact,
            .divider_hit_px = 7.0f,
            .sizing = etch::SplitSizing::FirstFixedPx,
            .extent_px = &state_.left_dock_width,
            .default_extent_px = 276.0f,
            .show_grip = false,
            .hover_highlight_px = 3.0f,
        });
        render_left_dock_();
        etch::split_second();
        render_center_and_right();
        etch::end_split();
    } else {
        render_center_and_right();
    }

    etch::end_box();
}

void StudioApp::render_center_column_() {
    etch::begin_box({
        .id = etch::id("prismt_center_col"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::grow(),
        .background = palette_.canvas,
        .clip_children = true,
    });

    render_stage_toolbar_();

    auto render_stage_area = [&]() {
        if (canvas_.has_images() || state_.active_dom.has_value()) {
            const etch::Rect prev_b = etch::element_bounds(etch::id("prismt_manga_stage_canvas"));
            const float est_w = std::max(320.0f, state_.viewport.x - (state_.left_dock_open ? state_.left_dock_width : 0.0f) - (state_.right_dock_open ? state_.right_dock_width : 0.0f));
            const float est_h = std::max(240.0f, state_.viewport.y - 100.0f - (state_.jobs_drawer_open ? state_.jobs_drawer_height : 0.0f));
            const etch::Rect hint = (prev_b.w > 20.0f && prev_b.h > 20.0f)
                ? prev_b
                : etch::Rect{state_.left_dock_open ? state_.left_dock_width : 0.0f, 76.0f, est_w, est_h};

            if (prev_b.w > 20.0f && prev_b.h > 20.0f) {
                if (state_.last_canvas_size.x > 1.0f &&
                    (std::fabs(prev_b.w - state_.last_canvas_size.x) > 28.0f ||
                     std::fabs(prev_b.h - state_.last_canvas_size.y) > 28.0f)) {
                    canvas_.reset_fit();
                }
                state_.last_canvas_size = {prev_b.w, prev_b.h};
            }

            const bool busy = state_.busy_rerender || state_.busy_retranslate || state_.busy_translate_box ||
                              is_canvas_busy_for_active_job(state_);
            const MangaCanvasInteraction inter = canvas_.render({
                .ctx = ctx_,
                .viewport_hint = hint,
                .dom = state_.active_dom ? &(*state_.active_dom) : nullptr,
                .selected_node_idx = state_.selected_node_idx,
                .view_mode = state_.view_mode,
                .slash_diagonal = state_.slash_diagonal,
                .tool = state_.tool,
                .show_boxes = state_.show_boxes,
                .show_flow_dag = state_.show_flow_dag,
                .loupe_enabled = state_.loupe_enabled,
                .job_busy = busy,
                .palette = palette_,
                .fonts = fonts_,
                .icons = icons_,
                .fx = &fx_,
                .dt = 1.0f / 60.0f,
                .ui_lang = state_.ui_lang,
            });

            state_.last_canvas_zoom = inter.current_zoom;

            if (inter.selection_changed) {
                select_node_(inter.selected_node_index);
                if (inter.selected_node_index >= 0) {
                    state_.right_tab = RightDockTab::Bubble;
                }
            }
            if (inter.node_double_clicked && inter.selected_node_index >= 0) {
                state_.right_dock_open = true;
                state_.right_tab = RightDockTab::Bubble;
                etch::request_focus(etch::id("prismt_bubble_target_input"));
            }
            if (inter.node_bbox_committed && state_.active_dom && inter.edited_index < state_.active_dom->nodes.size()) {
                push_undo_snapshot_();
                TextNodeView updated = state_.active_dom->nodes[inter.edited_index];
                updated.bbox = inter.new_bbox;
                state_.active_dom->apply_node_edit(inter.edited_index, updated);
                select_node_(static_cast<int>(inter.edited_index));
                commit_node_edit_(false, false);
            }
            if (inter.new_box_drawn && state_.active_dom) {
                push_undo_snapshot_();
                TextNodeView manual;
                int next_order = 1;
                if (!state_.active_dom->nodes.empty()) {
                    int max_ord = state_.active_dom->nodes[0].reading_order;
                    for (const auto& existing : state_.active_dom->nodes) {
                        if (existing.reading_order > max_ord) max_ord = existing.reading_order;
                    }
                    next_order = max_ord + 1;
                }
                manual.reading_order = next_order;
                manual.bbox = inter.drawn_bbox;
                manual.bubble_kind = "speech_oval";
                manual.track = TextTrack::Primary;
                manual.style.orientation = (inter.drawn_bbox[3] >= inter.drawn_bbox[2]) ? "vertical" : "horizontal";
                state_.active_dom->add_manual_node(manual);
                const int new_idx = static_cast<int>(state_.active_dom->nodes.size()) - 1;
                select_node_(new_idx);
                state_.tool = CanvasTool::Select;
                state_.right_dock_open = true;
                state_.right_tab = RightDockTab::Bubble;
                if (!state_.demo_mode) {
                    vision_ocr_selected_node_();
                } else {
                    push_toast_(tr_cstr(state_.ui_lang, "已新建手动气泡框", "Manual Box Added"),
                                tr_cstr(state_.ui_lang, "编辑译文后按 Ctrl+Enter 立即重渲", "Edit translation and press Ctrl+Enter to typeset"),
                                ToastLevel::Info);
                }
            }
        } else {
            render_welcome_stage_();
        }
    };

    if (state_.jobs_drawer_open) {
        etch::begin_split({
            .id = etch::id("prismt_split_stage_jobs"),
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::grow(),
            .min_first_px = 210.0f,
            .min_second_px = 132.0f,
            .divider_size_px = 1.0f,
            .divider_color = palette_.border,
            .divider_hover_color = palette_.primary,
            .divider_active_color = palette_.impact,
            .divider_hit_px = 7.0f,
            .sizing = etch::SplitSizing::SecondFixedPx,
            .extent_px = &state_.jobs_drawer_height,
            .default_extent_px = 196.0f,
            .show_grip = false,
            .hover_highlight_px = 3.0f,
        });
        render_stage_area();
        etch::split_second();
        render_jobs_drawer_();
        etch::end_split();
    } else {
        render_stage_area();
    }

    etch::end_box();
}

void StudioApp::render_status_bar_() {
    const uint32_t kStatusBarId = etch::id("prismt_status_bar");
    etch::begin_box({
        .id = kStatusBarId,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(24.0f),
        .padding = etch::Padding::xy(8.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_sides = {0.0f, 0.0f, 1.0f, 0.0f},
    });
    etch::set_a11y_override({
        .element_id = kStatusBarId,
        .role = etch::A11yRole::Status,
        .label = etch::str_lit("Studio Status Bar"),
        .has_role = true,
        .has_label = true,
    });

    auto status_toggle = [&](uint32_t id, uint16_t icon, const char* label, bool on) -> bool {
        const bool hov = etch::hovered(id);
        if (hov) etch::set_cursor(etch::Cursor::Hand);
        etch::begin_box({
            .id = id,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::fit(),
            .height = etch::Sizing::fixed(18.0f),
            .padding = etch::Padding::xy(6.0f, 0.0f),
            .gap = 4.0f,
            .align_y = etch::AlignY::Center,
            .background = on ? with_alpha(palette_.primary, palette_.dark ? 44u : 24u) : etch::Color::transparent(),
            .radius = etch::Corners::all(4.0f),
            .hover_background = palette_.subtle_tint,
        });
        if (icon != etch::kInvalidIcon) {
            etch::icon({.icon_id = icon, .size_px = 11.0f, .color = on ? palette_.primary : palette_.ink_muted});
        }
        etch::text(etch::str_cstr(label), {
            .color = on ? palette_.ink : palette_.ink_muted,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::end_box();
        return etch::clicked(id);
    };

    const UiLang lang = state_.ui_lang;
    if (status_toggle(etch::id("prismt_sb_left"), icons_.panel_left, tr_cstr(lang, "目录", "Catalog"), state_.left_dock_open)) {
        state_.left_dock_open = !state_.left_dock_open;
        canvas_.reset_fit();
    }
    if (status_toggle(etch::id("prismt_sb_jobs"), icons_.terminal,
                      state_.active_job ? tr_cstr(lang, "任务 (运行中)", "Jobs (Live)") : tr_cstr(lang, "任务", "Jobs"),
                      state_.jobs_drawer_open)) {
        state_.jobs_drawer_open = !state_.jobs_drawer_open;
        canvas_.reset_fit();
    }
    if (status_toggle(etch::id("prismt_sb_right"), icons_.panel_right, tr_cstr(lang, "检查器", "Inspector"), state_.right_dock_open)) {
        state_.right_dock_open = !state_.right_dock_open;
        canvas_.reset_fit();
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(12.0f), .background = palette_.border_strong});

    const char* tool_name = (state_.tool == CanvasTool::DrawBox) ? tr_cstr(lang, "框选", "DRAW BOX")
                          : ((state_.tool == CanvasTool::Pan) ? tr_cstr(lang, "平移", "PAN") : tr_cstr(lang, "选择", "SELECT"));
    char page_info[96] = {};
    if (state_.active_dom) {
        std::snprintf(page_info, sizeof(page_info), "%s · %dx%d · %.0f%%",
                      tool_name, state_.active_dom->width, state_.active_dom->height,
                      state_.last_canvas_zoom * 100.0f);
    } else if (canvas_.has_images() && canvas_.page_width() > 0u) {
        std::snprintf(page_info, sizeof(page_info), "%s · %ux%u · %.0f%%",
                      tool_name, canvas_.page_width(), canvas_.page_height(),
                      state_.last_canvas_zoom * 100.0f);
    } else {
        std::snprintf(page_info, sizeof(page_info), "%s · %s", tool_name, tr_cstr(lang, "就绪", "Ready"));
    }
    etch::text(etch::str_cstr(page_info), {
        .color = palette_.ink_secondary,
        .font_size_px = 10.5f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});

    if (state_.active_dom) {
        const bool exact_ok = (state_.active_dom->metrics.unmasked_linf == 0);
        const etch::Color seal_col = exact_ok ? palette_.cyan : palette_.danger;
        etch::begin_box({
            .axis = etch::Axis::Row,
            .height = etch::Sizing::fixed(17.0f),
            .padding = etch::Padding::xy(6.0f, 0.0f),
            .gap = 4.0f,
            .align_y = etch::AlignY::Center,
            .background = with_alpha(seal_col, palette_.dark ? 36u : 24u),
            .border_color = with_alpha(seal_col, 140u),
            .border_width = 1.0f,
            .radius = etch::Corners::all(999.0f),
        });
        etch::icon({.icon_id = icons_.shield_exact, .size_px = 10.0f, .color = seal_col});
        etch::text(exact_ok ? etch::str_lit("L_inf == 0") : etch::str_lit("L_inf > 0"), {
            .color = seal_col,
            .font_size_px = 10.0f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::end_box();

        char node_buf[64] = {};
        if (lang == UiLang::Zh) {
            std::snprintf(node_buf, sizeof(node_buf), "%zu 节点 · %d 待审",
                          state_.active_dom->nodes.size(),
                          state_.active_dom->metrics.needs_review_nodes);
        } else {
            std::snprintf(node_buf, sizeof(node_buf), "%zu nodes · %d review",
                          state_.active_dom->nodes.size(),
                          state_.active_dom->metrics.needs_review_nodes);
        }
        etch::text(etch::str_cstr(node_buf), {
            .color = state_.active_dom->metrics.needs_review_nodes > 0 ? palette_.amber : palette_.ink_muted,
            .font_size_px = 10.5f,
            .font_id = fonts_.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(12.0f), .background = palette_.border_strong});

    etch::Color conn_dot = palette_.amber;
    etch::Str conn_txt = state_.daemon_launching ? tr(lang, "启动中", "Starting") : tr(lang, "待连接", "Offline");
    if (state_.sse_connected) {
        conn_dot = palette_.emerald;
        conn_txt = tr(lang, "实时同步", "Synced");
    } else if (state_.daemon_online) {
        conn_dot = palette_.cyan;
        conn_txt = tr(lang, "已连接", "Connected");
    } else if (state_.demo_mode) {
        conn_dot = palette_.primary;
        conn_txt = tr(lang, "演示", "Demo");
    }
    etch::begin_box({
        .axis = etch::Axis::Row,
        .gap = 5.0f,
        .align_y = etch::AlignY::Center,
    });
    etch::box({
        .width = etch::Sizing::fixed(6.0f),
        .height = etch::Sizing::fixed(6.0f),
        .background = conn_dot,
        .radius = etch::Corners::all(3.0f),
    });
    etch::text(conn_txt, {
        .color = palette_.ink_muted,
        .font_size_px = 10.0f,
        .font_id = fonts_.mono,
        .wrap = false,
    });
    etch::end_box();

    const uint32_t kVerBtnId = etch::id("prismt_sb_version");
    const bool ver_hov = etch::hovered(kVerBtnId);
    if (ver_hov) etch::set_cursor(etch::Cursor::Hand);
    etch::begin_box({
        .id = kVerBtnId,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(18.0f),
        .padding = etch::Padding::xy(6.0f, 0.0f),
        .gap = 4.0f,
        .align_y = etch::AlignY::Center,
        .background = ver_hov ? palette_.subtle_tint : etch::Color::transparent(),
        .radius = etch::Corners::all(4.0f),
        .focusable = true,
    });
    if (state_.update_check.update_available) {
        etch::box({
            .width = etch::Sizing::fixed(5.5f),
            .height = etch::Sizing::fixed(5.5f),
            .background = palette_.impact,
            .radius = etch::Corners::all(3.0f),
        });
    }
    etch::text(etch::str_lit("v" PRISMT_APP_VERSION), {
        .color = ver_hov ? palette_.primary : palette_.ink_muted,
        .font_size_px = 10.0f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    etch::end_box();
    etch::set_tooltip(kVerBtnId, tr(lang, "关于 Prism-T v" PRISMT_APP_VERSION " 与检查更新",
                                    "About Prism-T v" PRISMT_APP_VERSION " & Check for Updates"));
    if (etch::clicked(kVerBtnId)) {
        open_modal(ActiveModal::About);
    }

    etch::end_box();
}

void StudioApp::render_toasts_() {
    if (state_.toasts.empty()) return;

    etch::begin_box({
        .id = etch::id("prismt_toast_stack"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(330.0f),
        .height = etch::Sizing::fit(),
        .gap = 8.0f,
        .z_index = 220,
        .pointer_passthrough = true,
        .hitbox_behavior = etch::HitboxBehavior::Passthrough,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::trbl(0.0f, 16.0f, 36.0f, 0.0f,
                                     etch::InsetFlag_Right | etch::InsetFlag_Bottom),
    });

    for (const auto& t : state_.toasts) {
        const float rem = std::max(0.0f, t.life - t.age);
        const float enter_t = std::clamp(t.age / 0.16f, 0.0f, 1.0f);
        const float exit_t = std::clamp(rem / 0.25f, 0.0f, 1.0f);
        const float alpha = enter_t * exit_t;

        etch::Color stripe = palette_.primary;
        uint16_t ic = icons_.info;
        switch (t.level) {
            case ToastLevel::Info:    stripe = palette_.primary; ic = icons_.info; break;
            case ToastLevel::Success: stripe = palette_.emerald; ic = icons_.check_circle; break;
            case ToastLevel::Warn:    stripe = palette_.amber;   ic = icons_.alert_triangle; break;
            case ToastLevel::Error:   stripe = palette_.danger;  ic = icons_.alert_circle; break;
        }

        etch::push_layer({
            .opacity = alpha,
            .translate = {(1.0f - enter_t) * 24.0f, 0.0f},
        });
        etch::BoxDesc card = {};
        card.id = etch::id_index(etch::id("prismt_toast_card"), t.id);
        card.axis = etch::Axis::Row;
        card.width = etch::Sizing::grow();
        card.height = etch::Sizing::fit();
        card.padding = etch::Padding::xy(10.0f, 9.0f);
        card.gap = 9.0f;
        card.align_y = etch::AlignY::Center;
        card.background = palette_.surface;
        card.border_color = palette_.dark ? stripe : palette_.ink;
        card.border_width = 1.5f;
        card.radius = etch::Corners::all(9.0f);
        card.continuous_corners = true;
        apply_comic_card_shadows(card, palette_, 0.9f);
        etch::begin_box(card);

        etch::box({
            .width = etch::Sizing::fixed(3.5f),
            .height = etch::Sizing::fixed(26.0f),
            .background = stripe,
            .radius = etch::Corners::all(2.0f),
        });
        etch::icon({.icon_id = ic, .size_px = 16.0f, .color = stripe});

        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .gap = 2.0f,
            .shrink_width = true,
        });
        etch::text(to_etch_str(t.title), {
            .color = palette_.ink,
            .font_size_px = 12.0f,
            .font_id = fonts_.bold,
            .wrap = false,
            .ellipsis = true,
        });
        if (!t.detail.empty()) {
            etch::text(to_etch_str(t.detail), {
                .color = palette_.ink_secondary,
                .font_size_px = 11.0f,
                .font_id = fonts_.sans,
                .wrap = true,
                .max_lines = 2u,
            });
        }
        etch::end_box();
        etch::end_box();
        etch::pop_layer();
    }

    etch::end_box();
}

void StudioApp::render_drag_drop_overlay_() {
    if (!etch::is_os_dragging()) return;

    etch::begin_box({
        .id = etch::id("prismt_drag_drop_overlay"),
        .axis = etch::Axis::Col,
        .width = etch::Sizing::fixed(state_.viewport.x),
        .height = etch::Sizing::fixed(state_.viewport.y),
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = palette_.dark ? etch::Color::rgba8(12, 10, 28, 175) : etch::Color::rgba8(248, 247, 252, 185),
        .z_index = 210,
        .pointer_passthrough = true,
        .backdrop_blur = 8.0f,
        .hitbox_behavior = etch::HitboxBehavior::Passthrough,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::all(0.0f),
    });

    etch::BoxDesc card = {};
    card.axis = etch::Axis::Col;
    card.width = etch::Sizing::fixed(420.0f);
    card.padding = etch::Padding::all(28.0f);
    card.gap = 10.0f;
    card.align_x = etch::AlignX::Center;
    card.background = palette_.surface;
    card.border_color = palette_.impact;
    card.border_width = 2.0f;
    card.border_dash_px = 8.0f;
    card.border_gap_px = 5.0f;
    card.radius = etch::Corners::all(14.0f);
    card.continuous_corners = true;
    apply_comic_card_shadows(card, palette_, 1.5f);
    etch::begin_box(card);

    const UiLang lang = state_.ui_lang;
    etch::icon({.icon_id = icons_.upload, .size_px = 34.0f, .color = palette_.impact});
    etch::text(tr(lang, "拖放漫画图片、文件夹或 CBZ 归档包", "DROP MANGA IMAGES, FOLDER, OR CBZ ARCHIVE"), {
        .color = palette_.ink,
        .font_size_px = 15.0f,
        .font_id = fonts_.bold,
        .letter_spacing = 0.6f,
        .wrap = false,
    });
    etch::text(tr(lang, "文件夹 · PNG · JPG · WebP · CBZ · ZIP  ->  立即加入 Prism-T 翻译队列",
                  "Folder · PNG · JPG · WebP · CBZ · ZIP  ->  Instant Prism-T Queue"), {
        .color = palette_.ink_muted,
        .font_size_px = 11.5f,
        .font_id = fonts_.mono,
        .wrap = false,
    });
    etch::end_box();

    etch::end_box();
}

}
