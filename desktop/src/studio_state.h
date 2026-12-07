#pragma once

#include "domain.h"
#include "i18n.h"
#include "manga_canvas.h"

#include <etch/etch.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace prismt {

enum class LeftDockTab : uint8_t {
    Works = 0,
    Pages = 1,
    Sources = 2,
};

enum class RightDockTab : uint8_t {
    Bubble = 0,
    Narrative = 1,
    Quality = 2,
};

enum class ActiveModal : uint8_t {
    None = 0,
    CommandPalette = 1,
    ImportTranslate = 2,
    Settings = 3,
    About = 4,
};

enum class SettingsTab : uint8_t {
    Model = 0,
    Performance = 1,
    General = 2,
    Network = 3,
};

enum class PendingDialogKind : uint8_t {
    None = 0,
    ImportFiles = 1,
    ImportRefFiles = 2,
    SavePsd = 3,
    SaveCbz = 4,
    SaveCompositePng = 5,
    ImportFolder = 6,
    BatchExportFolder = 7,
};

enum class ToastLevel : uint8_t {
    Info = 0,
    Success = 1,
    Warn = 2,
    Error = 3,
};

struct LaunchOptions {
    std::string server_url = "http://127.0.0.1:3090";
    std::string admin_token;
    std::string repo_root;
    bool demo_mode = false;
    std::string headless_png;
    uint32_t width = 1440u;
    uint32_t height = 900u;
    bool dark_mode = false;
    UiLang ui_lang = UiLang::Zh;
    StageViewMode initial_view = StageViewMode::Split;
    RightDockTab initial_right_tab = RightDockTab::Bubble;
    LeftDockTab initial_left_tab = LeftDockTab::Works;
    ActiveModal initial_modal = ActiveModal::None;
    SettingsTab initial_settings_tab = SettingsTab::Model;
    bool open_palette = false;
    bool open_jobs = false;
    bool trigger_burst = false;
    bool autostart_daemon = false;
    std::string gpu_driver;
};

struct StudioToast {
    uint32_t id = 0u;
    std::string title;
    std::string detail;
    ToastLevel level = ToastLevel::Info;
    float age = 0.0f;
    float life = 4.2f;
};

struct ColorSwatch {
    const char* name_zh;
    const char* name_en;
    std::array<int, 4> rgba;
};

inline constexpr std::array<ColorSwatch, 6> kFgColorPresets = {{
    {"墨黑",   "Ink Black",      {15,  14,  28,  255}},
    {"深靛蓝", "Deep Indigo",    {29,  26,  74,  255}},
    {"纯白",   "Pure White",     {255, 255, 255, 255}},
    {"樱粉红", "Sakuga Magenta", {229, 46,  125, 255}},
    {"电光蓝", "Electric Blue",  {52,  92,  235, 255}},
    {"绯红",   "Crimson",        {214, 40,  57,  255}},
}};

inline constexpr std::array<ColorSwatch, 4> kOutlineColorPresets = {{
    {"白光晕", "White Halo",  {255, 255, 255, 255}},
    {"墨描边", "Ink Stroke",  {15,  14,  28,  255}},
    {"淡紫纸", "Paper Lilac", {242, 240, 250, 255}},
    {"无",     "None",        {0,   0,   0,   0}},
}};

inline constexpr std::array<const char*, 5> kFontCategories = {
    "gothic", "mincho", "rounded", "brush", "comic_sans",
};

inline constexpr std::array<const char*, 5> kFontCategoryLabels = {
    "Gothic", "Mincho", "Rounded", "Brush", "Comic",
};

inline constexpr std::array<const char*, 6> kBubbleKinds = {
    "speech_oval", "shout_spiky", "thought_cloud", "narration_box", "floating_sfx", "diegetic_surface",
};

inline constexpr std::array<const char*, 2> kOrientations = {
    "vertical", "horizontal",
};

inline constexpr std::array<const char*, 4> kFormatProfiles = {
    "auto", "manga", "webtoon", "comic",
};

