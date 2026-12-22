#pragma once

#include "json.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace prismt {

enum class PageImageLayer { Raw, Composite, Clean };

struct TranslationCacheStats {
    int entries = 0;
    int capacity = 0;
    int64_t hits = 0;
    int64_t misses = 0;
    int64_t deduped = 0;
    int64_t evictions = 0;
};

struct HealthInfo {
    bool engine_connected = false;
    std::string version;
    std::string device = "auto";
    std::string active_device;
    int max_concurrency = 1;
    bool llm_configured = false;
    std::string llm_model;
    bool llm_vision = false;
    int llm_timeout_seconds = 300;
    std::string llm_reasoning_effort = "omit";
    std::string default_target_lang = "zh-CN";
    std::string translation_style = "natural";
    TranslationCacheStats translation_cache;
    std::string gpu_name;
    int vram_total_mb = 0;
    bool cuda_available = false;
};

struct StoreStats {
    int works = 0;
    int pages = 0;
    int needs_review = 0;
    int characters = 0;
    int glossary_size = 0;
};

struct Work {
    int64_t id = 0;
    std::string title;
    std::string source_lang = "ja";
    std::string target_lang = "zh-CN";
    std::string format_profile = "auto";
    int page_count = 0;
    int review_count = 0;
    int reviewed_count = 0;
    int chapter_count = 0;
    int64_t cover_page_id = 0;
    std::string updated_at;
    std::string created_at;
};

struct PageSummary {
    int64_t id = 0;
    int64_t work_id = 0;
    std::string chapter_title;
    int page_index = 0;
    std::string filename;
    int width = 0;
    int height = 0;
    std::string format_profile;
    std::string status;
    bool needs_review = false;
    int total_nodes = 0;
    double bit_exact_unmasked_ratio = 1.0;
    std::string updated_at;
};

struct RubyPair {
    std::string base;
    std::string ruby;
    int char_start = 0;
    int char_end = 0;

    bool operator==(const RubyPair&) const noexcept = default;
};

constexpr int normalize_font_weight(int weight) noexcept {
    if (weight < 100) return 0;
    const int clamped = (weight > 900) ? 900 : weight;
    return ((clamped + 10) / 20) * 20;
}

struct ImportedFont { std::string id, name; };

struct StyleSpecView {
    std::string font_id = {};
    std::string text_align = "auto";
    double tracking_em = -1.0;
    double leading_em = 0.0;
    double size_override_px = 0.0;
    bool manual_style = false;
    bool manual_ink = false, manual_outline = false;
    std::string orientation = "vertical";
    std::string font_category = "gothic";
    double stroke_width_px = 0.0;
    double stroke_modulation = 0.0;
    double tremor_amplitude = 0.0;
    double slant_deg = 0.0;
    std::array<int, 4> fg_color_rgba = {0, 0, 0, 255};
    std::array<int, 4> outline_color_rgba = {255, 255, 255, 255};
    double outline_width_px = 0.0;
    std::array<int, 4> outer_outline_color_rgba = {0, 0, 0, 0};
    bool has_outer_outline = false;
    double outer_outline_width_px = 0.0;
    double blend_alpha = 1.0;
    std::string blend_mode = "normal";
    double ink_density_orig = 0.0;
    std::string hollow_mode = "solid";
    double weight_scale = 1.0;
    int font_weight = 0;
    double source_font_size_px = 0.0;

    bool operator==(const StyleSpecView&) const noexcept = default;
};

struct UncertaintyView {
    double score = 0.0;
    double ocr_entropy = 0.0;
    double occlusion_ambiguity = 0.0;
    double restoration_residual = 0.0;
    std::optional<double> source_ink_uncovered_ratio;
    std::optional<double> source_ink_residual_ratio;
    int automatic_repair_pixels = 0;
    std::vector<std::string> reasons;
    bool needs_review = false;

    bool operator==(const UncertaintyView&) const noexcept = default;
};

struct ArtworkMeasurement {
    int max_channel_difference;
    int64_t protected_pixels;
    double exact_ratio;

