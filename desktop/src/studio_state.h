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
#include <set>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace prismt {

enum class StudioPage { Translate, Read };
enum class ReadingTab { Shelf, Search, Sources };
enum class LeftDockTab : uint8_t {
    Works = 0,
    Pages = 1,
};

enum class RightDockTab : uint8_t {
    Bubble = 0,
    Narrative = 1,
    Quality = 2,
};

enum class JobDetailTab { Pages, Failures, Log };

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
    ImportFont, ImportPlugin,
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
    StageViewMode initial_view = StageViewMode::Final;
    RightDockTab initial_right_tab = RightDockTab::Bubble;
    std::string initial_query;
    StudioPage initial_page = StudioPage::Translate;
    ReadingTab initial_reading_tab = ReadingTab::Shelf;
    LeftDockTab initial_left_tab = LeftDockTab::Works;
    ActiveModal initial_modal = ActiveModal::None;
    SettingsTab initial_settings_tab = SettingsTab::Model;
    bool open_reader = false;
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
    "auto", "manga_rtl", "webtoon_vertical", "comic_ltr",
};

inline constexpr std::array<const char*, 4> kDeviceOptions = {
    "auto", "cuda", "dml", "cpu",
};

inline constexpr std::array<const char*, 3> kSetupProfiles = {
    "auto", "cuda", "cpu",
};

inline constexpr std::array<const char*, 5> kReasoningEfforts = {
    "omit", "none", "low", "medium", "high",
};