inline constexpr std::array<const char*, 4> kDeviceOptions = {
    "auto", "cuda", "dml", "cpu",
};

inline constexpr std::array<const char*, 3> kSetupProfiles = {
    "auto", "cuda", "cpu",
};

inline constexpr std::array<const char*, 4> kReasoningEfforts = {
    "omit", "low", "medium", "high",
};

struct BuiltinLlmProviderPreset {
    const char* name;
    const char* base_url;
    const char* default_model;
    bool supports_vision;
};

inline constexpr std::array<BuiltinLlmProviderPreset, 6> kLlmProviderPresets = {{
    {"OpenAI",      "https://api.openai.com/v1",                               "gpt-4.1-mini",                true},
    {"DeepSeek",    "https://api.deepseek.com/v1",                             "deepseek-chat",               false},
    {"Gemini",      "https://generativelanguage.googleapis.com/v1beta/openai", "gemini-2.5-flash",            true},
    {"OpenRouter",  "https://openrouter.ai/api/v1",                            "google/gemini-2.5-flash",     true},
    {"SiliconFlow", "https://api.siliconflow.cn/v1",                           "Qwen/Qwen2.5-VL-72B-Instruct", true},
    {"Ollama",      "http://127.0.0.1:11434/v1",                               "qwen2.5:14b",                 false},
}};

inline constexpr std::array<const char*, 3> kSourceProbeKinds = {
    "mangadex", "opds", "direct",
};

inline constexpr std::array<const char*, 3> kSavedSourceKinds = {
    "opds", "mangadex", "json_manifest",
};

inline void copy_str_to_buf(std::string_view src, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0u) return;
    const size_t n = std::min(src.size(), cap - 1u);
    if (n > 0u) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