    bool exact() const noexcept { return max_channel_difference == 0 && exact_ratio == 1.0; }
};

struct PageMetricsView {
    std::optional<ArtworkMeasurement> artwork;
    int total_nodes = 0;
    int halftone_restored_nodes = 0;
    int deep_fusion_nodes = 0;
    int needs_review_nodes = 0;
    double analyze_ms = 0.0;
    double render_ms = 0.0;
};

enum class TextTrack : uint8_t {
    Primary = 0,
    Aside = 1,
};

constexpr TextTrack parse_text_track(std::string_view wire) noexcept {
    return (wire == "aside") ? TextTrack::Aside : TextTrack::Primary;
}

constexpr const char* text_track_wire_name(TextTrack track) noexcept {
    return (track == TextTrack::Aside) ? "aside" : "primary";
}

enum class SourceBrowseKind : uint8_t {
    Unknown = 0,
    Comics,
    Chapters,
    Pages,
    Archive,
};

constexpr SourceBrowseKind parse_source_browse_kind(std::string_view wire) noexcept {
    if (wire == "comics") return SourceBrowseKind::Comics;
    if (wire == "chapters") return SourceBrowseKind::Chapters;
    if (wire == "pages") return SourceBrowseKind::Pages;
    if (wire == "archive") return SourceBrowseKind::Archive;
    return SourceBrowseKind::Unknown;
}

struct TextNodeView {
    std::string id;
    int reading_order = 0;
    std::optional<int> panel_index;
    TextTrack track = TextTrack::Primary;
    std::array<int, 4> bbox = {0, 0, 0, 0};
    std::string bubble_kind = "speech_oval";
    std::string fusion_mode = "clean_interior";
    std::string restoration_path = "solid_fill";
    std::string speaker_cluster_id;
    std::string source_text;
    std::string ocr_text;
    bool recognition_pending = false;
    bool local_box = false;
    bool has_translation() const { return target_text.find_first_not_of(" \t\r\n") != std::string::npos; }
    std::string target_text;
    std::vector<std::string> target_segments;
    std::vector<RubyPair> ruby_pairs;
    std::vector<RubyPair> target_ruby_pairs;
    int char_budget_min = 0;
    int char_budget_max = 0;
    bool keep_original = false;
    StyleSpecView style;
    UncertaintyView uncertainty;
    bool has_clean_z0 = false;
    bool has_z2_mask = false;
    bool has_rendered_z1 = false;
    double layout_font_size = 0;
    bool operator==(const TextNodeView&) const = default;
};

struct PageDomModel {
    PageSummary summary;
    std::string revision;
    JsonValue raw_dom = JsonValue::object();
    std::vector<TextNodeView> nodes;
    PageMetricsView metrics;
    int width = 0;
    int height = 0;
    std::string format_profile;
    std::string source_lang;
    std::string target_lang;
    bool is_color = false;
    bool is_spread = false;
    bool zero_based_reading_order = false;

    static PageDomModel parse_from_page_dom_response(const JsonValue& resp);

    std::set<std::string> duplicate_node_ids;
    std::string bubble_key(size_t idx) const;
    bool apply_node_edit(size_t idx, const TextNodeView& updated);

    void add_manual_node(const TextNodeView& node);

    bool delete_node(size_t idx);

    JsonValue build_rerender_payload(const std::string& target_lang_override, bool mark_reviewed) const;
};

struct Character {
    int64_t id = 0;
    int64_t work_id = 0;
    std::string cluster_key;
    std::string name_raw;
    std::string name_target;
    std::string first_person;
    std::string speech_style;
};

struct CharacterRelation {
    int64_t work_id = 0;
    int64_t from_char_id = 0;
    int64_t to_char_id = 0;
    std::string honorific_target;
    std::string register_note;
};

struct GlossaryTerm {
    int64_t id = 0;
    int64_t work_id = 0;
    std::string source_term;
    std::string target_term;
    std::string ruby_override;
    std::string notes;
};

struct WorkPersonas {
    std::vector<Character> characters;
    std::vector<CharacterRelation> relations;
    std::vector<GlossaryTerm> glossary;
};

