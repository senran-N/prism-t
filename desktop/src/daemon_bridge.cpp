#include "daemon_bridge.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace prismt {

namespace {

std::string extract_http_error(const HttpResponse& r, std::string_view context, std::string* error_code = nullptr) {
    if (!r.error.empty()) {
        return "[connection_error] " + std::string(context) + ": " + r.error;
    }
    if (!r.body.empty()) {
        const auto parsed = parse_json(r.body);
        if (parsed.ok && parsed.value.is_object()) {
            const std::string api_err = parsed.value.get_string("error");
            if (!api_err.empty()) {
                const std::string code = parsed.value.get_string("code");
                if (error_code) *error_code = code;
                return code.empty() ? api_err : "[" + code + "] " + api_err;
            }
        }
    }
    return std::string(context) + ": HTTP " + std::to_string(r.status);
}

std::optional<WorkPersonas> read_personas(const std::string& body) {
    const auto parsed = parse_json(body);
    const auto& value = parsed.value;
    if (!parsed.ok || !value.at("characters").is_array() || !value.at("relations").is_array() ||
        !value.at("glossary").is_array()) return std::nullopt;
    return parse_personas(value);
}

std::vector<uint8_t> string_to_bytes(const std::string& s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

std::string url_encode_path_segment(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0Fu]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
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

// Only an exclusively created sibling is ever removed if the download or commit fails.
struct ExportTemp {
    std::filesystem::path path;
    std::FILE* file = nullptr;
    ~ExportTemp() {
        if (file) std::fclose(file);
        if (!path.empty()) {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    }
};

HttpResponse download_export(HttpClient& http, const std::string& url, const std::filesystem::path& dst,
                             std::string_view signature, size_t& written, std::string& error) {
    ExportTemp tmp;
    std::error_code ec;
    const auto parent = dst.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    if (ec) { error = "Cannot create export directory: " + ec.message(); return {}; }
    static std::atomic<uint64_t> sequence{0};
#ifdef _WIN32
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = getpid();
#endif
    for (;;) {
        const auto path = parent / (".prism-export-" + std::to_string(pid) + "-" + std::to_string(sequence.fetch_add(1)) + ".tmp");
#ifdef _WIN32
        tmp.file = _wfopen(path.c_str(), L"wbx");
#else
        tmp.file = std::fopen(path.c_str(), "wbx");
#endif
        if (tmp.file) { tmp.path = path; break; }
        if (errno != EEXIST) {
            error = "Cannot create temporary file for " + fs_path_to_utf8(dst) + ": " + std::strerror(errno);
            return {};
        }
    }
    std::string prefix;
    written = 0;
    auto r = http.download(url, 120000, [&](std::string_view chunk) {
        prefix.append(chunk.substr(0, signature.size() - prefix.size()));
        if (std::fwrite(chunk.data(), 1, chunk.size(), tmp.file) != chunk.size()) {
            error = "Cannot write " + fs_path_to_utf8(dst) + ": " + std::strerror(errno);
            return false;
        }
        written += chunk.size();
        return true;
    });
    const bool closed = std::fclose(tmp.file) == 0;
    tmp.file = nullptr;
    if (!error.empty()) return r;
    if (!r.ok()) error = extract_http_error(r, "export download failed");
    else if (!closed) error = "Cannot finish writing " + fs_path_to_utf8(dst);
    else if (r.status != 200 || prefix != signature) error = "Incomplete or unexpected export format";
    else {
#ifdef _WIN32
        if (!MoveFileExW(tmp.path.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            ec = std::error_code(GetLastError(), std::system_category());
#else
        std::filesystem::rename(tmp.path, dst, ec);
#endif
        if (ec) error = "Cannot save " + fs_path_to_utf8(dst) + ": " + ec.message();
        else tmp.path.clear();
    }
    return r;
}

bool incomplete_composite(const HttpResponse& r) {
    if (r.status != 409) return false;
    const auto parsed = parse_json(r.body);
    return parsed.ok && (parsed.value.get_string("code") == "page_incomplete" ||
        parsed.value.get_string("error") == "page has no completed composite");
}

}

DaemonBridge::DaemonBridge(std::string base_url, std::string admin_token)
    : endpoint_(std::make_shared<Endpoint>(std::move(base_url), std::move(admin_token), 0)) {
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
    if (endpoint_.load()->retired) set_endpoint(base_url(), admin_token());
    stop_flag_.store(false, std::memory_order_release);

    worker_thread_ = std::thread(&DaemonBridge::worker_loop, this);
    vision_thread_ = std::thread(&DaemonBridge::vision_loop, this);
    preview_thread_ = std::thread(&DaemonBridge::preview_loop, this);
    for (auto& t : search_threads_)
        t = std::thread(&DaemonBridge::search_loop, this);
    for (auto& thread : image_threads_)
        thread = std::thread(&DaemonBridge::image_worker_loop, this);
    if (enable_sse) {
        sse_thread_ = std::thread(&DaemonBridge::sse_loop, this);
    }
}

void DaemonBridge::stop() {
    stop_flag_.store(true, std::memory_order_release);
    endpoint_.load()->retire();
    cancel_box();
    vision_cv_.notify_all();
    cancel_preview();
    preview_cv_.notify_all();
    cancel_search();
    search_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(cmd_mu_);
        cmd_queue_.clear();
    }
    cmd_cv_.notify_all();
    {
        std::lock_guard lock(image_mu_);
        image_request_.reset();
        plate_request_.reset();
        original_request_.reset();
        cover_queue_.clear();
        reader_queue_.clear();
        ++reader_epoch_;
        latest_image_request_ = 0;
    }
    image_cv_.notify_all();
    for (auto& thread : image_threads_)
        if (thread.joinable())
            thread.join();
    for (auto& t : search_threads_)
        if (t.joinable())
            t.join();

    if (vision_thread_.joinable()) vision_thread_.join();
    if (preview_thread_.joinable()) preview_thread_.join();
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
    const auto current = endpoint_.load();
    if (!current->retired && current->http.base_url() == base_url && current->http.admin_token() == admin_token)
        return;
    auto next = std::make_shared<Endpoint>(std::move(base_url), std::move(admin_token), next_req_id_.fetch_add(1u));
    cancel_box();
    cancel_preview();
    auto old = endpoint_.exchange(std::move(next));
    old->retire();
}

std::string DaemonBridge::base_url() const {
    return endpoint_.load()->http.base_url();
}

std::string DaemonBridge::admin_token() const {
    return endpoint_.load()->http.admin_token();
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
        std::fprintf(stderr, "Prism-T inbox rejected request %u (event %u, status %d)\n", req_id, kind_val, int(st));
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
            if (ptr->request_id >= endpoint_.load()->first_request) out.push_back(std::move(*ptr));
            delete ptr;
        }
    }
    return out;
}

uint32_t DaemonBridge::enqueue(CommandFn fn, std::atomic<uint32_t>* latest) {
    const uint32_t req_id = next_req_id_.fetch_add(1u, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(cmd_mu_);
        if (latest) latest->store(req_id);
        cmd_queue_.push_back(Command{req_id, endpoint_.load(), std::move(fn)});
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
            cmd.run();
        }
    }
}

