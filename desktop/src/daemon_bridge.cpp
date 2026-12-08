#include "daemon_bridge.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#endif

namespace prismt {

namespace {

std::string extract_http_error(const HttpResponse& r, std::string_view context) {
    if (!r.error.empty()) {
        return std::string(context) + ": " + r.error;
    }
    if (!r.body.empty()) {
        const auto parsed = parse_json(r.body);
        if (parsed.ok && parsed.value.is_object()) {
            const std::string api_err = parsed.value.get_string("error");
            if (!api_err.empty()) {
                return api_err;
            }
        }
    }
    return std::string(context) + ": HTTP " + std::to_string(r.status);
}

std::vector<uint8_t> string_to_bytes(const std::string& s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

#ifdef _WIN32
std::wstring utf8_to_wide_path(std::string_view s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8_path(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}
#endif

std::filesystem::path utf8_to_fs_path(std::string_view s) {
#ifdef _WIN32
    return std::filesystem::path(utf8_to_wide_path(s));
#else
    return std::filesystem::path(s);
#endif
}

std::string fs_path_to_utf8(const std::filesystem::path& p) {
#ifdef _WIN32
    return wide_to_utf8_path(p.wstring());
#else
    return p.string();
#endif
}

bool is_supported_preview_image_ext(const std::filesystem::path& p) {
    std::string ext = fs_path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".bmp";
}

bool read_preview_image_bytes(const std::filesystem::path& p, std::vector<uint8_t>& out, size_t max_bytes) {
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const std::streamoff sz = ifs.tellg();
    if (sz <= 0 || static_cast<uint64_t>(sz) > static_cast<uint64_t>(max_bytes)) {
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(out.data()), sz)) {
        out.clear();
        return false;
    }
    return true;
}

std::string sanitize_export_stem(std::string_view filename, int index_one_based) {
    std::string stem = fs_path_to_utf8(utf8_to_fs_path(filename).stem());
    std::string cleaned;
    cleaned.reserve(stem.size());
    for (unsigned char c : stem) {
        if (c < 0x20u || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            cleaned.push_back('_');
        } else {
            cleaned.push_back(static_cast<char>(c));
        }
    }
    while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.')) {
        cleaned.pop_back();
    }
    char prefix[24] = {};
    std::snprintf(prefix, sizeof(prefix), "%03d_", index_one_based);
    if (cleaned.empty()) {
        return std::string(prefix) + "page.png";
    }
    return std::string(prefix) + cleaned + ".png";
}

bool write_file_atomic(const std::string& dst_utf8, const std::string& data, std::string& out_err) {
#ifdef _WIN32
    const std::filesystem::path dst(utf8_to_wide_path(dst_utf8));
#else
    const std::filesystem::path dst(dst_utf8);
#endif
    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) {
            out_err = "failed to create parent directory: " + ec.message();
            return false;
        }
    }
    std::filesystem::path tmp = dst;
    tmp += ".prismt_tmp";

    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            out_err = "cannot open destination for writing: " + dst_utf8;
            return false;
        }
        if (!data.empty()) {
            ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        }
        ofs.flush();
        if (!ofs) {
            out_err = "failed writing output file: " + dst_utf8;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        std::filesystem::remove(tmp, ec);
        out_err = "atomic move failed (Win32 error " + std::to_string(code) + ")";
        return false;
    }
#else
    std::filesystem::rename(tmp, dst, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        out_err = "atomic rename failed: " + ec.message();
        return false;
    }
#endif
    return true;
}

}

DaemonBridge::DaemonBridge(std::string base_url, std::string admin_token)
    : http_(std::move(base_url), std::move(admin_token)) {
    ensure_inbox();
}

DaemonBridge::~DaemonBridge() {
    stop();
    if (inbox_) {
        drain_and_free_inbox();
        inlay_inbox_destroy(inbox_);
        inbox_ = nullptr;
    }
}

void DaemonBridge::ensure_inbox() {
    if (inbox_) return;
    InlayInboxDesc desc = inlay_inbox_desc_default();
    desc.max_messages = 1024u;
    desc.max_bytes = 64u * 1024u;
    desc.wake_event_type = 0u;
    inbox_ = inlay_inbox_create(&desc);
}

