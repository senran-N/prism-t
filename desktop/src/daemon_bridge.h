#pragma once

#include "domain.h"
#include "http_client.h"

#include <inlay/inlay.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace prismt {

enum class DaemonEventKind : uint32_t {
    BootstrapLoaded = 1,
    PagesLoaded,
    PageFullLoaded,
    SettingsLoaded,
    SettingsSaved,
    LlmTested,
    JobStarted,
    JobCanceled,
    JobsUpdated,
    SseStatusChanged,
    PageRerendered,
    PageRetranslated,
    BoxTranslated,
    PageDeleted,
    WorkRenamed,
    WorkDeleted,
    PersonasUpdated,
    SourcesUpdated,
    SourceProbed,
    FileExported,
    ToastError,
};

struct DaemonEvent {
    DaemonEventKind kind = DaemonEventKind::ToastError;
    uint32_t request_id = 0;
    bool ok = false;
    std::string error;
    std::string label;

    // Typed payloads populated according to `kind`.
    HealthInfo health;
    StoreStats stats;
    std::vector<Work> works;
    Work work;
    int64_t work_id = 0;
    int64_t page_id = 0;
    std::vector<PageSummary> pages;
    PageDomModel dom_model;
    std::vector<uint8_t> raw_png;
    std::vector<uint8_t> composite_png;
    WorkPersonas personas;
    std::vector<ComicSource> sources;
    std::vector<BuiltinSourceKind> builtin_sources;
    SourceBrowseResult browse_result;
    std::vector<JobSnapshot> jobs;
    std::optional<JobSnapshot> active_job;
    JobSnapshot job;
    uint64_t sse_version = 0;
    bool sse_connected = false;
    SettingsBundle settings_bundle;
    TestLlmOutcome test_llm_outcome;
    std::array<int, 4> box_bbox = {0, 0, 0, 0};
    TranslateBoxResult translate_box_result;
    std::string saved_path;
    size_t bytes_written = 0;
};

class DaemonBridge {
public:
    explicit DaemonBridge(std::string base_url = "http://127.0.0.1:3090", std::string admin_token = {});
    ~DaemonBridge();

    DaemonBridge(const DaemonBridge&) = delete;
    DaemonBridge& operator=(const DaemonBridge&) = delete;

    // Starts the HTTP worker thread and optional SSE listener thread.
    void start(etch::Context* wake_ctx = nullptr, bool enable_sse = true);

    // Stops worker and SSE threads cleanly and closes/drains the inbox.
    void stop();

    void set_wake_context(etch::Context* wake_ctx) noexcept;
    void set_endpoint(std::string base_url, std::string admin_token);
    std::string base_url() const;
    std::string admin_token() const;

    // Main-thread consumer API backed by InlayInbox.
    std::vector<DaemonEvent> poll_events(uint32_t max_events = 64u);
    uint32_t pending_events() const noexcept;

    // Posts an immutable event directly through the InlayInbox + wake_up path.
    uint32_t post_event(DaemonEvent ev);

    // Asynchronous daemon commands (return monotonic request_id).
    uint32_t refresh_bootstrap();
    uint32_t fetch_pages(int64_t work_id, bool only_needs_review = false);
    uint32_t fetch_page_full(int64_t page_id);
    uint32_t fetch_settings();
    uint32_t save_settings(const JsonValue& payload_json);
    uint32_t test_llm(const JsonValue& payload_json);
    uint32_t start_translate_job(
        std::vector<std::string> files,
        std::vector<std::string> ref_files,
        std::string work_title,
        std::string chapter_title,
        std::string format_profile,
        std::string target_lang,
        bool analyze_only);
    uint32_t start_source_translate_job(const JsonValue& payload_json);
    uint32_t cancel_job(std::string job_id);
    uint32_t rerender_page(int64_t page_id, const JsonValue& payload_json);
    uint32_t retranslate_page(int64_t page_id, std::string target_lang);
    uint32_t translate_box(
        int64_t page_id,
        std::array<int, 4> bbox,
        std::string orientation,
        std::string target_lang);
    uint32_t delete_page(int64_t page_id);
    uint32_t rename_work(int64_t work_id, std::string title);
    uint32_t delete_work(int64_t work_id);
    uint32_t upsert_glossary(int64_t work_id, const GlossaryTerm& term);
    uint32_t upsert_character(int64_t work_id, const Character& character);
    uint32_t upsert_relation(int64_t work_id, const CharacterRelation& relation);
    uint32_t create_source(const ComicSource& source);
    uint32_t delete_source(int64_t source_id);
    uint32_t probe_source(const JsonValue& probe_payload);
    uint32_t export_file(std::string url_path, std::string save_to_disk_path, std::string label);

private:
    struct Command {
        uint32_t request_id = 0;
        std::function<void(uint32_t)> fn;
    };

    void ensure_inbox();
    void drain_and_free_inbox();
    uint32_t enqueue(std::function<void(uint32_t)> fn);
    void worker_loop();
    void sse_loop();
    void post_event_with_id(uint32_t req_id, DaemonEvent ev);

    HttpClient http_;
    InlayInbox* inbox_ = nullptr;
    std::atomic<etch::Context*> wake_ctx_{nullptr};
    std::atomic<uint32_t> next_req_id_{1u};

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};

    std::mutex cmd_mu_;
    std::condition_variable cmd_cv_;
    std::deque<Command> cmd_queue_;

    std::thread worker_thread_;
    std::thread sse_thread_;
};

} // namespace prismt
