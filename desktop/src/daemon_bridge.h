#pragma once

#include "domain.h"
#include "http_client.h"

#include <SDL3/SDL_surface.h>
#include <etch/etch.h>
#include <inlay/inlay.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace prismt {

struct BootstrapLoadedPayload {
    std::optional<std::vector<ImportedFont>> fonts;
    HealthInfo health;
    StoreStats stats;
    bool stats_loaded = false;
    std::optional<std::vector<Work>> works;
    std::optional<JobFeed> feed;
    std::optional<std::vector<ComicSource>> sources;
    std::optional<SetupStatus> setup_status;
};

struct PagesLoadedPayload {
    bool for_reader = false;
    int64_t work_id = 0;
    std::vector<PageSummary> pages;
    bool review_only = false;
};

struct PageDetailsLoadedPayload {
    int64_t page_id = 0;
    int64_t work_id = 0;
    PageDomModel dom_model;
};

struct WorkPersonasLoadedPayload {
    int64_t work_id = 0;
    WorkPersonas personas;
};

struct PagePreviewPayload {
    int64_t page_id = 0;
    std::string revision;
    std::shared_ptr<etch::DecodedImage> pixels;
    std::vector<double> font_sizes;
};

struct PageImageLoadedPayload {
    int64_t page_id = 0;
    PageImageLayer layer = PageImageLayer::Raw;
    bool last = false;
    std::shared_ptr<etch::DecodedImage> pixels;
    std::vector<uint8_t> thumbnail_source;
};

struct SettingsLoadedPayload {
    SettingsBundle settings_bundle;
};

struct SettingsSavedPayload {
    SettingsBundle settings_bundle;
    HealthInfo health;
};

struct ModelsListedPayload {
    std::string error_code;
    std::vector<std::string> ids;
};

struct LlmTestedPayload {
    TestLlmOutcome outcome;
};

struct JobStartedPayload {
    JobSnapshot job;
    std::vector<uint8_t> preview_image_bytes;
    std::string preview_filename;
};

struct JobCanceledPayload {
    JobSnapshot job;
};

struct SseStatusChangedPayload {
    bool connected = false;
    std::string status_text;
};

struct PageRerenderedPayload {
    int64_t page_id = 0;
    int64_t work_id = 0;
    PageDomModel dom_model;
    bool review_only = false;
};

struct PageRetranslatedPayload {
    int64_t page_id = 0;
    int64_t work_id = 0;
    PageDomModel dom_model;
};

struct BoxTranslatedPayload {
    int64_t page_id = 0;
    std::array<int, 4> bbox = {0, 0, 0, 0};
    TranslateBoxResult result;
};

struct NodeRefinedPayload {
    int64_t page_id = 0;
    std::string node_id;
    NodeRefineResult result;
};

struct NodeAlternativesPayload {
    int64_t page_id = 0;
    std::string node_id;
    NodeAlternativesResult result;
};

struct PageDeletedPayload {
    int64_t page_id = 0;
    int64_t work_id = 0;
};

struct WorkRenamedPayload {
    int64_t work_id = 0;
    Work work;
};

struct WorkDeletedPayload {
    int64_t work_id = 0;
};

struct PersonasUpdatedPayload {
    int64_t work_id = 0;
    std::optional<WorkPersonas> personas;
};

struct SourcesUpdatedPayload {
    std::optional<ComicSource> created;
    int64_t deleted_id = 0;
};

struct SourceProbedPayload {
    bool search=false;
    SourceBrowseResult browse_result;
};

struct PluginPermissionsPayload {
    std::string name, script;
    std::vector<std::string> origins;
};
struct FontImportedPayload {
    ImportedFont font;
};
struct ReaderBookPayload {
    std::string id, digest, title, chapter, profile;
    int count = 0;
    bool online = false;
};
struct ReaderImagePayload {
    std::shared_ptr<SDL_Surface> pixels;
};

struct SourcePreviewPayload {
    std::string cover_key;
    std::vector<uint8_t> png;
};

struct FileExportedPayload {
    std::string label;
    std::string saved_path;
    size_t bytes_written = 0;
    int skipped_pages = -1;
    int exported_pages = -1;
    int archive_entries = -1;
};

struct BatchExportedPayload {
    std::string target_dir;
    int exported_count = 0;
    int skipped_count = 0;
    int failed_count = 0;
    size_t total_bytes = 0;
};

struct SetupStatusLoadedPayload {
    SetupStatus status;
    bool from_install_start = false;
    bool from_install_cancel = false;
};