struct ComicSource {
    int64_t id = 0;
    std::string name;
    std::string kind;
    std::string base_url;
    std::map<std::string, std::string> headers;
    std::string default_profile;
    std::string created_at;
};

struct SourcePageAsset {
    int index = 0;
    std::string filename;
    std::string url;
    std::map<std::string, std::string> headers;
};

struct SourceChapterEntry {
    std::string id;
    std::string title;
    std::string chapter_num;
    std::string volume;
    std::string language;
    int page_count = 0;
    std::string source_kind;
    std::string url;
    std::string archive_url;
    std::vector<SourcePageAsset> pages;
    std::string publish_at;
    std::string unavailable_reason;
    bool readable() const {
        return unavailable_reason.empty() && (!pages.empty() || !archive_url.empty() || !url.empty() ||
                                              (source_kind == "plugin" && !id.empty()));
    }
};

struct SourceComicEntry {
    std::string id;
    std::string title;
    std::string description;
    std::string cover_url;
    std::string source_kind;
    std::string url;
    std::string format_profile;
    std::vector<std::string> languages;
    std::vector<std::string> tags;
    std::vector<SourceChapterEntry> chapters;
};

struct SourceBrowseResult {
    SourceBrowseKind kind = SourceBrowseKind::Unknown;
    std::string title;
    std::string source_kind;
    std::vector<SourceComicEntry> comics;
    std::vector<SourceChapterEntry> chapters;
    std::vector<SourcePageAsset> pages;
    std::string archive_url;
    std::string next_url;
    int next_offset = 0;
    std::string work_title;
    std::string chapter_title;
};

struct JobUnitState {
    int index = 0;
    std::string filename;
    int64_t page_id = 0;
    std::string stage;
    std::string updated_at;
    std::string error;
    std::string error_code;
};

struct JobLogEntry {
    std::string at;
    std::string stage;
    std::string filename;
    std::string level;
    std::string message;
};

struct JobSnapshot {
    std::string id;
    uint64_t version = 0;
    std::string status;
    bool cancel_requested = false;
    std::string source_kind;
    std::string work_title;
    std::string chapter_title;
    int64_t work_id = 0;
    int total_units = 0;
    int downloaded_units = 0;
    int completed_units = 0;
    std::string current_stage;
    std::string current_file;
    std::string message;
    std::vector<int64_t> page_ids;
    std::vector<JobUnitState> units;
    std::vector<JobLogEntry> logs;
    int64_t avg_page_ms = 0;
    int64_t eta_ms = 0;
    std::string error;
    std::string error_code;
    std::string started_at;
    std::string updated_at;
    int64_t elapsed_ms = 0;
};

struct JobFeed {
    uint64_t version = 0;
    std::vector<JobSnapshot> jobs;
    std::optional<JobSnapshot> active_job;
};

struct RuntimeSettings {
    std::string device = "auto";
    int max_concurrency = 1;
    int llm_max_concurrency = 8;
    std::string target_lang = "zh-CN";
    std::string proxy_url;
    std::string llm_base_url;
    std::string llm_api_key;
    std::string llm_model;
    std::string llm_reasoning_effort = "omit";
    int llm_timeout_seconds = 300;
    bool llm_vision = false;
    bool llm_source_prepass = false;
    bool llm_vision_audit = false;
    bool preserve_art_text = false;
    int llm_batch_size = 32;
    std::string translation_style = "natural";
    std::string translation_context;
    int translation_cache_size = 512;
};

struct ModelPreset {
    std::string provider;
    std::string model_id;
    std::string display_name;
    std::string base_url;
    bool supports_vision = false;
    bool has_api_key = false;
};

struct SettingsBundle {
    RuntimeSettings settings;
    bool llm_api_key_set = false;
    std::string llm_api_key_masked;
    bool engine_managed = false;
    std::string settings_file;
    std::vector<ModelPreset> local_presets;
    std::string warning;
    bool engine_connected = false;
    bool llm_configured = false;
};

