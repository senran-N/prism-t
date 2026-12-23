#pragma once

#include "daemon_bridge.h"
#include "inlay_panels.h"
#include "manga_canvas.h"
#include "studio_state.h"
#include "theme.h"
#include "reader.h"
#include "reading_progress.h"
#include "vfx.h"

#include <etch/etch.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

struct SDL_Window;

namespace prismt {

enum class PaletteEntryKind : uint8_t {
    Command = 0,
    Work = 1,
    Page = 2,
};

class StudioApp {
public:
    StudioApp() = default;
    ~StudioApp() noexcept;

    StudioApp(const StudioApp&) = delete;
    StudioApp& operator=(const StudioApp&) = delete;

    void init(etch::Context* ctx, SDL_Window* window, const LaunchOptions& opts);
    void shutdown();

    void load_demo_workspace();
    void tick_and_render(float dt, etch::Vec2 viewport_size);

    int32_t next_wait_timeout_ms() const noexcept;
    bool should_quit() const noexcept { return state_.should_quit; }

    const MangaPalette& palette() const noexcept { return palette_; }
    const StudioState& state() const noexcept { return state_; }
    StudioState& state() noexcept { return state_; }
    const StudioFonts& fonts() const noexcept { return fonts_; }
    const StudioIcons& icons() const noexcept { return icons_; }
    const StudioInlayPanels& inlay_panels() const noexcept { return inlay_panels_; }
    const ReaderState& reader() const noexcept {return reader_;}
    MangaCanvas& canvas() noexcept { return canvas_; }
    SakugaFxEngine& fx() noexcept { return fx_; }
    DaemonBridge& bridge() noexcept { return bridge_; }

    void trigger_demo_burst(const char* custom_sfx = nullptr) noexcept;
    void open_modal(ActiveModal modal) noexcept;
    void close_modal() noexcept;
    void set_view_mode(StageViewMode mode, bool trigger_fx = true) noexcept;
    void toggle_theme() noexcept;
    void set_language(UiLang lang, bool trigger_fx = true) noexcept;
    void toggle_language() noexcept;

    struct BilingualCommandMeta {
        uint32_t id = 0u;
        const char* name = "";
        const char* title_zh = "";
        const char* category_zh = "";
        const char* title_en = "";
        const char* category_en = "";
        uint16_t shortcut_mods = 0u;
        uint32_t shortcut_keycode = 0u;
        bool allow_when_typing = false;
        bool palette_hidden = false;
    };

    struct PaletteEntry {
        PaletteEntryKind kind = PaletteEntryKind::Command;
        uint32_t cmd_id = 0u;
        int64_t entity_id = 0;
        std::string title;
        std::string category;
        std::string title_zh;
        std::string category_zh;
        std::string title_en;
        std::string category_en;
        std::string shortcut;
        uint16_t icon_id = etch::kInvalidIcon;
        int32_t score = 0;
    };

    static const std::vector<BilingualCommandMeta>& command_catalog();
    std::vector<PaletteEntry> query_palette(std::string_view query) const;

private:
    ReadingProgress progress_;
    ReaderState reader_;
    std::vector<ReaderFrame> retired_frames_;
    bool reader_on_start_ = false;
    uint32_t book_request_=0;
    std::string book_url_;
    uint32_t reader_chapter_request_ = 0;
    void open_reader_(bool online);
    void reader_loaded_(uint32_t id, ReaderImagePayload& p, const std::string& error);
    void reader_prefetch_();
    void reader_chapter_(int delta);
    void render_reader_(float dt);
    void close_reader_();
    void clear_reader_frames_();
    void pick_extension_(PendingDialogKind kind);
    void register_commands_();
    void apply_locale_strings_() noexcept;
    void handle_triggered_commands_();
    void drain_daemon_events_();
    void handle_daemon_event_(DaemonEvent&& ev);
    void apply_jobs_(JobFeed feed);
    void poll_file_dialogs_();
    void poll_dropped_files_();
    void tick_toasts_(float dt) noexcept;
    void tick_background_polls_(float dt);
    void sync_node_draft_if_needed_(bool force = false);
    void replace_editor_page_(PageDomModel page);
    void reload_conflicted_page_(int64_t page_id);
    uint32_t submit_page_write_(bool review_only = false, bool mark_reviewed = false);
    void refresh_local_token_if_needed_();