struct UpdateCheckedPayload {
    UpdateCheckResult result;
};

struct LocalDaemonReadyPayload {
    bool already_running = false;
    bool launched = false;
    std::shared_ptr<ManagedDaemonProcess> process;
};

struct ToastErrorPayload {};

using DaemonPayload = std::variant<
    BootstrapLoadedPayload,
    PagesLoadedPayload,
    PageDetailsLoadedPayload,
    WorkPersonasLoadedPayload,
    PageImageLoadedPayload,
    PagePreviewPayload,
    SettingsLoadedPayload,
    SettingsSavedPayload,
    ModelsListedPayload,
    LlmTestedPayload,
    JobStartedPayload,
    JobCanceledPayload,
    JobFeed,
    SseStatusChangedPayload,
    PageRerenderedPayload,
    PageRetranslatedPayload,
    BoxTranslatedPayload,
    NodeRefinedPayload,
    NodeAlternativesPayload,
    PageDeletedPayload,
    WorkRenamedPayload,
    WorkDeletedPayload,
    PersonasUpdatedPayload,
    SourcesUpdatedPayload,
    SourceProbedPayload,
    SourcePreviewPayload, PluginPermissionsPayload, FontImportedPayload, ReaderImagePayload, ReaderBookPayload,
    FileExportedPayload,
    BatchExportedPayload,
    SetupStatusLoadedPayload,
    UpdateCheckedPayload,
    LocalDaemonReadyPayload,
    ToastErrorPayload>;

struct DaemonEvent {
    uint32_t request_id = 0;
    bool ok = false;
    std::string error;
    DaemonPayload payload = ToastErrorPayload{};
    std::string error_code;
};

class DaemonBridge {
public:
    explicit DaemonBridge(std::string base_url = "http://127.0.0.1:3090", std::string admin_token = {});
    ~DaemonBridge();

    DaemonBridge(const DaemonBridge&) = delete;
    DaemonBridge& operator=(const DaemonBridge&) = delete;

    void start(etch::Context* wake_ctx = nullptr, bool enable_sse = true);

    void stop();

    void set_wake_context(etch::Context* wake_ctx) noexcept;
    void set_endpoint(std::string base_url, std::string admin_token);
    std::string base_url() const;
    std::string admin_token() const;

    std::vector<DaemonEvent> poll_events(uint32_t max_events = 64u);
    uint32_t pending_events() const noexcept;

    uint32_t post_event(DaemonEvent ev);