void DaemonBridge::drain_and_free_inbox() {
    if (!inbox_) return;
    for (;;) {
        InlayInboxMessage msg = {};
        DaemonEvent* ptr = nullptr;
        const InlayInboxStatus st = inlay_inbox_take(
            inbox_, &msg, &ptr, static_cast<uint32_t>(sizeof(ptr)));
        if (st != INLAY_INBOX_OK) break;
        delete ptr;
    }
}

void DaemonBridge::start(etch::Context* wake_ctx, bool enable_sse) {
    if (running_.exchange(true)) {
        set_wake_context(wake_ctx);
        return;
    }
    if (inbox_) {
        drain_and_free_inbox();
        inlay_inbox_destroy(inbox_);
        inbox_ = nullptr;
    }
    ensure_inbox();
    wake_ctx_.store(wake_ctx, std::memory_order_release);
    stop_flag_.store(false, std::memory_order_release);

    worker_thread_ = std::thread(&DaemonBridge::worker_loop, this);
    if (enable_sse) {
        sse_thread_ = std::thread(&DaemonBridge::sse_loop, this);
    }
}

void DaemonBridge::stop() {
    stop_flag_.store(true, std::memory_order_release);
    http_.cancel_sse();
    {
        std::lock_guard<std::mutex> lock(cmd_mu_);
        cmd_queue_.clear();
    }
    cmd_cv_.notify_all();

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    if (sse_thread_.joinable()) {
        sse_thread_.join();
    }
    if (inbox_) {
        inlay_inbox_close(inbox_);
    }
    wake_ctx_.store(nullptr, std::memory_order_release);
    running_.store(false, std::memory_order_release);
}

void DaemonBridge::set_wake_context(etch::Context* wake_ctx) noexcept {
    wake_ctx_.store(wake_ctx, std::memory_order_release);
}

void DaemonBridge::set_endpoint(std::string base_url, std::string admin_token) {
    http_.set_base_url(std::move(base_url));
    http_.set_admin_token(std::move(admin_token));
    http_.reconnect_sse();
}

std::string DaemonBridge::base_url() const {
    return http_.base_url();
}

std::string DaemonBridge::admin_token() const {
    return http_.admin_token();
}

uint32_t DaemonBridge::pending_events() const noexcept {
    return inbox_ ? inlay_inbox_pending(inbox_) : 0u;
}

uint32_t DaemonBridge::post_event(DaemonEvent ev) {
    const uint32_t id = ev.request_id ? ev.request_id : next_req_id_.fetch_add(1u, std::memory_order_relaxed);
    post_event_with_id(id, std::move(ev));
    return id;
}

void DaemonBridge::post_event_with_id(uint32_t req_id, DaemonEvent ev) {
    if (!inbox_) return;
    ev.request_id = req_id;
    const auto kind_val = static_cast<uint32_t>(ev.payload.index() + 1u);
    auto* heap_ev = new DaemonEvent(std::move(ev));
    const InlayInboxStatus st = inlay_inbox_post(
        inbox_, kind_val, req_id, &heap_ev, static_cast<uint32_t>(sizeof(heap_ev)));
    if (st != INLAY_INBOX_OK) {
        delete heap_ev;
        return;
    }
    if (etch::Context* ctx = wake_ctx_.load(std::memory_order_acquire)) {
        etch::wake_up(ctx);
    }
}

std::vector<DaemonEvent> DaemonBridge::poll_events(uint32_t max_events) {
    std::vector<DaemonEvent> out;
    if (!inbox_) return out;
    const uint32_t limit = max_events > 0u ? max_events : 64u;
    for (uint32_t i = 0; i < limit; ++i) {
        InlayInboxMessage msg = {};
        DaemonEvent* ptr = nullptr;
        const InlayInboxStatus st = inlay_inbox_take(
            inbox_, &msg, &ptr, static_cast<uint32_t>(sizeof(ptr)));
        if (st != INLAY_INBOX_OK) break;
        if (ptr) {
            out.push_back(std::move(*ptr));
            delete ptr;
        }
    }
    return out;
}

