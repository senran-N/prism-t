#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace prismt {

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string content_type;
    std::string error;

    bool ok() const noexcept { return error.empty() && status >= 200 && status < 300; }
};

struct MultipartFile {
    std::string field_name = "files";
    std::string filename;
    std::string content_type;
    std::string file_path;        // Optional disk path; read when `bytes` is empty.
    std::vector<uint8_t> bytes;   // Optional in-memory content.
};

struct SseFrame {
    std::string event;
    std::string data;
};

class HttpClient {
public:
    explicit HttpClient(std::string base_url = "http://127.0.0.1:3090", std::string admin_token = {});
    ~HttpClient();

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

    void set_base_url(std::string base_url);
    std::string base_url() const;

    void set_admin_token(std::string token);
    std::string admin_token() const;

    void set_timeouts_ms(int resolve_ms, int connect_ms, int send_ms, int receive_ms);

    HttpResponse get(std::string_view path, int receive_timeout_ms = 30000);
    HttpResponse post_json(std::string_view path, const std::string& json_body, int receive_timeout_ms = 120000);
    HttpResponse patch_json(std::string_view path, const std::string& json_body, int receive_timeout_ms = 30000);
    HttpResponse del(std::string_view path, int receive_timeout_ms = 30000);
    HttpResponse post_multipart(
        std::string_view path,
        const std::vector<std::pair<std::string, std::string>>& fields,
        const std::vector<MultipartFile>& files,
        int receive_timeout_ms = 180000);

    // Long-lived SSE consumer with exponential reconnect backoff. Returns once stop_flag becomes true.
    void stream_sse(
        std::string_view path,
        const std::atomic<bool>& stop_flag,
        const std::function<void(const SseFrame&)>& on_event,
        const std::function<void(bool connected, const std::string& status_msg)>& on_state = {});

    // Aborts any in-flight SSE read immediately so stream_sse() exits promptly during shutdown.
    void cancel_sse();

private:
    HttpResponse send_request(
        std::string_view method,
        std::string_view path,
        std::string_view content_type,
        const void* body_data,
        size_t body_size,
        int receive_timeout_ms);

    mutable std::mutex cfg_mu_;
    std::string base_url_;
    std::string admin_token_;
    int resolve_timeout_ms_ = 5000;
    int connect_timeout_ms_ = 5000;
    int send_timeout_ms_ = 30000;
    int receive_timeout_ms_ = 30000;

    std::mutex sse_mu_;
    void* active_sse_req_ = nullptr; // HINTERNET on Win32
};

// Discovers the local prismtd admin token from PRISM_T_ADMIN_TOKEN or data/admin.key.
std::string discover_local_admin_token(const std::string& hint_dir = {});

// Launches local `prismtd.exe serve --listen <listen_addr>` detached via CreateProcessW.
bool launch_local_prismtd(
    const std::string& repo_root,
    const std::string& listen_addr = "127.0.0.1:3090",
    std::string* out_error = nullptr);

} // namespace prismt