    void select_work_(int64_t work_id, bool auto_load_first_page = true);
    void select_page_(int64_t page_id, bool reload = false);
    void clear_page_view_();
    void load_view_images_();
    void step_page_(int delta);
    void select_node_(int node_idx) noexcept;
    void push_undo_snapshot_();
    void undo_page_edit_();
    void redo_page_edit_();
    void move_selected_node_order_(int delta);
    void commit_node_edit_(bool mark_reviewed = false, bool push_undo = true);
    void delete_selected_node_();
    void vision_ocr_selected_node_(bool fill_remaining = false);
    void fill_remaining_();
    void refresh_composite_();
    void update_preview_();
    void reset_preview_();
    void restore_bubble_style_();
    struct DraftPreview {
        std::map<size_t, TextNodeView> edits;
        std::chrono::steady_clock::time_point deadline;
        uint32_t request = 0;
        bool waiting = false, ready = false, compare = false;
        std::string error;
        std::vector<double> font_sizes;
    } preview_;
    uint32_t plate_request_ = 0, original_request_ = 0;
    void retranslate_active_page_();
    void refine_selected_node_(std::string_view instruction_override = {}, std::string_view style_override = {});
    void fetch_selected_node_alternatives_();
    void open_folder_import_dialog_();
    void start_export_dialog_(PendingDialogKind kind);
    void launch_daemon_now_();
    void trigger_setup_install_();
    void trigger_setup_cancel_();
    void trigger_update_check_(bool open_about_modal = false);
    void open_source_view_(SourceView view);
    void sync_source_titles_();
    void start_source_import_(bool analyze_only);
    void push_toast_(std::string title, std::string detail, ToastLevel level, float life = 4.2f);
    void update_window_progress_() noexcept;

    const Work* current_work_() const noexcept;
    const PageSummary* current_page_summary_() const noexcept;
    TextNodeView* current_node_mut_() noexcept;
    const TextNodeView* current_node_() const noexcept;

    void render_title_bar_();
    void render_workspace_();
    void render_center_column_();
    void render_status_bar_();
    void render_toasts_();
    void render_drag_drop_overlay_();

    void render_left_dock_();
    void render_works_tab_();
    void render_pages_tab_();
    void switch_page_(StudioPage page);
    void render_reading_hub_();
    void render_source_library_();
    void render_search_results_();
    std::string library_key_(int64_t id, int64_t first_page) const;
    int shelf_position_(const Work& work);
    void render_shelf_rows_();
    InlayImageResult resolve_cover_(int64_t page, int64_t source, const std::string& url);
    void render_bookshelf_(std::span<const Work* const> matches = {});
    void start_search_();
    void stop_search_();
    void read_work_(const Work& work);
    void edit_book_(int64_t work_id, int64_t page_id);
    void enter_book_(int64_t work_id, const std::string& title, const std::vector<PageSummary>& pages, bool resume);
    void render_cover_(int64_t page, int64_t source, const std::string& url, float width, float height,
                       size_t index);
    void source_back_();
    void render_stage_toolbar_();
    void render_setup_controls_(bool settings);
    void render_welcome_stage_();
    void render_right_dock_();
    void render_bubble_tab_();
    void render_ink_picker_(const TextNodeView& node);
    struct InkPicker {
        bool outline = false, sampling = false;
        uint32_t node = 0;
        std::array<int, 4> last = {-1, -1, -1, -1};
        float hue = 0, saturation = 0, value = 0;
        char hex[12] = {};
        char channels[4][8] = {};
        std::vector<std::array<int,4>> swatches;
        float texture_hue = -1;
        etch::LoadedTexture plane, spectrum;
        std::shared_ptr<etch::DecodedImage> original;
    } picker_;
    void render_narrative_tab_();
    void render_quality_tab_();
    void render_jobs_drawer_();

    void render_modals_();
    void render_command_palette_(float opacity);
    void render_import_modal_(float opacity);
    void render_model_picker_();
    void render_settings_modal_(float opacity);
    void render_about_modal_(float opacity);

    void execute_command_id_(uint32_t cmd_id);
    std::string format_shortcut_hint_(uint16_t mods, uint32_t keycode) const;

    etch::Context* ctx_ = nullptr;
    SDL_Window* window_ = nullptr;
    bool initialized_ = false;

    StudioState state_;
    ManagedDaemonProcess managed_daemon_;
    DaemonBridge bridge_;
    SakugaFxEngine fx_;
    MangaCanvas canvas_;
    StudioInlayPanels inlay_panels_;

    StudioFonts fonts_ = {};
    StudioIcons icons_ = {};
    MangaPalette palette_ = sakuga_paper_palette();
};

}