inline constexpr std::array<const char*, 7> kTranslationStyles = {
    "natural", "faithful", "concise", "literary", "colloquial", "formal", "technical",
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

// Only explicit edits cross a draft boundary. Masks and layout come from the latest page.
struct BubbleEdits {
    std::optional<TranslateBoxResult> vision;
    std::optional<std::string> target_text, font_category, orientation, bubble_kind;
    std::optional<std::string> font_id, text_align;
    std::optional<double> tracking_em, leading_em;
    std::optional<TextTrack> track;
    std::optional<double> outline_width, blend_alpha, font_size;
    std::optional<int> weight;
    std::optional<bool> keep_original;
    std::optional<std::array<int,4>> ink, outline;

    void overlay(const BubbleEdits& newer) {
        if (newer.vision) {
            vision = newer.vision;
            target_text.reset();
        }
        if (newer.target_text) target_text = newer.target_text;
        if (newer.font_category) font_category = newer.font_category;
        if (newer.orientation) orientation = newer.orientation;
        if (newer.bubble_kind) bubble_kind = newer.bubble_kind;
        if (newer.font_id) font_id = newer.font_id;
        if (newer.text_align) text_align = newer.text_align;
        if (newer.tracking_em) tracking_em = newer.tracking_em;
        if (newer.leading_em) leading_em = newer.leading_em;
        if (newer.track) track = newer.track;
        if (newer.outline_width) outline_width = newer.outline_width;
        if (newer.blend_alpha) blend_alpha = newer.blend_alpha;
        if (newer.font_size) font_size = newer.font_size;
        if (newer.weight) weight = newer.weight;
        if (newer.keep_original) keep_original = newer.keep_original;
        if (newer.ink) ink = newer.ink;
        if (newer.outline) outline = newer.outline;
    }

    void apply_to(TextNodeView& n) const {
        if (vision && vision->bbox == n.bbox) {
            n.source_text = n.ocr_text = vision->source_text;
            n.recognition_pending = false;
            n.target_text = vision->target_text;
            n.target_segments = vision->target_segments;
            n.target_ruby_pairs.clear();
        }
        if (target_text && n.target_text != *target_text) {
            n.target_text = *target_text;
            n.target_segments.clear();
        }
        if (font_category) n.style.font_category = *font_category;
        if (orientation) n.style.orientation = *orientation;
        if (bubble_kind) n.bubble_kind = *bubble_kind;
        if (track) n.track = *track;
        if (outline_width) n.style.outline_width_px = *outline_width;
        if (blend_alpha) n.style.blend_alpha = *blend_alpha;
        if (font_id) n.style.font_id = *font_id;
        if (text_align) n.style.text_align = *text_align;
        if (tracking_em) n.style.tracking_em = *tracking_em;
        if (leading_em) n.style.leading_em = *leading_em;
        if (font_size) n.style.size_override_px = *font_size;
        if (font_id || font_category || text_align || tracking_em || leading_em || font_size || weight || ink || outline || outline_width || blend_alpha || orientation)
            n.style.manual_style = true;
        if (weight) n.style.font_weight = *weight;
        if (keep_original) n.keep_original = *keep_original;
        if (ink) {
            n.style.manual_ink = true;
            n.style.fg_color_rgba = *ink;
        }
        if (outline || outline_width) n.style.manual_outline = true;
        if (outline) n.style.outline_color_rgba = *outline;
    }
};

struct StagedBubble {
    BubbleEdits edits;
    BubbleEdits in_flight;
    std::optional<TextNodeView> new_box;
    bool dirty = false;
    int64_t work_id = 0;
    uint32_t submitted = 0;

    void apply_to(TextNodeView& n) const {
        if (edits.vision && edits.vision->bbox != n.bbox) return;
        if (submitted) in_flight.apply_to(n);
        if (dirty) edits.apply_to(n);
    }

    void sent(uint32_t request) {
        in_flight.overlay(edits);
        edits = {};
        dirty = false;
        submitted = request;
    }

    void finish(bool success) {
        if (success) new_box.reset();
        else {
            in_flight.overlay(edits); // Newer keystrokes win over the failed submission.
            edits = std::move(in_flight);
            dirty = true;
        }
        in_flight = {};
        submitted = 0;
    }
};

struct NodeDraft {
    std::vector<char> target_text = {0};
    TextNodeView baseline;
    std::string synced_node_key;
    std::string synced_library;
    int64_t synced_work_id = 0;
    std::string font_id, text_align;
    float tracking_em = -1.0f, leading_em = 0.0f, size_override_px = 0.0f;
    int font_category_idx = 0;
    int orientation_idx = 0;
    int bubble_kind_idx = 0;
    TextTrack track = TextTrack::Primary;
    float outline_width = 0.0f;
    float blend_alpha = 1.0f;
    float source_font_size_px = 0.0f;
    int font_weight = 0;
    bool keep_original = false;
    std::array<int, 4> fg_rgba = {15, 14, 28, 255};
    std::array<int, 4> outline_rgba = {255, 255, 255, 255};
    int fg_color_preset = -1;
    int outline_color_preset = -1;

    bool dirty = false;
    int synced_node_idx = -1;
    int64_t synced_page_id = -1;

    void set_color(bool outline, std::array<int, 4> rgba) {
        auto& current = outline ? outline_rgba : fg_rgba;
        if (current == rgba && !(outline && !outline_width && rgba[3])) return;
        current = rgba;
        if (outline) {
            outline_color_preset = find_exact_color_preset(current, kOutlineColorPresets.data(), kOutlineColorPresets.size());
            if (current[3] && !outline_width) outline_width = 1;
        } else fg_color_preset = find_exact_color_preset(current, kFgColorPresets.data(), kFgColorPresets.size());
        dirty = true;
    }

    void clear() { *this = NodeDraft{}; }

    void sync_from(int64_t page_id, int node_idx, const TextNodeView& node) {
        baseline = node;
        target_text.resize(node.target_text.size() + 4096);
        copy_str_to_buf(node.target_text, target_text.data(), target_text.size());
        font_id = node.style.font_id;
        text_align = node.style.text_align;
        tracking_em = static_cast<float>(node.style.tracking_em);
        leading_em = static_cast<float>(node.style.leading_em);
        size_override_px = static_cast<float>(node.style.size_override_px);
        font_category_idx = find_font_category_index(node.style.font_category);
        orientation_idx = find_cstr_index(kOrientations.data(), kOrientations.size(), node.style.orientation, 0);
        bubble_kind_idx = find_bubble_kind_index(node.bubble_kind);
        track = node.track;
        outline_width = static_cast<float>(std::clamp(node.style.outline_width_px, 0.0, 12.0));
        blend_alpha = static_cast<float>(std::clamp(node.style.blend_alpha, 0.0, 1.0));
        source_font_size_px = static_cast<float>(std::clamp(node.style.source_font_size_px, 0.0, 140.0));
        font_weight = normalize_font_weight(node.style.font_weight);
        keep_original = node.keep_original;
        fg_rgba = node.style.fg_color_rgba;
        outline_rgba = node.style.outline_color_rgba;
        fg_color_preset = find_exact_color_preset(fg_rgba, kFgColorPresets.data(), kFgColorPresets.size());
        outline_color_preset = find_exact_color_preset(outline_rgba, kOutlineColorPresets.data(), kOutlineColorPresets.size());
        dirty = false;
        synced_node_idx = node_idx;
        synced_page_id = page_id;
    }

    uint32_t input_id() const {
        const auto library_id = etch::id(synced_library.c_str(), etch::id("prismt_bubble_target_input"));
        return etch::id(synced_node_key.c_str(), etch::id(std::to_string(synced_page_id).c_str(), library_id));
    }

    bool record_changes(BubbleEdits& out) const {
        bool changed = false;
        auto set = [&](bool different, auto& dst, const auto& value) {
            if (different) { dst = value; changed = true; }
        };
        const auto& st = baseline.style;
        set(baseline.target_text != target_text.data(), out.target_text, target_text.data());
        set(bubble_kind_idx != find_bubble_kind_index(baseline.bubble_kind), out.bubble_kind,
            kBubbleKinds[static_cast<size_t>(std::clamp(bubble_kind_idx, 0, static_cast<int>(kBubbleKinds.size())-1))]);
        set(font_category_idx != find_font_category_index(st.font_category), out.font_category,
            kFontCategories[static_cast<size_t>(std::clamp(font_category_idx, 0, static_cast<int>(kFontCategories.size())-1))]);
        set(orientation_idx != find_cstr_index(kOrientations.data(), kOrientations.size(), st.orientation, 0), out.orientation,
            kOrientations[static_cast<size_t>(std::clamp(orientation_idx, 0, static_cast<int>(kOrientations.size())-1))]);
        set(track != baseline.track, out.track, track);
        set(outline_width != static_cast<float>(std::clamp(st.outline_width_px, 0.0, 12.0)), out.outline_width, outline_width);
        set(blend_alpha != static_cast<float>(std::clamp(st.blend_alpha, 0.0, 1.0)), out.blend_alpha, blend_alpha);
        set(font_id != st.font_id, out.font_id, font_id);
        set(text_align != st.text_align, out.text_align, text_align);
        set(tracking_em != static_cast<float>(st.tracking_em), out.tracking_em, tracking_em);
        set(leading_em != static_cast<float>(st.leading_em), out.leading_em, leading_em);
        set(size_override_px != static_cast<float>(st.size_override_px), out.font_size, size_override_px);
        set(font_weight != normalize_font_weight(st.font_weight), out.weight, normalize_font_weight(font_weight));
        set(keep_original != baseline.keep_original, out.keep_original, keep_original);
        set(fg_rgba != st.fg_color_rgba, out.ink, fg_rgba);
        set(outline_rgba != st.outline_color_rgba, out.outline, outline_rgba);
        return changed;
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
        prev.dom.revision = std::move(current.revision);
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
        next.dom.revision = std::move(current.revision);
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

struct ModelCatalog {
    uint32_t request = 0;
    bool loaded = false, open = false, indexed = false;
    std::vector<std::string> ids;
    std::vector<uint32_t> matches;
    std::string error;
    char query[128] = {};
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
    int translation_style_idx = 0;
    char translation_context[2048] = {};
    int translation_cache_size = 512;
    bool clear_api_key = false;
    char server_url[256] = "http://127.0.0.1:3090";
    char admin_token[256] = {};
    int preset_idx = -1;
    bool loaded = false;
    bool saving = false;
    uint32_t load_request = 0;
    ModelCatalog catalog;
    uint32_t test_request = 0;
    std::optional<TestLlmOutcome> test_result;
    SettingsBundle bundle;

    void reset_probe() {
        test_request = 0;
        test_result.reset();
    }

    void connection_changed() {
        catalog = {};
        reset_probe();
    }

    void sync_from_bundle(const SettingsBundle& b) {
        connection_changed();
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
        reasoning_effort_idx = find_cstr_index(kReasoningEfforts.data(), kReasoningEfforts.size(), b.settings.llm_reasoning_effort, -1);
        timeout_s = std::clamp(b.settings.llm_timeout_seconds, 15, 1800);
        batch_size = std::clamp(b.settings.llm_batch_size, 1, 64);
        llm_vision = b.settings.llm_vision;
        llm_prepass = b.settings.llm_source_prepass;
        llm_audit = b.settings.llm_vision_audit;
        preserve_art_text = b.settings.preserve_art_text;
        translation_style_idx = find_cstr_index(kTranslationStyles.data(), kTranslationStyles.size(), b.settings.translation_style, 0);
        copy_str_to_buf(b.settings.translation_context, translation_context, sizeof(translation_context));
        translation_cache_size = std::clamp(b.settings.translation_cache_size, 0, 4096);
        clear_api_key = false;
        preset_idx = -1;
        loaded = true;
    }

    JsonValue build_payload() const {
        const auto& prior = bundle.settings;
        JsonValue j = JsonValue::object();
        const auto set_changed = [&j](const char* field, const auto& value, const auto& original) {
            if (value != original) j.set(field, value);
        };
        const int prior_device = find_cstr_index(kDeviceOptions.data(), kDeviceOptions.size(), prior.device, 0);
        if (device_idx != prior_device)
            j.set("device", kDeviceOptions[static_cast<size_t>(device_idx)]);
        set_changed("max_concurrency", std::clamp(max_concurrency, 1, 8), prior.max_concurrency);
        set_changed("llm_max_concurrency", std::clamp(llm_max_concurrency, 1, 16), prior.llm_max_concurrency);
        set_changed("target_lang", std::string(target_lang), prior.target_lang.substr(0, sizeof(target_lang) - 1));
        set_changed("proxy_url", std::string(proxy_url), prior.proxy_url.substr(0, sizeof(proxy_url) - 1));
        set_changed("llm_base_url", std::string(llm_base_url), prior.llm_base_url.substr(0, sizeof(llm_base_url) - 1));
        set_changed("llm_model", std::string(llm_model), prior.llm_model.substr(0, sizeof(llm_model) - 1));
        if (reasoning_effort_idx >= 0)
            set_changed("llm_reasoning_effort", std::string(kReasoningEfforts[static_cast<size_t>(reasoning_effort_idx)]), prior.llm_reasoning_effort);
        set_changed("llm_timeout_seconds", std::clamp(timeout_s, 15, 1800), prior.llm_timeout_seconds);
        set_changed("llm_vision", llm_vision, prior.llm_vision);
        set_changed("llm_source_prepass", llm_prepass, prior.llm_source_prepass);
        set_changed("llm_vision_audit", llm_audit, prior.llm_vision_audit);
        set_changed("preserve_art_text", preserve_art_text, prior.preserve_art_text);
        set_changed("llm_batch_size", std::clamp(batch_size, 1, 64), prior.llm_batch_size);
        const int clamped_style = std::clamp(translation_style_idx, 0, static_cast<int>(kTranslationStyles.size()) - 1);
        const std::string prior_style = prior.translation_style.empty() ? std::string("natural") : prior.translation_style;
        set_changed("translation_style", std::string(kTranslationStyles[static_cast<size_t>(clamped_style)]), prior_style);
        set_changed("translation_context", std::string(translation_context), prior.translation_context.substr(0, sizeof(translation_context) - 1));
        set_changed("translation_cache_size", std::clamp(translation_cache_size, 0, 4096), prior.translation_cache_size);
        if (preset_idx >= 0 && static_cast<size_t>(preset_idx) < bundle.local_presets.size()) {
            const auto& preset = bundle.local_presets[static_cast<size_t>(preset_idx)];
            if (preset.base_url == llm_base_url) {
                j.set("preset_provider", preset.provider);
                j.set("preset_model", preset.model_id);
                j.set("llm_model", std::string(llm_model));
                j.set("llm_vision", llm_vision);
            }
        }
        if (clear_api_key || llm_api_key[0] != '\0') {
            j.set("llm_base_url", std::string(llm_base_url));
            if (clear_api_key) j.set("clear_api_key", true);
            else j.set("llm_api_key", std::string(llm_api_key));
        }
        return j;
    }
};

struct SourceView {
    bool import_options = false;
    uint32_t preview_request = 0;
    int chapter_index = -1;
    std::string preview_key;
    std::string preview_error;
    std::string label;
    int64_t source_id = 0;
    std::string profile = "auto";
    std::string work_title;
    std::string chapter_title;
    JsonValue request;
    SourceBrowseResult result;

    SourceView comic(size_t i) const {
        const auto& comic = result.comics.at(i);
        auto child = this->child(comic.title);
        child.work_title = comic.title;
        if (child.profile == "auto" && !comic.format_profile.empty())
            child.profile = comic.format_profile;
        if (!comic.chapters.empty()) {
            child.result.kind = SourceBrowseKind::Chapters;
            child.result.source_kind = comic.source_kind;
            child.result.title = comic.title;
            child.result.chapters = comic.chapters;
        } else {
            child.request = JsonValue::object();
            if (comic.source_kind == "plugin") {
                child.request.set("action", "chapters");
                child.request.set("id", comic.id);
            } else {
                child.request.set("kind", "opds");
                child.request.set("url", comic.url);
            }
        }
        return child;
    }
    SourceView chapter(size_t i) const {
        const auto& ch = result.chapters.at(i);
        auto v = child(ch.title);
        v.chapter_index = static_cast<int>(i);
        if (v.work_title.empty())
            v.work_title = result.title;
        v.chapter_title = ch.title;
        if (!ch.pages.empty() || !ch.archive_url.empty()) {
            v.result.kind = !ch.pages.empty() ? SourceBrowseKind::Pages : SourceBrowseKind::Archive;
            v.result.source_kind = ch.source_kind;
            v.result.pages = ch.pages;
            v.result.archive_url = ch.archive_url;
        } else if (ch.source_kind == "plugin") {
            v.request = JsonValue::object({{"action", "pages"}, {"id", ch.id}});
        } else {
            v.request = JsonValue::object(
                {{"kind", "direct"}, {"url", ch.url}});
        }
        return v;
    }

    SourceView child(std::string name) const {
        SourceView view;
        view.label = std::move(name);
        view.source_id = source_id;
        view.profile = profile;
        view.work_title = work_title;
        return view;
    }
};

struct SearchGroup {
    std::string key;
    SourceView view;
    uint32_t request = 0;
    std::string error;
    size_t size() const {
        const auto& result = view.result;
        return result.comics.size() + result.chapters.size() +
               size_t(!result.pages.empty() || !result.archive_url.empty());
    }
};

struct ReadingHub {
    ImportDraft local;
    ReadingTab tab = ReadingTab::Shelf;
    std::string query, filter;
    std::vector<SearchGroup> groups;
    std::vector<uint32_t> header_rows;
    std::map<int64_t, int> bookmarks;
    std::map<uint32_t, uint32_t> scroll_generation;
    std::set<std::string> disabled_sources;
    std::map<std::string, uint32_t> covers;
    uint32_t shelf_request = 0;
    int64_t opening_work = 0;
    std::string shelf_title;
    uint32_t generation = 0;
    bool compact_list = false;
    bool focus_search = false, search_on_start = false;
};
struct SourceProbeDraft {
    std::string plugin_name, pending_script;
    std::vector<std::string> plugin_origins;
    char plugin_query[256] = {};

    char link[2048] = {};
    char query[256] = {};
    char language[16] = {};
    std::vector<SourceView> path;
    uint32_t probe_request = 0;
    uint32_t job_request = 0;
    uint32_t save_request = 0;
    std::string error;
    char work_title[512] = {};
    char chapter_title[512] = {};
    size_t visible_pages = 8;
    bool show_bookmark = false;
    char bookmark_name[128] = {};
    int bookmark_profile = 0;
    char authorization[512] = {};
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

struct NodeAssistState {
    bool open = false;
    int64_t page_id = 0;
    std::string node_id;
    char instruction[256] = {};
    uint32_t refine_request = 0;
    uint32_t alternatives_request = 0;
    std::vector<TranslationAlternative> alternatives;
    std::string detected_source_lang;
    std::string error;

    void reset_results() {
        refine_request = 0;
        alternatives_request = 0;
        alternatives.clear();
        detected_source_lang.clear();
        error.clear();
    }

    void reset_for_node(int64_t next_page_id, std::string next_node_id) {
        if (page_id == next_page_id && node_id == next_node_id) return;
        page_id = next_page_id;
        node_id = std::move(next_node_id);
        instruction[0] = '\0';
        reset_results();
    }
};

struct WorkRenameState {
    int64_t work_id = 0;
    char title_buf[256] = {};
    bool focus_next = false;
};

struct StudioState {
    struct DraftKey {
        std::string library;
        int64_t page = 0;
        std::string node;
        auto operator<=>(const DraftKey&) const = default;
    };
    std::string_view draft_library() const { return demo_mode ? std::string_view("demo") : std::string_view(server_url); }
    DraftKey draft_key(size_t idx) const {
        return {std::string(draft_library()), active_dom->summary.id, active_dom->bubble_key(idx)};
    }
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
    std::string inspected_job_id;
    JobDetailTab job_detail_tab = JobDetailTab::Pages;
    size_t job_unit_offset = 0;
    float left_dock_width = 276.0f;
    float right_dock_width = 356.0f;
    float jobs_drawer_height = 196.0f;

    LeftDockTab left_tab = LeftDockTab::Works;
    RightDockTab right_tab = RightDockTab::Bubble;
    ActiveModal active_modal = ActiveModal::None;
    PendingDialogKind pending_dialog = PendingDialogKind::None;
    int64_t pending_export_id = 0;

    StageViewMode view_mode = StageViewMode::Final;
    bool slash_diagonal = true;
    CanvasTool tool = CanvasTool::Select;
    bool show_boxes = true;
    bool show_flow_dag = false;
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

    bool library_loaded = false;
    bool library_refresh_failed = false;
    std::vector<Work> works;
    std::vector<PageSummary> pages;
    std::optional<PageDomModel> active_dom;
    uint32_t page_detail_request = 0;
    uint32_t page_image_request = 0;
    std::string page_image_error;
    DomUndoStack undo_stack;
    WorkPersonas personas;
    std::vector<ImportedFont> imported_fonts;
    std::optional<BubbleEdits> copied_style;
    std::vector<ComicSource> sources;
    uint64_t jobs_version = 0;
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

    uint32_t retranslate_request = 0;
    struct VisionTask {
        DraftKey key;
        std::string revision;
        uint32_t request = 0;
        uint32_t save = 0;
        bool fill_remaining = false;
    } vision;
    bool busy_translate_box() const { return vision.request != 0; }
    bool can_fill(size_t idx) const {
        const auto& node = active_dom->nodes[idx];
        if (node.keep_original || node.has_translation()) return false;
        if (selected_node_idx == static_cast<int>(idx) && node_draft.dirty) return false;
        return bubble_drafts.empty() || !bubble_drafts.contains(draft_key(idx));
    }
    unsigned exports_in_flight = 0;

    NodeDraft node_draft;
    std::map<DraftKey, StagedBubble> bubble_drafts;
    std::map<int64_t, uint32_t> page_writes;
    void stage_active_bubble();
    void supersede_submitted_edits();
    size_t unsaved_bubbles(int64_t page_id) const;
    bool writing_page() const { return page_writes.contains(selected_page_id); }
    ImportDraft import_draft;
    SettingsDraft settings_draft;
    StudioPage page = StudioPage::Translate;
    ReadingHub reading;
    ImportDraft& file_draft() { return page == StudioPage::Read ? reading.local : import_draft; }
    SourceProbeDraft source_draft;
    PersonasDraft personas_draft;
    NodeAssistState node_assist;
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