uint32_t DaemonBridge::enqueue(std::function<void(uint32_t)> fn) {
    const uint32_t req_id = next_req_id_.fetch_add(1u, std::memory_order_relaxed);
    if (!running_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(cmd_mu_);
        cmd_queue_.push_back(Command{req_id, std::move(fn)});
        return req_id;
    }
    {
        std::lock_guard<std::mutex> lock(cmd_mu_);
        cmd_queue_.push_back(Command{req_id, std::move(fn)});
    }
    cmd_cv_.notify_one();
    return req_id;
}

void DaemonBridge::worker_loop() {
    while (true) {
        Command cmd;
        {
            std::unique_lock<std::mutex> lock(cmd_mu_);
            cmd_cv_.wait(lock, [this]() {
                return stop_flag_.load(std::memory_order_acquire) || !cmd_queue_.empty();
            });
            if (stop_flag_.load(std::memory_order_acquire)) {
                break;
            }
            cmd = std::move(cmd_queue_.front());
            cmd_queue_.pop_front();
        }
        if (cmd.fn && !stop_flag_.load(std::memory_order_acquire)) {
            cmd.fn(cmd.request_id);
        }
    }
}

void DaemonBridge::sse_loop() {
    http_.stream_sse(
        "/api/v1/events",
        stop_flag_,
        [this](const SseFrame& frame) {
            if (stop_flag_.load(std::memory_order_acquire)) return;
            if (frame.data.empty()) return;
            const auto parsed = parse_json(frame.data);
            if (!parsed.ok || !parsed.value.is_object()) return;

            DaemonEvent ev;
            auto& payload = ev.payload.emplace<JobsUpdatedPayload>();
            ev.ok = true;
            parse_jobs_response(parsed.value, payload.jobs, payload.active_job, &payload.sse_version);
            post_event_with_id(0u, std::move(ev));
        },
        [this](bool connected, const std::string& msg) {
            if (stop_flag_.load(std::memory_order_acquire)) return;
            DaemonEvent ev;
            auto& payload = ev.payload.emplace<SseStatusChangedPayload>();
            ev.ok = connected;
            payload.connected = connected;
            payload.status_text = msg;
            post_event_with_id(0u, std::move(ev));
        });
}

std::string strip_listen_host_port(std::string_view url) {
    std::string_view s = url;
    if (const size_t pos = s.find("://"); pos != std::string_view::npos) {
        s.remove_prefix(pos + 3u);
    }
    if (const size_t slash = s.find('/'); slash != std::string_view::npos) {
        s = s.substr(0u, slash);
    }
    return s.empty() ? std::string("127.0.0.1:3090") : std::string(s);
}