void DaemonBridge::sse_loop() {
    while (!stop_flag_) {
        const auto endpoint = endpoint_.load();
        if (stop_flag_) break;
        endpoint->http.stream_sse(
            "/api/v1/events", endpoint->retired,
            [this, endpoint](const SseFrame& frame) {
                if (endpoint->retired || frame.event != "jobs") return;
                const auto parsed = parse_json(frame.data);
                if (!parsed.ok) return;
                auto feed = parse_jobs_response(parsed.value);
                if (!feed) return;
                DaemonEvent ev;
                ev.ok = true;
                ev.payload = std::move(*feed);
                post_event_with_id(endpoint->first_request, std::move(ev));
            },
            [this, endpoint](bool connected, const std::string& msg) {
                if (endpoint->retired) return;
                DaemonEvent ev;
                ev.ok = connected;
                ev.payload.emplace<SseStatusChangedPayload>(connected, msg);
                post_event_with_id(endpoint->first_request, std::move(ev));
            });
        if (!endpoint->retired) return;
    }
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
    return enqueue([this, repo = std::move(repo_root), url = std::move(server_url), probe_ms = probe_timeout_ms](HttpClient&, uint32_t req_id) {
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
    return enqueue([this](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<BootstrapLoadedPayload>();

        const auto r_health = http.get("/api/v1/health", 10000);
        if (!r_health.ok()) {
            ev.ok = false;
            ev.error = extract_http_error(r_health, "health check failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        if (auto p = parse_json(r_health.body); p.ok) {
            payload.health = parse_health(p.value);
        }

        if (const auto r_stats = http.get("/api/v1/stats", 10000); r_stats.ok()) {
            if (auto p = parse_json(r_stats.body); p.ok && p.value.is_object()) {
                payload.stats_loaded = true;
                payload.stats = parse_stats(p.value);
            }
        }
        if (const auto r_works = http.get("/api/v1/works", 15000); r_works.ok()) {
            if (auto p = parse_json(r_works.body); p.ok && (p.value.is_array() || p.value.at("works").is_array())) {
                payload.works = parse_works_response(p.value);
            }
        }
        if (const auto r_jobs = http.get("/api/v1/jobs", 10000); r_jobs.ok()) {
            const auto p = parse_json(r_jobs.body);
            if (p.ok) payload.feed = parse_jobs_response(p.value);
        }
        if (const auto r_src = http.get("/api/v1/sources", 10000); r_src.ok()) {
            if (auto p = parse_json(r_src.body); p.ok && p.value.at("sources").is_array()) {
                parse_sources_response(p.value, payload.sources.emplace());
            }
        }
        if (const auto r = http.get("/api/v1/fonts", 10000); r.ok()) {
            const auto p = parse_json(r.body);
            if (p.ok && p.value.is_array()) {
                auto& fonts = payload.fonts.emplace();
                for (const auto& f : p.value.as_array())
                    fonts.push_back({f.get_string("id"), f.get_string("name")});
            }
        }
        if (const auto r_setup = http.get("/api/v1/setup/status", 10000); r_setup.ok()) {
            if (auto p = parse_json(r_setup.body); p.ok) {
                payload.setup_status = parse_setup_status(p.value);
            }
        }

        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_jobs() {
    return enqueue([this](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobFeed>();
        const auto r = http.get("/api/v1/jobs", 10000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "fetch jobs failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        auto feed = parsed.ok ? parse_jobs_response(parsed.value) : std::nullopt;
        if (!feed) {
            ev.error = "Invalid job feed";
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload = std::move(*feed);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_pages(int64_t work_id, bool only_needs_review, bool for_reader) {
    return enqueue([this, work_id, only_needs_review, for_reader](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PagesLoadedPayload>();
        payload.work_id = work_id;
        payload.review_only = only_needs_review;
        payload.for_reader = for_reader;

        std::string path = "/api/v1/pages";
        bool has_q = false;
        if (work_id > 0) {
            path += "?work_id=" + std::to_string(work_id);
            has_q = true;
        }
        if (only_needs_review) {
            path += has_q ? "&needs_review=1" : "?needs_review=1";
        }
        const auto r = http.get(path, 20000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "fetch pages failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok || !(parsed.value.is_array() || parsed.value.at("pages").is_array())) {
            ev.error = "invalid pages JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.pages = parse_pages_response(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_page_details(int64_t page_id) {
    return enqueue([this, page_id](HttpClient& http, uint32_t req_id) {
        if (latest_detail_request_ != req_id) return;
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageDetailsLoadedPayload>();
        payload.page_id = page_id;

        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        const auto r_dom = http.get(base + "/dom", 30000);
        if (latest_detail_request_ != req_id) return;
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

        if (latest_detail_request_ != req_id) return;
        const int64_t work_id = payload.work_id;
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
        if (work_id <= 0 || latest_detail_request_ != req_id) return;
        const auto response = http.get("/api/v1/works/" + std::to_string(work_id) + "/personas", 15000);
        if (!response.ok()) return;
        if (auto p = read_personas(response.body)) {
            DaemonEvent people;
            people.ok = true;
            people.payload.emplace<WorkPersonasLoadedPayload>(work_id, std::move(*p));
            post_event_with_id(req_id, std::move(people));
        }
    }, &latest_detail_request_);
}

static std::shared_ptr<etch::DecodedImage> decode_page(const std::string& data) {
    std::shared_ptr<etch::DecodedImage> image(new etch::DecodedImage{}, [](etch::DecodedImage* p) {
        etch::free_decoded_image(p);
        delete p;
    });
    if (!etch::decode_image_memory(data.data(), data.size(), image.get())) return {};
    return image;
}

// Only the latest pending snapshot is useful. Keep one render in flight so that
// sustained typing cannot queue an unbounded number of Python renders.
void DaemonBridge::preview_loop() {
    for (;;) {
        Command job;
        {
            std::unique_lock lock(preview_mu_);
            preview_cv_.wait(lock, [this]{ return stop_flag_ || preview_job_.has_value(); });
            if (stop_flag_) return;
            job = std::move(*preview_job_);
            preview_job_.reset();
        }
        job.run();
    }
}

void DaemonBridge::cancel_preview() {
    std::lock_guard lock(preview_mu_);
    preview_stop_.request_stop();
    preview_job_.reset();
}

uint32_t DaemonBridge::preview_page(const PageDomModel& page, const std::map<size_t, TextNodeView>& edits) {
    const auto id = next_req_id_.fetch_add(1u);
    std::lock_guard lock(preview_mu_);
    if (preview_stop_.stop_requested()) preview_stop_ = {};
    preview_job_ = Command{id, endpoint_.load(), [this, snapshot = page, edits, stop = preview_stop_.get_token()]
        (HttpClient& http, uint32_t request) mutable {
        if (stop.stop_requested()) return;
        DaemonEvent ev;
        auto& result = ev.payload.emplace<PagePreviewPayload>();
        result.page_id = snapshot.summary.id;
        result.revision = snapshot.revision;
        for (const auto& [i, node] : edits) {
            if (!snapshot.apply_node_edit(i, node)) {
                ev.error = "Cannot apply draft to page";
                post_event_with_id(request, std::move(ev));
                return;
            }
        }
        auto body = JsonValue::object({{"base_revision", snapshot.revision},
                                       {"target_lang", snapshot.target_lang.empty() ? "zh-CN" : snapshot.target_lang}});
        body.set("dom", std::move(snapshot.raw_dom));
        const auto url = "/api/v1/pages/" + std::to_string(result.page_id) + "/preview";
        const auto r = http.post_json(url, body.dump(), 30000, stop);
        if (stop.stop_requested()) return;
        if (!r.ok()) {
            ev.error = extract_http_error(r, "preview failed", &ev.error_code);
        } else {
            result.pixels = decode_page(r.body);
            ev.ok = bool(result.pixels) && int(result.pixels->width) == snapshot.width && int(result.pixels->height) == snapshot.height;
            if (!ev.ok) ev.error = "Invalid preview image";
            if (!r.preview_sizes.empty()) {
                const auto sizes = parse_json(r.preview_sizes);
                if (sizes.ok && sizes.value.is_array() && sizes.value.size() == snapshot.nodes.size())
                    for (const auto& v : sizes.value.as_array()) result.font_sizes.push_back(v.as_double());
            }
        }
        post_event_with_id(request, std::move(ev));
    }};
    preview_cv_.notify_one();
    return id;
}

// Fetch a draft background without switching the view or hiding the saved image.
uint32_t DaemonBridge::prepare_draft_plate(int64_t page_id, PageImageLayer layer) {
    const auto id = next_req_id_.fetch_add(1u);
    std::lock_guard lock(image_mu_);
    auto& slot = layer == PageImageLayer::Raw ? original_request_ : plate_request_;
    slot = Command{id, endpoint_.load(), [this, page_id, layer](HttpClient& http, uint32_t request) {
        const auto r = http.get("/api/v1/pages/" + std::to_string(page_id) + (layer == PageImageLayer::Raw ? "/raw" : "/clean"));
        DaemonEvent ev;
        auto& p = ev.payload.emplace<PageImageLoadedPayload>();
        p.page_id = page_id;
        p.layer = layer;
        if (r.ok()) p.pixels = decode_page(r.body);
        ev.ok = bool(p.pixels);
        post_event_with_id(request, std::move(ev));
    }};
    image_cv_.notify_one();
    return id;
}

uint32_t DaemonBridge::fetch_page_images(int64_t page_id, std::vector<PageImageLayer> layers) {
    const uint32_t id = next_req_id_.fetch_add(1u);
    std::lock_guard lock(image_mu_);
    latest_image_request_ = id;
    image_request_ = Command{id, endpoint_.load(), [this, page_id, layers = std::move(layers)](HttpClient& http, uint32_t req_id) {
        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        for (auto layer : layers) {
            if (latest_image_request_ != req_id) return;
            const char* path = layer == PageImageLayer::Raw ? "/raw" :
                               layer == PageImageLayer::Clean ? "/clean" : "/composite";
            auto response = http.get(base + path);
            if (layer == PageImageLayer::Composite && latest_image_request_ == req_id &&
                (response.status == 0 || response.status >= 500))
                response = http.get(base + path);
            if (latest_image_request_ != req_id) return;
            DaemonEvent ev;
            auto& image = ev.payload.emplace<PageImageLoadedPayload>();
            image.page_id = page_id;
            image.layer = layer;
            image.last = layer == layers.back();
            if (!response.ok()) {
                ev.error = extract_http_error(response, path);
            } else {
                image.pixels = decode_page(response.body);
                ev.ok = bool(image.pixels);
                if (!ev.ok) ev.error = std::string("Cannot decode page image: ") + path;
                if (ev.ok && (layer == PageImageLayer::Composite || layers.size() == 1))
                    image.thumbnail_source = string_to_bytes(response.body);
            }
            if (latest_image_request_ != req_id) return;
            post_event_with_id(req_id, std::move(ev));
        }
    }};
    image_cv_.notify_one();
    return id;
}

void DaemonBridge::image_worker_loop() {
    for (;;) {
        Command request;
        {
            std::unique_lock lock(image_mu_);
            image_cv_.wait(lock, [this] {
                return stop_flag_ || image_request_ || plate_request_ || original_request_ || !reader_queue_.empty() || !cover_queue_.empty();
            });
            if (stop_flag_)
                return;
            if (image_request_) {
                request = std::move(*image_request_);
                image_request_.reset();
            } else if (plate_request_) {
                request = std::move(*plate_request_);
                plate_request_.reset();
            } else if (original_request_) {
                request = std::move(*original_request_);
                original_request_.reset();
            } else {
                auto& q = reader_queue_.empty() ? cover_queue_ : reader_queue_;
                request = std::move(q.front());
                q.pop_front();
            }
        }
        request.run();
    }
}

uint32_t DaemonBridge::fetch_settings() {
    return enqueue([this](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SettingsLoadedPayload>();
        const auto r = http.get("/api/v1/settings", 15000);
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
    return enqueue([this, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SettingsSavedPayload>();
        const auto r = http.post_json("/api/v1/settings", body, 60000);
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

uint32_t DaemonBridge::list_models(const JsonValue& draft) {
    return enqueue([this, body = draft.dump()](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& result = ev.payload.emplace<ModelsListedPayload>();
        const auto r = http.post_json("/api/v1/settings/models", body, 20000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "Cannot fetch models", &result.error_code);
        } else {
            const auto json = parse_json(r.body);
            const auto& models = json.value.at("models");
            ev.ok = json.ok && models.is_array();
            for (const auto& id : models.as_array()) {
                if (!id.is_string() || id.as_string_ref().empty()) {
                    ev.ok = false;
                    break;
                }
                result.ids.push_back(id.as_string_ref());
            }
            if (!ev.ok) ev.error = "Invalid model list";
        }
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::test_llm(const JsonValue& payload_json) {
    const std::string body = payload_json.dump();
    return enqueue([this, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<LlmTestedPayload>();
        const auto r = http.post_json("/api/v1/settings/test-llm", body, 45000);
        const auto parsed = parse_json(r.body);
        if (parsed.ok && parsed.value.is_object()) {
            payload.outcome = parse_test_llm_outcome(parsed.value);
            ev.ok = payload.outcome.ok && r.ok();
            if (!ev.ok) {
                ev.error = extract_http_error(r, "LLM test failed");
                payload.outcome.error = ev.error;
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
                    analyze_only](HttpClient& http, uint32_t req_id) {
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

        const auto r = http.post_multipart("/api/v1/jobs/translate", fields, mp_files, 180000);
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
    return enqueue([this, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobStartedPayload>();
        const auto r = http.post_json("/api/v1/jobs/source-translate", body, 60000);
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
    return enqueue([this, job_id = std::move(job_id)](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<JobCanceledPayload>();
        const auto r = http.post_json("/api/v1/jobs/" + job_id + "/cancel", "{}", 15000);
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

uint32_t DaemonBridge::save_page(const PageDomModel& page, bool review_only, bool mark_reviewed, uint32_t preceding_request) {
    JsonValue body = JsonValue::object();
    if (review_only) {
        body.set("reviewed", true);
        if (!page.revision.empty()) body.set("base_revision", page.revision);
    } else {
        body = page.build_rerender_payload(page.target_lang, mark_reviewed);
    }
    return enqueue([this,
                    page_id = page.summary.id, body = std::move(body), review_only, preceding_request](HttpClient& http, uint32_t req_id) mutable {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageRerenderedPayload>();
        payload.page_id = page_id;
        payload.review_only = review_only;
        if (preceding_request) {
            const auto it = saved_revisions_.find(page_id);
            if (it != saved_revisions_.end() && it->second.first == preceding_request)
                body.set("base_revision", it->second.second);
        }
        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        const auto r = http.post_json(base + (review_only ? "/review" : "/rerender"), body.dump(), review_only ? 15000 : 60000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, review_only ? "mark page reviewed failed" : "rerender page failed", &ev.error_code);
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid page edit response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.dom_model = PageDomModel::parse_from_page_dom_response(parsed.value);
        if (payload.dom_model.summary.id <= 0) payload.dom_model.summary.id = page_id;
        if (!payload.dom_model.revision.empty())
            saved_revisions_[page_id] = {req_id, payload.dom_model.revision};
        payload.work_id = payload.dom_model.summary.work_id;
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::retranslate_page(int64_t page_id, std::string target_lang, std::string base_revision) {
    JsonValue body_json = JsonValue::object();
    if (!base_revision.empty()) body_json.set("base_revision", std::move(base_revision));
    if (!target_lang.empty()) {
        body_json.set("target_lang", std::move(target_lang));
    }
    const std::string body = body_json.dump();
    return enqueue([this, page_id, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageRetranslatedPayload>();
        payload.page_id = page_id;

        const std::string base = "/api/v1/pages/" + std::to_string(page_id);
        const auto r = http.post_json(base + "/translate", body, 300000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "retranslate page failed", &ev.error_code);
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
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

void DaemonBridge::cancel_box() {
    std::lock_guard lock(vision_mu_);
    vision_stop_.request_stop();
    vision_request_.reset();
}

void DaemonBridge::vision_loop() {
    for (;;) {
        Command job;
        {
            std::unique_lock lock(vision_mu_);
            vision_cv_.wait(lock, [this] { return stop_flag_ || vision_request_.has_value(); });
            if (stop_flag_) return;
            job = std::move(*vision_request_);
            vision_request_.reset();
        }
        job.run();
    }
}

uint32_t DaemonBridge::translate_box(
    int64_t page_id,
    std::array<int, 4> bbox,
    std::string orientation,
    std::string target_lang, int timeout_seconds)
{
    JsonValue body_json = JsonValue::object();
    JsonValue::Array box_arr = {bbox[0], bbox[1], bbox[2], bbox[3]};
    body_json.set("bbox", JsonValue(std::move(box_arr)));
    if (!orientation.empty()) body_json.set("orientation", std::move(orientation));
    if (!target_lang.empty()) body_json.set("target_lang", std::move(target_lang));
    const std::string body = body_json.dump();

    std::lock_guard lock(vision_mu_);
    vision_stop_.request_stop();
    vision_stop_ = {};
    const auto id = next_req_id_.fetch_add(1u);
    const int timeout_ms = (std::clamp(timeout_seconds, 15, 1800) + 30) * 1000;
    vision_request_ = Command{id, endpoint_.load(), [this, page_id, bbox, body, timeout_ms,
        stop = vision_stop_.get_token()](HttpClient& http, uint32_t req_id) {
        if (stop.stop_requested()) return;
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<BoxTranslatedPayload>();
        payload.page_id = page_id;
        payload.bbox = bbox;

        const auto r = http.post_json(
            "/api/v1/pages/" + std::to_string(page_id) + "/translate-box", body, timeout_ms, stop);
        if (stop.stop_requested()) return;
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
    }};
    vision_cv_.notify_one();
    return id;
}

uint32_t DaemonBridge::refine_node(
    int64_t page_id,
    std::string node_id,
    std::string instruction,
    std::string style,
    std::string target_lang,
    int timeout_seconds)
{
    JsonValue body_json = JsonValue::object();
    if (!instruction.empty()) body_json.set("instruction", std::move(instruction));
    if (!style.empty()) body_json.set("style", std::move(style));
    if (!target_lang.empty()) body_json.set("target_lang", std::move(target_lang));
    const std::string body = body_json.dump();
    const int timeout_ms = (std::clamp(timeout_seconds, 15, 1800) + 30) * 1000;

    return enqueue([this, page_id, node_id = std::move(node_id), body, timeout_ms](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<NodeRefinedPayload>();
        payload.page_id = page_id;
        payload.node_id = node_id;

        const std::string url = "/api/v1/pages/" + std::to_string(page_id) + "/nodes/" +
                                url_encode_path_segment(node_id) + "/refine";
        const auto r = http.post_json(url, body, timeout_ms);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "refine node failed", &ev.error_code);
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid refine response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.result = parse_node_refine_result(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_node_alternatives(
    int64_t page_id,
    std::string node_id,
    int count,
    std::string target_lang,
    int timeout_seconds)
{
    JsonValue body_json = JsonValue::object();
    if (count >= 2 && count <= 5) body_json.set("count", count);
    if (!target_lang.empty()) body_json.set("target_lang", std::move(target_lang));
    const std::string body = body_json.dump();
    const int timeout_ms = (std::clamp(timeout_seconds, 15, 1800) + 30) * 1000;

    return enqueue([this, page_id, node_id = std::move(node_id), body, timeout_ms](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<NodeAlternativesPayload>();
        payload.page_id = page_id;
        payload.node_id = node_id;

        const std::string url = "/api/v1/pages/" + std::to_string(page_id) + "/nodes/" +
                                url_encode_path_segment(node_id) + "/alternatives";
        const auto r = http.post_json(url, body, timeout_ms);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "alternatives failed", &ev.error_code);
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok) {
            ev.error = "invalid alternatives response JSON: " + parsed.error;
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.result = parse_node_alternatives_result(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_page(int64_t page_id) {
    return enqueue([this, page_id](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PageDeletedPayload>();
        payload.page_id = page_id;

        const auto r = http.del("/api/v1/pages/" + std::to_string(page_id), 15000);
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

    return enqueue([this, work_id, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<WorkRenamedPayload>();
        payload.work_id = work_id;

        const auto r = http.patch_json("/api/v1/works/" + std::to_string(work_id), body, 15000);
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
    return enqueue([this, work_id](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<WorkDeletedPayload>();
        payload.work_id = work_id;

        const auto r = http.del("/api/v1/works/" + std::to_string(work_id), 20000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete work failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::change_personas(int64_t work_id, std::string resource, std::optional<std::string> body) {
    return enqueue([this, work_id, resource = std::move(resource), body = std::move(body)](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PersonasUpdatedPayload>();
        payload.work_id = work_id;
        const auto root = "/api/v1/works/" + std::to_string(work_id);
        const auto r = body ? http.post_json(root + resource, *body, 15000) : http.del(root + resource, 15000);
        ev.ok = r.ok();
        if (ev.ok) {
            const auto refresh = http.get(root + "/personas", 15000);
            if (refresh.ok()) payload.personas = read_personas(refresh.body);
        } else {
            ev.error = extract_http_error(r, "Save work details");
        }
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::upsert_glossary(int64_t work_id, const GlossaryTerm& term) {
    return change_personas(work_id, "/glossary", serialize_glossary_term(term).dump());
}

uint32_t DaemonBridge::delete_glossary(int64_t work_id, int64_t term_id) {
    return change_personas(work_id, "/glossary/" + std::to_string(term_id));
}

uint32_t DaemonBridge::upsert_character(int64_t work_id, const Character& character) {
    return change_personas(work_id, "/characters", serialize_character(character).dump());
}

uint32_t DaemonBridge::delete_character(int64_t work_id, int64_t char_id) {
    return change_personas(work_id, "/characters/" + std::to_string(char_id));
}

uint32_t DaemonBridge::upsert_relation(int64_t work_id, const CharacterRelation& relation) {
    return change_personas(work_id, "/relations", serialize_relation(relation).dump());
}

uint32_t DaemonBridge::delete_relation(int64_t work_id, int64_t from_id, int64_t to_id) {
    return change_personas(work_id, "/relations?from_char_id=" + std::to_string(from_id) +
                                   "&to_char_id=" + std::to_string(to_id));
}

uint32_t DaemonBridge::import_font(std::string path) {
    return enqueue([this, path = std::move(path)](HttpClient& http, uint32_t id) {
        DaemonEvent ev;
        auto& font = ev.payload.emplace<FontImportedPayload>().font;
        MultipartFile file{"font", "font.bin", "application/octet-stream", utf8_to_fs_path(path)};
        const auto res = http.post_multipart("/api/v1/fonts", {}, {file});
        const auto parsed = parse_json(res.body);
        font = {parsed.value.get_string("id"), parsed.value.get_string("name")};
        ev.ok = res.ok() && font.id.size() == 64 && !font.name.empty();
        if (!ev.ok)
            ev.error = extract_http_error(res, "font import");
        post_event_with_id(id, std::move(ev));
    });
}

uint32_t DaemonBridge::inspect_plugin(std::string path) {
    return enqueue([this, path = std::move(path)](HttpClient& http, uint32_t id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<PluginPermissionsPayload>();
        std::vector<uint8_t> data;
        if (!read_preview_image_bytes(utf8_to_fs_path(path), data, 256u << 10)) {
            ev.error = "Cannot read JS file (256 KiB max)";
        } else {
            payload.script.assign(data.begin(), data.end());
            auto res = http.post_script("/api/v1/sources/plugins?inspect=1", payload.script);
            const auto info = parse_json(res.body).value;
            payload.name = info.get_string("name");
            for (const auto& origin : info.at("origins").as_array())
                payload.origins.push_back(origin.as_string());
            ev.ok = res.ok() && !payload.name.empty() && !payload.origins.empty();
            if (!ev.ok)
                ev.error = extract_http_error(res, "JS plugin");
        }
        post_event_with_id(id, std::move(ev));
    });
}

uint32_t DaemonBridge::install_plugin(std::string script) {
    return enqueue([this, script = std::move(script)](HttpClient& http, uint32_t id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourcesUpdatedPayload>();
        auto res = http.post_script("/api/v1/sources/plugins", script);
        const auto parsed = parse_json(res.body);
        if (res.ok() && parsed.value.get_int64("id") > 0) {
            payload.created = parse_comic_source(parsed.value);
            ev.ok = true;
        } else
            ev.error = extract_http_error(res, "JS plugin");
        post_event_with_id(id, std::move(ev));
    });
}

uint32_t DaemonBridge::open_book(std::vector<std::string> files, int64_t source, std::string url, std::string title,
                                 std::string chapter, std::string profile) {
    return enqueue([this, files = std::move(files), source, url = std::move(url), title = std::move(title),
                    chapter = std::move(chapter), profile = std::move(profile)](HttpClient& http, uint32_t id) {
        DaemonEvent ev;
        auto& book = ev.payload.emplace<ReaderBookPayload>();
        HttpResponse res;
        if (files.empty()) {
            auto input = JsonValue::object({{"source_id", source}, {"archive_url", url}});
            res = http.post_json("/api/v1/reader/books", input.dump());
        } else {
            std::vector<MultipartFile> parts;
            for (const auto& f : files)
                parts.push_back({"files", {}, "application/octet-stream", utf8_to_fs_path(f)});
            res = http.post_multipart("/api/v1/reader/books", {}, parts);
        }
        auto data = parse_json(res.body).value;
        book = {data.get_string("id"), data.get_string("digest"), title, chapter, profile, data.get_int("count"),
                files.empty()};
        ev.ok = res.ok() && !book.id.empty() &&
                book.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ234567") == std::string::npos &&
                book.count > 0 && book.count <= 10000;
        if (!ev.ok)
            ev.error = extract_http_error(res, "Open book");
        post_event_with_id(id, std::move(ev));
    });
}

void DaemonBridge::release_book(std::string id) {
    enqueue([id = std::move(id)](HttpClient& http, uint32_t) { http.del("/api/v1/reader/books/" + id); });
}

void DaemonBridge::cancel_reader_requests() {
    std::lock_guard lock(image_mu_);
    reader_queue_.clear();
    ++reader_epoch_;
}

// The reader endpoints always return PNG. Decode into an owned surface on
// the worker: a complete webtoon can exceed Etch's single-image dimension cap.
static std::shared_ptr<SDL_Surface> decode_reader_png(const std::string& data) {
    if (data.size() < 24 || std::memcmp(data.data(), "\x89PNG\r\n\x1a\n", 8) != 0 ||
        data.compare(12, 4, "IHDR") != 0)
        return {};
    const auto dimension = [&](size_t offset) {
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i)
            v = (v << 8) | static_cast<uint8_t>(data[offset + i]);
        return v;
    };
    const auto width = dimension(16), height = dimension(20);
    if (!width || !height || width > (64u << 20) / height)
        return {};
    auto* stream = SDL_IOFromConstMem(data.data(), data.size());
    if (!stream)
        return {};
    std::shared_ptr<SDL_Surface> surface(SDL_LoadPNG_IO(stream, true), SDL_DestroySurface);
    if (!surface || surface->w != int(width) || surface->h != int(height))
        return {};
    if (surface->format != SDL_PIXELFORMAT_RGBA32)
        surface.reset(SDL_ConvertSurface(surface.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    return surface;
}

uint32_t DaemonBridge::reader_image(int64_t page_id, bool raw, int64_t source_id, const SourcePageAsset& asset,
                                    std::string book) {
    const auto id = next_req_id_.fetch_add(1u);
    std::lock_guard lock(image_mu_);
    reader_queue_.push_back(
        Command{id, endpoint_.load(), [this, page_id, raw, source_id, asset, book = std::move(book),
                     epoch = reader_epoch_.load()](HttpClient& http, uint32_t req_id) {
                    if (epoch != reader_epoch_)
                        return;
                    HttpResponse res;
                    if (!book.empty()) {
                        res = http.get("/api/v1/reader/books/" + book + "/" + std::to_string(asset.index));
                    } else if (page_id > 0) {
                        res = http.get("/api/v1/pages/" + std::to_string(page_id) + (raw ? "/raw" : "/composite"));
                    } else {
                        auto request = JsonValue::object();
                        request.set("source_id", source_id);
                        request.set("page", serialize_source_page(asset));
                        res = http.post_json("/api/v1/sources/read", request.dump(), 30000);
                    }
                    if (epoch != reader_epoch_)
                        return;
                    DaemonEvent ev;
                    auto& image = ev.payload.emplace<ReaderImagePayload>();
                    if (!res.ok())
                        ev.error = extract_http_error(res, "Read page");
                    else {
                        image.pixels = decode_reader_png(res.body);
                        ev.ok = bool(image.pixels);
                        if (!ev.ok)
                            ev.error = "Cannot decode page image";
                    }
                    if (epoch == reader_epoch_)
                        post_event_with_id(req_id, std::move(ev));
                }});
    image_cv_.notify_one();
    return id;
}

uint32_t DaemonBridge::create_source(const ComicSource& source) {
    const std::string body = serialize_comic_source(source).dump();
    return enqueue([this, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourcesUpdatedPayload>();

        const auto r = http.post_json("/api/v1/sources", body, 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "create source failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        const auto parsed = parse_json(r.body);
        if (!parsed.ok || parsed.value.get_int64("id", 0) <= 0) {
            ev.error = "Source registration returned no source ID";
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.created = parse_comic_source(parsed.value);
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::delete_source(int64_t source_id) {
    return enqueue([this, source_id](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourcesUpdatedPayload>();

        const auto r = http.del("/api/v1/sources/" + std::to_string(source_id), 15000);
        if (!r.ok()) {
            ev.error = extract_http_error(r, "delete source failed");
            post_event_with_id(req_id, std::move(ev));
            return;
        }
        payload.deleted_id = source_id;
        ev.ok = true;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::preview_source_page(int64_t source_id, const SourcePageAsset& page) {
    auto request = JsonValue::object();
    request.set("source_id", source_id);
    request.set("page", serialize_source_page(page));
    return enqueue([this, body = request.dump()](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SourcePreviewPayload>();
        const auto response = http.post_json("/api/v1/sources/preview", body, 45000);
        if (response.ok()) {
            payload.png = string_to_bytes(response.body);
            ev.ok = true;
        } else {
            ev.error = extract_http_error(response, "page preview failed");
        }
        post_event_with_id(req_id, std::move(ev));
    });
}

// Search and cover requests must never occupy the editor command queue. Keep
// separate workers for search so image decoding cannot delay a new query.
void DaemonBridge::search_loop() {
    for (;;) {
        Command job;
        {
            std::unique_lock lock(search_mu_);
            search_cv_.wait(lock, [this] { return stop_flag_ || !search_queue_.empty(); });
            if (stop_flag_)
                return;
            job = std::move(search_queue_.front());
            search_queue_.pop_front();
        }
        job.run();
    }
}

void DaemonBridge::cancel_search() {
    std::lock_guard lock(search_mu_);
    ++search_epoch_;
    search_queue_.clear();
}

uint32_t DaemonBridge::search_source(const JsonValue& input) {
    const auto id = next_req_id_.fetch_add(1u);
    std::lock_guard lock(search_mu_);
    search_queue_.push_back({id, endpoint_.load(), [this, epoch = search_epoch_.load(), body = input.dump()](HttpClient& http, uint32_t req_id) {
                                 if (epoch != search_epoch_)
                                     return;
                                 probe_request(http, req_id, body, true, epoch);
                             }});
    search_cv_.notify_one();
    return id;
}

uint32_t DaemonBridge::load_cover(std::string key, int64_t page_id, int64_t source_id, std::string url) {
    std::lock_guard lock(image_mu_);
    if (cover_queue_.size() >= 12)
        return 0;
    const auto id = next_req_id_.fetch_add(1u);
    cover_queue_.push_back(
        {id, endpoint_.load(), [this, key = std::move(key), page_id, source_id, url = std::move(url)](HttpClient& http, uint32_t req_id) {
             HttpResponse response;
             if (page_id > 0)
                 response = http.get("/api/v1/pages/" + std::to_string(page_id) + "/thumbnail", 8000);
             else {
                 auto request =
                     JsonValue::object({{"source_id", source_id}, {"page", JsonValue::object({{"url", url}})}});
                 response = http.post_json("/api/v1/sources/preview", request.dump(), 8000);
             }
             DaemonEvent ev;
             auto& payload = ev.payload.emplace<SourcePreviewPayload>();
             payload.cover_key = key;
             ev.ok = response.ok();
             if (ev.ok)
                 payload.png = string_to_bytes(response.body);
             post_event_with_id(req_id, std::move(ev));
         }});
    image_cv_.notify_one();
    return id;
}

uint32_t DaemonBridge::probe_source(const JsonValue& input) {
    return enqueue([this, body = input.dump()](HttpClient& http, uint32_t id) { probe_request(http, id, body, false, 0); });
}

void DaemonBridge::probe_request(HttpClient& http, uint32_t id, const std::string& body, bool search, uint32_t epoch) {
    DaemonEvent ev;
    auto& payload = ev.payload.emplace<SourceProbedPayload>();
    payload.search = search;
    auto response = http.post_json("/api/v1/sources/probe", body, search ? 26000 : 45000);
    if (search && epoch != search_epoch_)
        return;
    if (!response.ok())
        ev.error = extract_http_error(response, "probe source failed");
    else {
        const auto parsed = parse_json(response.body);
        if (!parsed.ok || !parsed.value.is_object())
            ev.error = "Invalid source response";
        else {
            payload.browse_result = parse_source_browse_result(parsed.value);
            ev.ok = payload.browse_result.kind != SourceBrowseKind::Unknown;
            if (!ev.ok)
                ev.error = "Unsupported source response";
        }
    }
    post_event_with_id(id, std::move(ev));
}

uint32_t DaemonBridge::export_file(std::string url_path, std::string save_to_disk_path, std::string label) {
    return enqueue([this,
                    url_path = std::move(url_path),
                    save_to_disk_path = std::move(save_to_disk_path),
                    label = std::move(label)](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<FileExportedPayload>();
        payload.label = label;
        payload.saved_path = save_to_disk_path;

        const std::string_view signature = label == "PNG" ? std::string_view("\x89PNG\r\n\x1a\n", 8) :
                                           label == "PSD" ? std::string_view("8BPS\0\1", 6) : std::string_view("PK\3\4", 4);
        const auto r = download_export(http, url_path, utf8_to_fs_path(save_to_disk_path), signature,
                                       payload.bytes_written, ev.error);
        payload.skipped_pages = r.skipped_pages;
        payload.exported_pages = r.exported_pages;
        payload.archive_entries = r.archive_entries;
        ev.ok = ev.error.empty();
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::batch_export_work_pngs(int64_t work_id, std::string target_dir) {
    return enqueue([this, work_id, target_dir = std::move(target_dir)](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<BatchExportedPayload>();
        payload.target_dir = target_dir;
        const auto catalog = http.get("/api/v1/pages?work_id=" + std::to_string(work_id), 20000);
        if (!catalog.ok()) {
            ev.error = extract_http_error(catalog, "fetch work pages failed");
            return post_event_with_id(req_id, std::move(ev));
        }
        const auto parsed = parse_json(catalog.body);
        if (!parsed.ok || !parsed.value.at("pages").is_array()) {
            ev.error = "Invalid work page list";
            return post_event_with_id(req_id, std::move(ev));
        }
        const auto list = parse_pages_response(parsed.value);
        if (list.empty()) ev.error = "No pages in this work";
        else if (std::any_of(list.begin(), list.end(), [work_id](const PageSummary& page) {
            return page.id <= 0 || page.work_id != work_id;
        })) ev.error = "Page list does not match the selected work";
        if (!ev.error.empty()) return post_event_with_id(req_id, std::move(ev));

        const auto dir = utf8_to_fs_path(target_dir);
        for (size_t i = 0; i < list.size(); ++i) {
            if (stop_flag_) { ev.error = "Export interrupted"; break; }
            const auto& page = list[i];
            const auto name = sanitize_export_stem(page.filename, static_cast<int>(i) + 1);
            const auto url = "/api/v1/pages/" + std::to_string(page.id) + "/composite?download=1";
            size_t written = 0;
            std::string issue;
            const auto r = download_export(http, url, dir / utf8_to_fs_path(name), std::string_view("\x89PNG\r\n\x1a\n", 8), written, issue);
            if (incomplete_composite(r)) {
                ++payload.skipped_count;
            } else if (!issue.empty()) {
                ++payload.failed_count;
                if (ev.error.empty()) ev.error = page.filename + ": " + issue;
            } else {
                ++payload.exported_count;
                payload.total_bytes += written;
            }
        }
        ev.ok = ev.error.empty() && payload.exported_count > 0;
        post_event_with_id(req_id, std::move(ev));
    });
}

uint32_t DaemonBridge::fetch_setup_status() {
    return enqueue([this](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SetupStatusLoadedPayload>();
        const auto r = http.get("/api/v1/setup/status", 15000);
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

    return enqueue([this, body](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SetupStatusLoadedPayload>();
        payload.from_install_start = true;
        const auto r = http.post_json("/api/v1/setup/install", body, 30000);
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
    return enqueue([this](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<SetupStatusLoadedPayload>();
        payload.from_install_cancel = true;
        const auto r = http.post_json("/api/v1/setup/cancel", "{}", 15000);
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
    return enqueue([this](HttpClient& http, uint32_t req_id) {
        DaemonEvent ev;
        auto& payload = ev.payload.emplace<UpdateCheckedPayload>();
        const auto r = http.get("/api/v1/update/check", 20000);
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