    uint32_t ensure_local_daemon(std::string repo_root, std::string server_url, int probe_timeout_ms = 80);
    uint32_t refresh_bootstrap();
    uint32_t fetch_jobs();
    uint32_t fetch_pages(int64_t work_id, bool only_needs_review = false, bool for_reader = false);
    uint32_t fetch_page_details(int64_t page_id);
    uint32_t fetch_page_images(int64_t page_id, std::vector<PageImageLayer> layers);
    uint32_t fetch_settings();
    uint32_t save_settings(const JsonValue& payload_json);
    uint32_t list_models(const JsonValue& draft);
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
    uint32_t prepare_draft_plate(int64_t page_id, PageImageLayer layer);
    uint32_t preview_page(const PageDomModel& page, const std::map<size_t, TextNodeView>& edits);
    void cancel_preview();
    uint32_t save_page(const PageDomModel& page, bool review_only, bool mark_reviewed, uint32_t preceding_request = 0);
    uint32_t retranslate_page(int64_t page_id, std::string target_lang, std::string base_revision);
    uint32_t translate_box(
        int64_t page_id,
        std::array<int, 4> bbox,
        std::string orientation,
        std::string target_lang, int timeout_seconds);
    void cancel_box();
    uint32_t refine_node(
        int64_t page_id,
        std::string node_id,
        std::string instruction,
        std::string style,
        std::string target_lang,
        int timeout_seconds);
    uint32_t fetch_node_alternatives(
        int64_t page_id,
        std::string node_id,
        int count,
        std::string target_lang,
        int timeout_seconds);
    uint32_t delete_page(int64_t page_id);
    uint32_t rename_work(int64_t work_id, std::string title);
    uint32_t delete_work(int64_t work_id);
    uint32_t upsert_glossary(int64_t work_id, const GlossaryTerm& term);
    uint32_t delete_glossary(int64_t work_id, int64_t term_id);
    uint32_t upsert_character(int64_t work_id, const Character& character);
    uint32_t delete_character(int64_t work_id, int64_t char_id);
    uint32_t upsert_relation(int64_t work_id, const CharacterRelation& relation);
    uint32_t delete_relation(int64_t work_id, int64_t from_id, int64_t to_id);
    uint32_t import_font(std::string path);
    uint32_t inspect_plugin(std::string path);
    uint32_t install_plugin(std::string script);
    uint32_t open_book(std::vector<std::string> files, int64_t source, std::string url, std::string title,
                       std::string chapter, std::string profile);
    void release_book(std::string id);
    uint32_t reader_image(int64_t page_id, bool raw, int64_t source_id, const SourcePageAsset& asset,
                          std::string book);
    void cancel_reader_requests();
    uint32_t create_source(const ComicSource& source);
    uint32_t delete_source(int64_t source_id);
    uint32_t search_source(const JsonValue& input);
    void cancel_search();
    uint32_t load_cover(std::string key, int64_t page_id, int64_t source_id, std::string url);
    uint32_t probe_source(const JsonValue& probe_payload);
    uint32_t preview_source_page(int64_t source_id, const SourcePageAsset& page);
    uint32_t export_file(std::string url_path, std::string save_to_disk_path, std::string label);
    uint32_t batch_export_work_pngs(int64_t work_id, std::string target_dir);
    uint32_t fetch_setup_status();
    uint32_t start_setup_install(std::string profile, bool install_runtime, bool download_models, std::string mirror = "official");
    uint32_t cancel_setup_install();
    uint32_t check_for_updates();

private:
    // Capture the endpoint at submission. A queued edit must never move to another library.
    struct Endpoint {
        HttpClient http;
        const uint32_t first_request;
        std::atomic<bool> retired{false};
        Endpoint(std::string url, std::string token, uint32_t first)
            : http(std::move(url), std::move(token)), first_request(first) {}
        void retire() {
            retired = true;
            http.cancel_sse();
        }
    };
    using CommandFn = std::function<void(HttpClient&, uint32_t)>;
    struct Command {
        uint32_t request_id = 0;
        std::shared_ptr<Endpoint> endpoint;
        CommandFn fn;
        void run() const {
            if (!endpoint->retired) fn(endpoint->http, request_id);
        }
    };

    uint32_t change_personas(int64_t work_id, std::string resource, std::optional<std::string> body = {});
    void ensure_inbox();
    void drain_and_free_inbox();
    uint32_t enqueue(CommandFn fn, std::atomic<uint32_t>* latest = nullptr);
    void worker_loop();
    void image_worker_loop();
    void sse_loop();
    void post_event_with_id(uint32_t req_id, DaemonEvent ev);

    std::atomic<std::shared_ptr<Endpoint>> endpoint_;
    InlayInbox* inbox_ = nullptr;
    std::atomic<etch::Context*> wake_ctx_{nullptr};
    std::atomic<uint32_t> next_req_id_{1u};

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};

    std::mutex cmd_mu_;
    std::condition_variable cmd_cv_;
    std::deque<Command> cmd_queue_;

    // One read-only vision request may run independently of catalog and edit operations.
    void vision_loop();
    std::mutex vision_mu_;
    std::condition_variable vision_cv_;
    std::optional<Command> vision_request_;
    std::stop_source vision_stop_;
    std::thread vision_thread_;
    void preview_loop();
    std::mutex preview_mu_;
    std::condition_variable preview_cv_;
    std::optional<Command> preview_job_;
    std::stop_source preview_stop_;
    std::thread preview_thread_;
    std::thread worker_thread_;
    // Only the command worker reads/writes these receipts. A queued edit may follow its own predecessor.
    std::map<int64_t, std::pair<uint32_t, std::string>> saved_revisions_;
    std::mutex image_mu_;
    std::condition_variable image_cv_;
    void probe_request(HttpClient& http, uint32_t id, const std::string& body, bool search, uint32_t epoch);
    void search_loop();
    std::mutex search_mu_;
    std::condition_variable search_cv_;
    std::deque<Command> search_queue_;
    std::array<std::thread, 4> search_threads_;
    std::atomic<uint32_t> search_epoch_{0};
    std::deque<Command> reader_queue_, cover_queue_;
    std::atomic<uint32_t> reader_epoch_{0};
    std::optional<Command> image_request_, plate_request_, original_request_;
    std::atomic<uint32_t> latest_image_request_{0};
    std::atomic<uint32_t> latest_detail_request_{0};
    // One blocked read (e.g. reconstructing a clean plate) leaves room for the next selection.
    std::array<std::thread, 2> image_threads_;
    std::thread sse_thread_;
};

}