inline int count_utf8_codepoints(std::string_view s) noexcept {
    int count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

inline int find_cstr_index(const char* const* arr, size_t count, std::string_view value, int fallback = 0) noexcept {
    for (size_t i = 0u; i < count; ++i) {
        if (value == arr[i]) return static_cast<int>(i);
    }
    return fallback;
}

inline int find_font_category_index(std::string_view value) noexcept {
    if (value == "comic" || value == "comic_sans") return 4;
    return find_cstr_index(kFontCategories.data(), kFontCategories.size(), value, 0);
}

inline int find_bubble_kind_index(std::string_view value) noexcept {
    if (value == "shout_burst") return 1;
    if (value == "free_sfx") return 4;
    if (value == "diegetic") return 5;
    return find_cstr_index(kBubbleKinds.data(), kBubbleKinds.size(), value, 0);
}

inline int find_exact_color_preset(const std::array<int, 4>& rgba, const ColorSwatch* presets, size_t count) noexcept {
    for (size_t i = 0u; i < count; ++i) {
        if (presets[i].rgba == rgba) return static_cast<int>(i);
    }
    return -1;
}

struct NodeDraft {
    char target_text[4096] = {};
    char speaker[128] = {};
    int font_category_idx = 0;
    int orientation_idx = 0;
    int bubble_kind_idx = 0;
    TextTrack track = TextTrack::Primary;
    float outline_width = 0.0f;
    float blend_alpha = 1.0f;
    float source_font_size_px = 0.0f;
    int font_weight = 0;
    bool keep_original = false;
    std::array<int, 4> orig_fg_rgba = {15, 14, 28, 255};
    std::array<int, 4> fg_rgba = {15, 14, 28, 255};
    std::array<int, 4> orig_outline_rgba = {255, 255, 255, 255};
    std::array<int, 4> outline_rgba = {255, 255, 255, 255};
    int fg_color_preset = -1;
    int outline_color_preset = -1;
    bool fg_modified = false;
    bool outline_modified = false;
    bool dirty = false;
    int synced_node_idx = -1;
    int64_t synced_page_id = -1;

    void clear() noexcept {
        target_text[0] = '\0';
        speaker[0] = '\0';
        font_category_idx = 0;
        orientation_idx = 0;
        bubble_kind_idx = 0;
        track = TextTrack::Primary;
        outline_width = 0.0f;
        blend_alpha = 1.0f;
        source_font_size_px = 0.0f;
        font_weight = 0;
        keep_original = false;
        orig_fg_rgba = {15, 14, 28, 255};
        fg_rgba = orig_fg_rgba;
        orig_outline_rgba = {255, 255, 255, 255};
        outline_rgba = orig_outline_rgba;
        fg_color_preset = -1;
        outline_color_preset = -1;
        fg_modified = false;
        outline_modified = false;
        dirty = false;
        synced_node_idx = -1;
        synced_page_id = -1;
    }

    void sync_from(int64_t page_id, int node_idx, const TextNodeView& node) noexcept {
        copy_str_to_buf(node.target_text, target_text, sizeof(target_text));
        copy_str_to_buf(node.speaker_cluster_id, speaker, sizeof(speaker));
        font_category_idx = find_font_category_index(node.style.font_category);
        orientation_idx = find_cstr_index(kOrientations.data(), kOrientations.size(), node.style.orientation, 0);
        bubble_kind_idx = find_bubble_kind_index(node.bubble_kind);
        track = node.track;
        outline_width = static_cast<float>(std::clamp(node.style.outline_width_px, 0.0, 12.0));
        blend_alpha = static_cast<float>(std::clamp(node.style.blend_alpha, 0.05, 1.0));
        source_font_size_px = static_cast<float>(std::clamp(node.style.source_font_size_px, 0.0, 140.0));
        font_weight = normalize_font_weight(node.style.font_weight);
        keep_original = node.keep_original;
        orig_fg_rgba = node.style.fg_color_rgba;
        fg_rgba = orig_fg_rgba;
        orig_outline_rgba = node.style.outline_color_rgba;
        outline_rgba = orig_outline_rgba;
        fg_color_preset = find_exact_color_preset(fg_rgba, kFgColorPresets.data(), kFgColorPresets.size());
        outline_color_preset = find_exact_color_preset(outline_rgba, kOutlineColorPresets.data(), kOutlineColorPresets.size());
        fg_modified = false;
        outline_modified = false;
        dirty = false;
        synced_node_idx = node_idx;
        synced_page_id = page_id;
    }

    void apply_to(TextNodeView& node) const {
        node.target_text = target_text;
        node.speaker_cluster_id = speaker;
        node.bubble_kind = kBubbleKinds[static_cast<size_t>(std::clamp(bubble_kind_idx, 0, static_cast<int>(kBubbleKinds.size()) - 1))];
        node.style.font_category = kFontCategories[static_cast<size_t>(std::clamp(font_category_idx, 0, static_cast<int>(kFontCategories.size()) - 1))];
        node.style.orientation = kOrientations[static_cast<size_t>(std::clamp(orientation_idx, 0, static_cast<int>(kOrientations.size()) - 1))];
        node.track = track;
        node.style.outline_width_px = static_cast<double>(outline_width);
        node.style.blend_alpha = static_cast<double>(blend_alpha);
        node.style.source_font_size_px = (source_font_size_px > 0.5f) ? static_cast<double>(source_font_size_px) : 0.0;
        node.style.font_weight = normalize_font_weight(font_weight);
        node.keep_original = keep_original;
        node.style.fg_color_rgba = fg_rgba;
        node.style.outline_color_rgba = outline_rgba;
    }
};

struct DomUndoSnapshot {
    PageDomModel dom;
    int selected_node_idx = -1;
};

struct DomUndoStack {
    static constexpr size_t kMaxDepth = 30u;
    std::vector<DomUndoSnapshot> undo_stack;
    std::vector<DomUndoSnapshot> redo_stack;

    void clear() noexcept {
        undo_stack.clear();
        redo_stack.clear();
    }

    bool can_undo() const noexcept { return !undo_stack.empty(); }
    bool can_redo() const noexcept { return !redo_stack.empty(); }

    void push(const PageDomModel& current, int selected_idx) {
        undo_stack.push_back(DomUndoSnapshot{current, selected_idx});
        if (undo_stack.size() > kMaxDepth) {
            undo_stack.erase(undo_stack.begin());
        }
        redo_stack.clear();
    }

    bool undo(PageDomModel& current, int& selected_idx) {
        if (undo_stack.empty()) return false;
        redo_stack.push_back(DomUndoSnapshot{current, selected_idx});
        if (redo_stack.size() > kMaxDepth) {
            redo_stack.erase(redo_stack.begin());
        }
        DomUndoSnapshot prev = std::move(undo_stack.back());
        undo_stack.pop_back();
        current = std::move(prev.dom);
        selected_idx = prev.selected_node_idx;
        return true;
    }

    bool redo(PageDomModel& current, int& selected_idx) {
        if (redo_stack.empty()) return false;
        undo_stack.push_back(DomUndoSnapshot{current, selected_idx});
        if (undo_stack.size() > kMaxDepth) {
            undo_stack.erase(undo_stack.begin());
        }
        DomUndoSnapshot next = std::move(redo_stack.back());
        redo_stack.pop_back();
        current = std::move(next.dom);
        selected_idx = next.selected_node_idx;
        return true;
    }
};

struct ImportDraft {
    std::vector<std::string> files;
    std::vector<std::string> ref_files;
    char work_title[256] = {};
    char chapter_title[256] = {};
    int format_profile_idx = 0;
    char target_lang[32] = "zh-CN";
    bool analyze_only = false;
    bool submitting = false;
};

struct SettingsDraft {
    SettingsTab active_tab = SettingsTab::Model;
    int device_idx = 0;
    int max_concurrency = 1;
    int llm_max_concurrency = 8;
    char target_lang[32] = "zh-CN";
    char proxy_url[256] = {};
    char llm_base_url[512] = {};
    char llm_api_key[256] = {};
    char llm_model[256] = {};
    int reasoning_effort_idx = 0;
    int timeout_s = 300;
    int batch_size = 32;
    bool llm_vision = false;
    bool llm_prepass = false;
    bool llm_audit = false;
    bool preserve_art_text = false;
    bool clear_api_key = false;
    char server_url[256] = "http://127.0.0.1:3090";
    char admin_token[256] = {};
    int preset_idx = -1;
    int builtin_provider_idx = -1;
    bool show_local_presets = false;
    bool loaded = false;
    bool saving = false;
    bool testing = false;
    std::optional<TestLlmOutcome> test_result;
    SettingsBundle bundle;

    void sync_from_bundle(const SettingsBundle& b) {
        bundle = b;
        device_idx = find_cstr_index(kDeviceOptions.data(), kDeviceOptions.size(), b.settings.device, 0);
        max_concurrency = std::clamp(b.settings.max_concurrency, 1, 8);
        llm_max_concurrency = std::clamp(b.settings.llm_max_concurrency > 0 ? b.settings.llm_max_concurrency : 8, 1, 16);
        copy_str_to_buf(b.settings.target_lang.empty() ? std::string_view("zh-CN") : std::string_view(b.settings.target_lang),
                        target_lang, sizeof(target_lang));
        copy_str_to_buf(b.settings.proxy_url, proxy_url, sizeof(proxy_url));
        copy_str_to_buf(b.settings.llm_base_url, llm_base_url, sizeof(llm_base_url));
        llm_api_key[0] = '\0';
        copy_str_to_buf(b.settings.llm_model, llm_model, sizeof(llm_model));
        reasoning_effort_idx = find_cstr_index(kReasoningEfforts.data(), kReasoningEfforts.size(), b.settings.llm_reasoning_effort, 0);
        timeout_s = std::clamp(b.settings.llm_timeout_seconds, 15, 1800);
        batch_size = std::clamp(b.settings.llm_batch_size, 1, 128);
        llm_vision = b.settings.llm_vision;
        llm_prepass = b.settings.llm_source_prepass;
        llm_audit = b.settings.llm_vision_audit;
        preserve_art_text = b.settings.preserve_art_text;
        clear_api_key = false;
        preset_idx = -1;
        builtin_provider_idx = -1;
        for (size_t i = 0u; i < kLlmProviderPresets.size(); ++i) {
            if (b.settings.llm_base_url == kLlmProviderPresets[i].base_url) {
                builtin_provider_idx = static_cast<int>(i);
                break;
            }
        }
        loaded = true;
    }

    JsonValue build_payload() const {
        JsonValue j = JsonValue::object();
        j.set("device", kDeviceOptions[static_cast<size_t>(std::clamp(device_idx, 0, static_cast<int>(kDeviceOptions.size()) - 1))]);
        j.set("max_concurrency", std::clamp(max_concurrency, 1, 8));
        j.set("llm_max_concurrency", std::clamp(llm_max_concurrency, 1, 16));
        j.set("target_lang", std::string(target_lang));
        j.set("proxy_url", std::string(proxy_url));
        j.set("llm_base_url", std::string(llm_base_url));
        if (llm_api_key[0] != '\0') {
            j.set("llm_api_key", std::string(llm_api_key));
        }
        j.set("llm_model", std::string(llm_model));
        j.set("llm_reasoning_effort", kReasoningEfforts[static_cast<size_t>(std::clamp(reasoning_effort_idx, 0, static_cast<int>(kReasoningEfforts.size()) - 1))]);
        j.set("llm_timeout_seconds", std::clamp(timeout_s, 15, 1800));
        j.set("llm_vision", llm_vision);
        j.set("llm_source_prepass", llm_prepass);
        j.set("llm_vision_audit", llm_audit);
        j.set("preserve_art_text", preserve_art_text);
        j.set("llm_batch_size", std::clamp(batch_size, 1, 128));
        j.set("clear_api_key", clear_api_key);
        if (preset_idx >= 0 && static_cast<size_t>(preset_idx) < bundle.local_presets.size()) {
            const auto& preset = bundle.local_presets[static_cast<size_t>(preset_idx)];
            j.set("preset_provider", preset.provider);
            j.set("preset_model", preset.model_id);
        }
        return j;
    }
};

struct SourceProbeDraft {
    int kind_idx = 0;
    char query[256] = {};
    char url[512] = {};
    char language[32] = "ja";
    bool data_saver = false;
    bool probing = false;
    SourceBrowseResult result;
    std::string selected_manga_id;
    std::string selected_manga_title;
    char new_src_name[128] = {};
    char new_src_url[256] = {};
    int new_src_kind_idx = 0;
    bool show_add_source = false;
};

struct PersonasDraft {
    char glossary_src[128] = {};
    char glossary_dst[128] = {};
    char glossary_ruby[64] = {};
    char char_raw[128] = {};
    char char_target[128] = {};
    char char_style[128] = {};
    int rel_from_idx = 0;
    int rel_to_idx = 1;
    char rel_honorific[128] = {};
    char rel_note[128] = {};
    bool glossary_form_open = false;
    bool char_form_open = false;
    bool relation_form_open = false;
};

struct CommandPaletteState {
    char query[256] = {};
    int selected_row = 0;
    bool focus_input_next = false;
};

struct WorkRenameState {
    int64_t work_id = 0;
    char title_buf[256] = {};
    bool focus_next = false;
};

struct StudioState {
    bool dark_mode = false;
    float theme_blend = 0.0f;
    UiLang ui_lang = UiLang::Zh;
    bool vfx_enabled = true;
    bool reduced_motion = false;
    bool headless_mode = false;
    bool should_quit = false;

    bool left_dock_open = true;
    bool right_dock_open = true;
    bool jobs_drawer_open = false;
    float left_dock_width = 276.0f;
    float right_dock_width = 356.0f;
    float jobs_drawer_height = 196.0f;

    LeftDockTab left_tab = LeftDockTab::Works;
    RightDockTab right_tab = RightDockTab::Bubble;
    ActiveModal active_modal = ActiveModal::None;
    PendingDialogKind pending_dialog = PendingDialogKind::None;

    StageViewMode view_mode = StageViewMode::Split;
    bool slash_diagonal = true;
    CanvasTool tool = CanvasTool::Select;
    bool show_boxes = true;
    bool show_flow_dag = true;
    bool loupe_enabled = false;
    float last_canvas_zoom = 1.0f;

    bool demo_mode = false;
    bool daemon_online = false;
    bool daemon_launching = false;
    bool daemon_launch_failed = false;
    std::string daemon_launch_error;
    float daemon_launch_elapsed_s = 0.0f;
    float daemon_retry_accum_s = 0.0f;
    bool sse_connected = false;
    std::string sse_status_text = "Connecting...";
    std::string repo_root;
    std::string server_url = "http://127.0.0.1:3090";
    std::string admin_token;
    float reconnect_cooldown_s = 0.0f;

    HealthInfo health;
    StoreStats stats;
    SetupStatus setup_status;
    bool setup_loaded = false;
    bool setup_was_installing = false;
    float setup_poll_accum_s = 0.0f;
    int setup_profile_idx = 0;
    bool setup_use_cn_mirror = false;
    UpdateCheckResult update_check;
    bool checking_update = false;

    std::vector<Work> works;
    std::vector<PageSummary> pages;
    std::optional<PageDomModel> active_dom;
    std::vector<uint8_t> active_raw_png;
    std::vector<uint8_t> active_clean_png;
    std::vector<uint8_t> active_comp_png;
    DomUndoStack undo_stack;
    WorkPersonas personas;
    std::vector<ComicSource> sources;
    std::vector<BuiltinSourceKind> builtin_sources;
    std::vector<JobSnapshot> jobs;
    std::optional<JobSnapshot> active_job;
    std::string last_active_job_id;
    std::string last_active_job_status;
    int last_active_job_completed_units = 0;
    float jobs_poll_accum_s = 0.0f;

    std::string previewing_job_id;
    std::string previewing_work_title;
    std::string previewing_filename;
    int64_t last_auto_loaded_page_id = 0;

    void clear_preview() noexcept {
        previewing_job_id.clear();
        previewing_work_title.clear();
        previewing_filename.clear();
    }

    void sync_page_summary_into_catalog(const PageSummary& next_summary) noexcept;
    void mark_active_page_reviewed_optimistic() noexcept;
    void remove_page_from_catalog(int64_t page_id) noexcept;
    void remove_work_from_catalog(int64_t work_id) noexcept;

    int64_t selected_work_id = 0;
    int64_t selected_page_id = 0;
    int selected_node_idx = -1;
    char works_filter[128] = {};
    bool pages_review_only = false;

    bool busy_rerender = false;
    bool busy_retranslate = false;
    bool busy_translate_box = false;
    bool busy_export = false;
    int pending_box_node_idx = -1;

    NodeDraft node_draft;
    ImportDraft import_draft;
    SettingsDraft settings_draft;
    SourceProbeDraft source_draft;
    PersonasDraft personas_draft;
    CommandPaletteState palette_state;
    WorkRenameState work_rename;

    std::vector<StudioToast> toasts;
    uint32_t next_toast_id = 1u;

    etch::Vec2 viewport = {1440.0f, 900.0f};
    etch::Vec2 last_canvas_size = {0.0f, 0.0f};
};

inline bool is_canvas_busy_for_active_job(const StudioState& state) noexcept {
    if (!state.active_job.has_value()) {
        return false;
    }
    const JobSnapshot& job = *state.active_job;
    if (job.status != "running" && job.status != "queued") {
        return false;
    }
    if (!state.previewing_job_id.empty() && state.previewing_job_id == job.id) {
        return true;
    }
    if (job.work_id > 0 && job.work_id == state.selected_work_id) {
        if (state.selected_page_id == 0) {
            return true;
        }
        for (const auto& u : job.units) {
            if (u.page_id == state.selected_page_id && u.stage == "page_done") {
                return false;
            }
        }
        return true;
    }
    return false;
}

}