uint32_t DaemonBridge::ensure_local_daemon(std::string repo_root, std::string server_url, int probe_timeout_ms) {
    return enqueue([this, repo = std::move(repo_root), url = std::move(server_url), probe_ms = probe_timeout_ms](uint32_t req_id) {
        if (stop_flag_.load(std::memory_order_acquire)) return;
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<LocalDaemonReadyPayload>();
        if (is_daemon_listening(url, probe_ms)) {
            ev.ok = true;
            payload.already_running = true;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (stop_flag_.load(std::memory_order_acquire)) return;
        auto proc = std::make_shared<ManagedDaemonProcess>();
        std::string launch_err;
        if (launch_local_prismtd(repo, strip_listen_host_port(url), &launch_err, proc.get())) {
            ev.ok = true;
            payload.launched = true;
            payload.process = std::move(proc);
        } else {
            ev.ok = false;
            ev.error = std::move(launch_err);
        }
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::refresh_bootstrap() {
    return enqueue([this](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<BootstrapLoadedPayload>();

        const auto r_health = http_.get("/api/v1/health", 10000);
        if (!r_health.ok()) {
            ev.ok = false;
            ev.error = extract_http_error(r_health, "health check failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto p = parse_json(r_health.body); p.ok) {
            payload.health = parse_health(p.value);
        }

        if (const auto r_stats = http_.get("/api/v1/stats", 10000); r_stats.ok()) {
            if (auto p = parse_json(r_stats.body); p.ok) {
                payload.stats = parse_stats(p.value);
            }
        }
        if (const auto r_works = http_.get("/api/v1/works", 15000); r_works.ok()) {
            if (auto p = parse_json(r_works.body); p.ok) {
                payload.works = parse_works_response(p.value);
            }
        }
        if (const auto r_jobs = http_.get("/api/v1/jobs", 10000); r_jobs.ok()) {
            if (auto p = parse_json(r_jobs.body); p.ok) {
                parse_jobs_response(p.value, payload.jobs, payload.active_job, &payload.sse_version);
            }
        }
        if (const auto r_src = http_.get("/api/v1/sources", 10000); r_src.ok()) {
            if (auto p = parse_json(r_src.body); p.ok) {
                parse_sources_response(p.value, payload.sources, payload.builtin_sources);
            }
        }
        if (const auto r_setup = http_.get("/api/v1/setup/status", 10000); r_setup.ok()) {
            if (auto p = parse_json(r_setup.body); p.ok) {
                payload.setup_status = parse_setup_status(p.value);
            }
        }

        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_jobs() {
    return enqueue([this](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobsUpdatedPayload>();
        const auto r = http_.get("/api/v1/jobs", 10000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "fetch jobs failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid jobs JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        parse_jobs_response(parsed.value, payload.jobs, payload.active_job, &payload.sse_version);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_pages(int64_t work_id, bool only_needs_review) {
    return enqueue([this, work_id, only_needs_review](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PagesLoadedPayload>();
        payload.work_id = work_id;

        std::string path = "/api/v1/pages";
        bool has_q = false;
        if (work_id > 0) {
            path += "?work_id=" + std::to_string(work_id);
            has_q = true;
        }
        if (only_needs_review) {
            path += has_q ? "&needs_review=1" : "?needs_review=1";
        }
        const auto r = http_.get(path, 20000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "fetch pages failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid pages JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.pages = parse_pages_response(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_page_full(int64_t page_id) {
    return enqueue([this, page_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageFullLoadedPayload>();
        payload.page_id = page_id;

        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        const auto r_dom = http_.get(base + "/dom", 30000);
        if (!r_dom.ok()) {
            ev.error = extract_http_error(r_dom, "fetch page DOM failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r_dom.body);
        if (!parsed.ok) {
            ev.error = "invalid page DOM JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.dom_model = PageDomModel::parse_from_page_dom_response(parsed.value);
        payload.work_id = payload.dom_model.summary.work_id;

        if (const auto r_raw = http_.get(base + "/raw", 30000); r_raw.ok()) {
            payload.raw_png = string_to_bytes(r_raw.body);
        }
        if (const auto r_clean = http_.get(base + "/clean", 30000); r_clean.ok()) {
            payload.clean_png = string_to_bytes(r_clean.body);
        }
        if (const auto r_comp = http_.get(base + "/composite", 30000); r_comp.ok()) {
            payload.composite_png = string_to_bytes(r_comp.body);
        }
        if (payload.work_id > 0) {
            const auto r_pers = http_.get("/api/v1/works/" + std::to_string(payload.work_id) + "/personas", 15000);
            if (r_pers.ok()) {
                if (auto p = parse_json(r_pers.body); p.ok) {
                    payload.personas = parse_personas(p.value);
                }
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_settings() {
    return enqueue([this](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SettingsLoadedPayload>();
        const auto r = http_.get("/api/v1/settings", 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "fetch settings failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid settings JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.settings_bundle = parse_settings_bundle(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::save_settings(const JsonValue& payload_json) {
    const std::string body = payload_json.dump();
    return enqueue([this, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SettingsSavedPayload>();
        const auto r = http_.post_json("/api/v1/settings", body, 60000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "save settings failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid settings response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.settings_bundle = parse_settings_bundle(parsed.value);
        payload.health = parse_health(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::test_llm(const JsonValue& payload_json) {
    const std::string body = payload_json.dump();
    return enqueue([this, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<LlmTestedPayload>();
        const auto r = http_.post_json("/api/v1/settings/test-llm", body, 45000);
        const auto parsed = parse_json(r.body);
        if (parsed.ok && parsed.value.is_object()) {
            payload.outcome = parse_test_llm_outcome(parsed.value);
            ev.ok = payload.outcome.ok && r.ok();
            if (!ev.ok) {
                ev.error = !payload.outcome.error.empty()
                               ? payload.outcome.error
                               : extract_http_error(r, "LLM test failed");
            }
        } else {
            ev.ok = false;
            ev.error = extract_http_error(r, "LLM test failed");
            payload.outcome.ok = false;
            payload.outcome.error = ev.error;
        }
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::start_translate_job(
    std::vector<std::string> files,
    std::vector<std::string> ref_files,
    std::string work_title,
    std::string chapter_title,
    std::string format_profile,
    std::string target_lang,
    bool analyze_only)
{
    return enqueue([this,
                    files = std::move(files),
                    ref_files = std::move(ref_files),
                    work_title = std::move(work_title),
                    chapter_title = std::move(chapter_title),
                    format_profile = std::move(format_profile),
                    target_lang = std::move(target_lang),
                    analyze_only](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobStartedPayload>();

        std::vector<std::pair<std::string, std::string>> fields;
        if (!work_title.empty()) fields.emplace_back("work_title", work_title);
        if (!chapter_title.empty()) fields.emplace_back("chapter_title", chapter_title);
        if (!format_profile.empty()) fields.emplace_back("format_profile", format_profile);
        if (!target_lang.empty()) fields.emplace_back("target_lang", target_lang);
        if (analyze_only) fields.emplace_back("analyze_only", "1");

        std::vector<MultipartFile> mp_files;
        mp_files.reserve(files.size() + ref_files.size());
        for (const auto& p : files) {
            MultipartFile mf;
            mf.field_name = "files";
            mf.source = utf8_to_fs_path(p);
            mp_files.push_back(std::move(mf));
        }
        for (const auto& p : ref_files) {
            MultipartFile mf;
            mf.field_name = "ref_files";
            mf.source = utf8_to_fs_path(p);
            mp_files.push_back(std::move(mf));
        }

        const auto r = http_.post_multipart("/api/v1/jobs/translate", fields, mp_files, 180000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "start translate job failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid job response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.job = parse_job_snapshot(parsed.value.at("job"));
        if (!files.empty()) {
            constexpr size_t kMaxPreviewImageBytes = 32u * 1024u * 1024u;
            const std::filesystem::path first_path = utf8_to_fs_path(files[0]);
            if (is_supported_preview_image_ext(first_path) &&
                read_preview_image_bytes(first_path, payload.preview_image_bytes, kMaxPreviewImageBytes)) {
                payload.preview_filename = fs_path_to_utf8(first_path.filename());
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::start_source_translate_job(const JsonValue& payload_json) {
    const std::string body = payload_json.dump();
    return enqueue([this, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobStartedPayload>();
        const auto r = http_.post_json("/api/v1/jobs/source-translate", body, 60000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "start source translate job failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid source job response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.job = parse_job_snapshot(parsed.value.at("job"));
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::cancel_job(std::string job_id) {
    return enqueue([this, job_id = std::move(job_id)](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobCanceledPayload>();
        const auto r = http_.post_json("/api/v1/jobs/" + job_id + "/cancel", "{}", 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "cancel job failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto parsed = parse_json(r.body); parsed.ok) {
            payload.job = parse_job_snapshot(parsed.value.at("job"));
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::rerender_page(int64_t page_id, const JsonValue& payload_json) {
    const std::string body = payload_json.dump();
    return enqueue([this, page_id, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageRerenderedPayload>();
        payload.page_id = page_id;

        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        const auto r = http_.post_json(base + "/rerender", body, 60000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "rerender page failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid rerender response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.dom_model = PageDomModel::parse_from_page_dom_response(parsed.value);
        payload.work_id = payload.dom_model.summary.work_id;
        if (const auto r_comp = http_.get(base + "/composite", 30000); r_comp.ok()) {
            payload.composite_png = string_to_bytes(r_comp.body);
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::mark_page_reviewed(int64_t page_id) {
    return enqueue([this, page_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageRerenderedPayload>();
        payload.page_id = page_id;
        payload.review_only = true;

        const std::string path = "/api/v1/pages/" + std::to_string(page_id) + "/review";
        const auto r = http_.post_json(path, R"({"reviewed":true})", 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "mark page reviewed failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid review response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.dom_model = PageDomModel::parse_from_page_dom_response(parsed.value);
        if (payload.dom_model.summary.id <= 0) {
            payload.dom_model.summary.id = page_id;
        }
        payload.work_id = payload.dom_model.summary.work_id;
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::retranslate_page(int64_t page_id, std::string target_lang) {
    JsonValue body_json = JsonValue::object();
    if (!target_lang.empty()) {
        body_json.set("target_lang", std::move(target_lang));
    }
    const std::string body = body_json.dump();
    return enqueue([this, page_id, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageRetranslatedPayload>();
        payload.page_id = page_id;

        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        const auto r = http_.post_json(base + "/translate", body, 300000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "retranslate page failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid retranslate response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.dom_model = PageDomModel::parse_from_page_dom_response(parsed.value);
        payload.work_id = payload.dom_model.summary.work_id;
        if (const auto r_comp = http_.get(base + "/composite", 30000); r_comp.ok()) {
            payload.composite_png = string_to_bytes(r_comp.body);
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::translate_box(
    int64_t page_id,
    std::array<int, 4> bbox,
    std::string orientation,
    std::string target_lang)
{
    JsonValue body_json = JsonValue::object();
    JsonValue::Array box_arr = {bbox[0], bbox[1], bbox[2], bbox[3]};
    body_json.set("bbox", JsonValue(std::move(box_arr)));
    if (!orientation.empty()) body_json.set("orientation", std::move(orientation));
    if (!target_lang.empty()) body_json.set("target_lang", std::move(target_lang));
    const std::string body = body_json.dump();

    return enqueue([this, page_id, bbox, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<BoxTranslatedPayload>();
        payload.page_id = page_id;
        payload.bbox = bbox;

        const auto r = http_.post_json(
            "/api/v1/pages/" + std::to_string(page_id) + "/translate-box", body, 120000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "translate box failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid translate-box response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.result = parse_translate_box_result(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_page(int64_t page_id) {
    return enqueue([this, page_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageDeletedPayload>();
        payload.page_id = page_id;

        const auto r = http_.del("/api/v1/pages/" + std::to_string(page_id), 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete page failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto parsed = parse_json(r.body); parsed.ok) {
            payload.work_id = parsed.value.get_int64("work_id", 0);
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::rename_work(int64_t work_id, std::string title) {
    JsonValue body_json = JsonValue::object();
    body_json.set("title", std::move(title));
    const std::string body = body_json.dump();

    return enqueue([this, work_id, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<WorkRenamedPayload>();
        payload.work_id = work_id;

        const auto r = http_.patch_json("/api/v1/works/" + std::to_string(work_id), body, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "rename work failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto parsed = parse_json(r.body); parsed.ok) {
            payload.work = parse_work(parsed.value);
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_work(int64_t work_id) {
    return enqueue([this, work_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<WorkDeletedPayload>();
        payload.work_id = work_id;

        const auto r = http_.del("/api/v1/works/" + std::to_string(work_id), 20000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete work failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::upsert_glossary(int64_t work_id, const GlossaryTerm& term) {
    const std::string body = serialize_glossary_term(term).dump();
    return enqueue([this, work_id, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        payload.label = "glossary";

        const auto r = http_.post_json("/api/v1/works/" + std::to_string(work_id) + "/glossary", body, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "upsert glossary failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_p = http_.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000); r_p.ok()) {
            if (auto parsed = parse_json(r_p.body); parsed.ok) {
                payload.personas = parse_personas(parsed.value);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_glossary(int64_t work_id, int64_t term_id) {
    return enqueue([this, work_id, term_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        payload.label = "glossary_deleted";

        const auto r = http_.del("/api/v1/works/" + std::to_string(work_id) + "/glossary/" + std::to_string(term_id), 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete glossary failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_p = http_.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000); r_p.ok()) {
            if (auto parsed = parse_json(r_p.body); parsed.ok) {
                payload.personas = parse_personas(parsed.value);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::upsert_character(int64_t work_id, const Character& character) {
    const std::string body = serialize_character(character).dump();
    return enqueue([this, work_id, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        payload.label = "character";

        const auto r = http_.post_json("/api/v1/works/" + std::to_string(work_id) + "/characters", body, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "upsert character failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_p = http_.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000); r_p.ok()) {
            if (auto parsed = parse_json(r_p.body); parsed.ok) {
                payload.personas = parse_personas(parsed.value);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_character(int64_t work_id, int64_t char_id) {
    return enqueue([this, work_id, char_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        payload.label = "character_deleted";

        const auto r = http_.del("/api/v1/works/" + std::to_string(work_id) + "/characters/" + std::to_string(char_id), 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete character failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_p = http_.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000); r_p.ok()) {
            if (auto parsed = parse_json(r_p.body); parsed.ok) {
                payload.personas = parse_personas(parsed.value);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::upsert_relation(int64_t work_id, const CharacterRelation& relation) {
    const std::string body = serialize_relation(relation).dump();
    return enqueue([this, work_id, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        payload.label = "relation";

        const auto r = http_.post_json("/api/v1/works/" + std::to_string(work_id) + "/relations", body, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "upsert relation failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_p = http_.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000); r_p.ok()) {
            if (auto parsed = parse_json(r_p.body); parsed.ok) {
                payload.personas = parse_personas(parsed.value);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_relation(int64_t work_id, int64_t from_id, int64_t to_id) {
    return enqueue([this, work_id, from_id, to_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        payload.label = "relation_deleted";

        const std::string url = "/api/v1/works/" + std::to_string(work_id) +
                                "/relations?from_char_id=" + std::to_string(from_id) +
                                "&to_char_id=" + std::to_string(to_id);
        const auto r = http_.del(url, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete relation failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_p = http_.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000); r_p.ok()) {
            if (auto parsed = parse_json(r_p.body); parsed.ok) {
                payload.personas = parse_personas(parsed.value);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::create_source(const ComicSource& source) {
    const std::string body = serialize_comic_source(source).dump();
    return enqueue([this, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourcesUpdatedPayload>();
        payload.label = "created";

        const auto r = http_.post_json("/api/v1/sources", body, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "create source failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_list = http_.get("/api/v1/sources", 15000); r_list.ok()) {
            if (auto parsed = parse_json(r_list.body); parsed.ok) {
                parse_sources_response(parsed.value, payload.sources, payload.builtin_sources);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_source(int64_t source_id) {
    return enqueue([this, source_id](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourcesUpdatedPayload>();
        payload.label = "deleted";

        const auto r = http_.del("/api/v1/sources/" + std::to_string(source_id), 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete source failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (const auto r_list = http_.get("/api/v1/sources", 15000); r_list.ok()) {
            if (auto parsed = parse_json(r_list.body); parsed.ok) {
                parse_sources_response(parsed.value, payload.sources, payload.builtin_sources);
            }
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::probe_source(const JsonValue& probe_payload) {
    const std::string body = probe_payload.dump();
    return enqueue([this, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourceProbedPayload>();

        const auto r = http_.post_json("/api/v1/sources/probe", body, 45000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "probe source failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid probe response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.browse_result = parse_source_browse_result(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::export_file(std::string url_path, std::string save_to_disk_path, std::string label) {
    return enqueue([this,
                    url_path = std::move(url_path),
                    save_to_disk_path = std::move(save_to_disk_path),
                    label = std::move(label)](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<FileExportedPayload>();
        payload.label = label;
        payload.saved_path = save_to_disk_path;

        const auto r = http_.get(url_path, 120000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "export download failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        std::string write_err;
        if (!write_file_atomic(save_to_disk_path, r.body, write_err)) {
            ev.error = std::move(write_err);
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.bytes_written = r.body.size();
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::batch_export_work_pngs(int64_t work_id, std::vector<PageSummary> pages, std::string target_dir) {
    return enqueue([this, work_id, pages = std::move(pages), target_dir = std::move(target_dir)](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<BatchExportedPayload>();
        payload.target_dir = target_dir;

        std::vector<PageSummary> list = pages;
        if (list.empty() && work_id > 0) {
            const auto r_pg = http_.get("/api/v1/pages?work_id=" + std::to_string(work_id), 20000);
            if (r_pg.ok()) {
                if (auto parsed = parse_json(r_pg.body); parsed.ok) {
                    list = parse_pages_response(parsed.value);
                }
            }
        }
        if (list.empty()) {
            ev.error = "no pages available to export";
            post_event_with_id(req_id, std::move(ev));
            return;
        }

        const std::filesystem::path dir_path = utf8_to_fs_path(target_dir);
        std::error_code ec;
        std::filesystem::create_directories(dir_path, ec);
        if (ec) {
            ev.error = "failed to create export directory: " + ec.message();
            post_event_with_id(req_id, std::move(ev));
            return;
        }

        for (size_t i = 0u; i < list.size(); ++i) {
            if (stop_flag_.load(std::memory_order_acquire)) break;
            const auto& pg = list[i];
            const auto r = http_.get("/api/v1/pages/" + std::to_string(pg.id) + "/composite?download=1", 60000);
            if (!r.ok() || r.body.empty()) {
                ++payload.skipped_count;
                continue;
            }
            const std::string out_name = sanitize_export_stem(pg.filename, static_cast<int>(i) + 1);
            const std::string out_full = fs_path_to_utf8(dir_path / utf8_to_fs_path(out_name));
            std::string write_err;
            if (!write_file_atomic(out_full, r.body, write_err)) {
                ev.error = std::move(write_err);
                post_event_with_id(req_id, std::move(ev));
                return;
            }
            ++payload.exported_count;
            payload.total_bytes += r.body.size();
        }

        if (payload.exported_count == 0) {
            ev.error = "no completed composite pages were available to export";
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_setup_status() {
    return enqueue([this](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SetupStatusLoadedPayload>();
        const auto r = http_.get("/api/v1/setup/status", 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "fetch setup status failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid setup status JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.status = parse_setup_status(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::start_setup_install(std::string profile, bool install_runtime, bool download_models, std::string mirror) {
    JsonValue body_json = JsonValue::object();
    body_json.set("profile", profile.empty() ? std::string("auto") : std::move(profile));
    body_json.set("install_runtime", install_runtime);
    body_json.set("download_models", download_models);
    body_json.set("mirror", mirror.empty() ? std::string("official") : std::move(mirror));
    const std::string body = body_json.dump();

    return enqueue([this, body](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SetupStatusLoadedPayload>();
        payload.from_install_start = true;
        const auto r = http_.post_json("/api/v1/setup/install", body, 30000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "start setup install failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto parsed = parse_json(r.body); parsed.ok) {
            payload.status = parse_setup_status(parsed.value);
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::cancel_setup_install() {
    return enqueue([this](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SetupStatusLoadedPayload>();
        payload.from_install_cancel = true;
        const auto r = http_.post_json("/api/v1/setup/cancel", "{}", 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "cancel setup install failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto parsed = parse_json(r.body); parsed.ok) {
            payload.status = parse_setup_status(parsed.value);
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::check_for_updates() {
    return enqueue([this](uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<UpdateCheckedPayload>();
        const auto r = http_.get("/api/v1/update/check", 20000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "update check failed");
            payload.result.checked = true;
            payload.result.error = ev.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid update check JSON: " + parsed.error;
            payload.result.checked = true;
            payload.result.error = ev.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.result = parse_update_check(parsed.value);
        ev.ok = payload.result.error.empty();
        if (!ev.ok) ev.error = payload.result.error;
        post_event_with_id(req_id, std::move(ev));
    });
}

}
