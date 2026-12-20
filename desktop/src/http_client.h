#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace prismt {

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string content_type;
    std::string preview_sizes;
    std::string error;
    int exported_pages = -1;
    int skipped_pages = -1;
    int archive_entries = -1;

    bool ok() const noexcept { return error.empty() && status >= 200 && status < 300; }
};

struct MultipartFile {
    std::string field_name = "files";
    std::string filename;
    std::string content_type;
    std::variant<std::filesystem::path, std::vector<uint8_t>> source;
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

    std::string base_url() const;

    std::string admin_token() const;

    void set_timeouts_ms(int resolve_ms, int connect_ms, int send_ms, int receive_ms);

    HttpResponse get(std::string_view path, int receive_timeout_ms = 30000);
    // Streams successful responses to the sink and retains error bodies for diagnostics.
    using BodySink = std::function<bool(std::string_view)>;
    HttpResponse download(std::string_view path, int receive_timeout_ms, const BodySink& sink);
    HttpResponse post_script(std::string_view path, const std::string& script);
    HttpResponse post_json(std::string_view path, const std::string& json_body, int receive_timeout_ms = 120000, std::stop_token stop = {});
    HttpResponse patch_json(std::string_view path, const std::string& json_body, int receive_timeout_ms = 30000);
    HttpResponse del(std::string_view path, int receive_timeout_ms = 30000);
    HttpResponse post_multipart(
        std::string_view path,
        const std::vector<std::pair<std::string, std::string>>& fields,
        const std::vector<MultipartFile>& files,
        int receive_timeout_ms = 180000);

    void stream_sse(
        std::string_view path,
        const std::atomic<bool>& stop_flag,
        const std::function<void(const SseFrame&)>& on_event,
        const std::function<void(bool connected, const std::string& status_msg)>& on_state = {});

    void cancel_sse();

private:
    using NativeHandle = uintptr_t;
    using BodyWriter = std::function<bool(const BodySink&, std::string&)>;
    HttpResponse send_request(
        std::string_view method,
        std::string_view path,
        std::string_view content_type,
        const void* body_data,
        uint64_t body_size,
        int receive_timeout_ms, const BodySink& sink = {}, const BodyWriter& upload = {}, std::stop_token stop = {});

    mutable std::mutex cfg_mu_;
    const std::string base_url_;
    const std::string admin_token_;
    int resolve_timeout_ms_ = 5000;
    int connect_timeout_ms_ = 5000;
    int send_timeout_ms_ = 30000;
    int receive_timeout_ms_ = 30000;

    std::atomic<NativeHandle> active_sse_req_{0u};
};

class ManagedDaemonProcess {
public:
    ManagedDaemonProcess() = default;
    ~ManagedDaemonProcess();

    ManagedDaemonProcess(const ManagedDaemonProcess&) = delete;
    ManagedDaemonProcess& operator=(const ManagedDaemonProcess&) = delete;
    ManagedDaemonProcess(ManagedDaemonProcess&& other) noexcept;
    ManagedDaemonProcess& operator=(ManagedDaemonProcess&& other) noexcept;

    bool running() const noexcept;
    void terminate() noexcept;

private:
    friend bool launch_local_prismtd(
        const std::string& repo_root,
        const std::string& listen_addr,
        std::string* out_error,
        ManagedDaemonProcess* out_handle);

    uintptr_t job_handle_ = 0u;
    uintptr_t process_handle_ = 0u;
};

std::string executable_directory_utf8();
bool is_local_server_url(std::string_view url) noexcept;
bool is_daemon_listening(const std::string& base_url, int timeout_ms = 350);

std::string discover_local_admin_token(const std::string& hint_dir = {});

bool launch_local_prismtd(
    const std::string& repo_root,
    const std::string& listen_addr = "127.0.0.1:3090",
    std::string* out_error = nullptr,
    ManagedDaemonProcess* out_handle = nullptr);

}