struct TestLlmOutcome {
    bool ok = false;
    int64_t latency_ms = 0;
    std::string model;
    std::string reasoning_effort;
    std::string error;
};

struct TranslateBoxResult {
    std::array<int, 4> bbox{};
    bool is_text = false;
    std::string source_text;
    std::string target_text;
    std::vector<std::string> target_segments;
    std::string detected_source_lang;
};

struct TranslationAlternative {
    std::string text;
    std::string tone;
    std::string rationale;
};

struct NodeRefineResult {
    std::string node_id;
    std::string source_text;
    std::string previous_target_text;
    std::string target_text;
    std::vector<std::string> target_segments;
    std::string detected_source_lang;
    std::string style;
};

struct NodeAlternativesResult {
    std::string detected_source_lang;
    std::string target_lang;
    std::vector<TranslationAlternative> alternatives;
    bool cached = false;
};

struct SetupModelStatus {
    std::string id;
    std::string name;
    bool ready = false;
    bool required = true;
    int64_t size_bytes = 0;
    int64_t downloaded_bytes = 0;
    std::string license;
    std::string path;
};

struct SetupStatus {
    bool ready = false;
    bool runtime_ready = false;
    bool models_ready = false;
    bool uv_available = false;
    bool cuda_available = false;
    std::string recommended_profile = "cpu";
    std::string active_profile;
    std::string data_dir;
    std::string models_dir;
    std::string python_path;
    bool installing = false;
    std::string stage;
    std::string message;
    double progress = 0.0;
    std::string error;
    bool progress_known = true;
    std::string error_code;
    std::vector<SetupModelStatus> models;

    int ready_model_count() const noexcept {
        int c = 0;
        for (const auto& m : models) {
            if (m.ready) ++c;
        }
        return c;
    }

    int missing_required_model_count() const noexcept {
        int c = 0;
        for (const auto& m : models) {
            if (m.required && !m.ready) ++c;
        }
        return c;
    }
};

struct UpdateCheckResult {
    bool checked = false;
    std::string current_version;
    std::string latest_version;
    bool update_available = false;
    std::string release_url;
    std::string download_url;
    std::string release_notes;
    std::string published_at;
    std::string error;
};

int display_reading_order(const PageDomModel& dom, size_t idx) noexcept;

HealthInfo parse_health(const JsonValue& j);
StoreStats parse_stats(const JsonValue& j);
Work parse_work(const JsonValue& j);
std::vector<Work> parse_works_response(const JsonValue& j);
PageSummary parse_page_summary(const JsonValue& j);
std::vector<PageSummary> parse_pages_response(const JsonValue& j);
TextNodeView parse_text_node(const JsonValue& j);
PageMetricsView parse_page_metrics(const JsonValue& j);
WorkPersonas parse_personas(const JsonValue& j);
ComicSource parse_comic_source(const JsonValue& item);
void parse_sources_response(const JsonValue& j,
                            std::vector<ComicSource>& out_sources);
SourceBrowseResult parse_source_browse_result(const JsonValue& j);
JobSnapshot parse_job_snapshot(const JsonValue& j);
std::optional<JobFeed> parse_jobs_response(const JsonValue& j);
RuntimeSettings parse_runtime_settings(const JsonValue& j);
SettingsBundle parse_settings_bundle(const JsonValue& j);
TestLlmOutcome parse_test_llm_outcome(const JsonValue& j);
TranslateBoxResult parse_translate_box_result(const JsonValue& j);
NodeRefineResult parse_node_refine_result(const JsonValue& j);
NodeAlternativesResult parse_node_alternatives_result(const JsonValue& j);
SetupStatus parse_setup_status(const JsonValue& j);
UpdateCheckResult parse_update_check(const JsonValue& j);

JsonValue serialize_glossary_term(const GlossaryTerm& term);
JsonValue serialize_character(const Character& ch);
JsonValue serialize_relation(const CharacterRelation& rel);
JsonValue serialize_comic_source(const ComicSource& src);
JsonValue serialize_source_page(const SourcePageAsset& page);

}
