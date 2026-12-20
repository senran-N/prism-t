#include "http_client.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <limits>
#include <random>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#endif

namespace prismt {

namespace {

constexpr int kSseResolveTimeoutMs = 5000;
constexpr int kSseConnectTimeoutMs = 5000;
constexpr int kSseSendTimeoutMs = 10000;
constexpr int kSseHeartbeatReceiveTimeoutMs = 35000;

std::string trim_ascii(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

std::string normalize_base_url(std::string url) {
    url = trim_ascii(url);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    if (url.empty()) {
        return "http://127.0.0.1:3090";
    }
    return url;
}

std::string guess_content_type(std::string_view filename) {
    const size_t dot = filename.rfind('.');
    if (dot == std::string_view::npos) return "application/octet-stream";
    std::string ext(filename.substr(dot));
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".webp") return "image/webp";
    if (ext == ".gif") return "image/gif";
    if (ext == ".avif") return "image/avif";
    if (ext == ".bmp") return "image/bmp";
    if (ext == ".cbz" || ext == ".zip") return "application/zip";
    if (ext == ".json") return "application/json";
    return "application/octet-stream";
}

std::string escape_multipart_attr(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\' || c == '\r' || c == '\n') {
            out.push_back('_');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool is_loopback_host(std::string_view host) {
    return host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "[::1]";
}

#ifdef _WIN32

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string format_win32_error(DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_FROM_HMODULE;
    HMODULE winhttp_mod = GetModuleHandleW(L"winhttp.dll");
    const DWORD len = FormatMessageW(
        flags, winhttp_mod, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::string msg;
    if (len > 0 && buf) {
        msg = trim_ascii(wide_to_utf8(std::wstring_view(buf, len)));
        LocalFree(buf);
    } else {
        msg = "WinHTTP error " + std::to_string(code);
    }
    return msg;
}

struct ParsedUrl {
    bool is_https = false;
    std::string host_utf8;
    std::wstring host;
    INTERNET_PORT port = 80;
    std::wstring path_and_query;
    bool valid = false;
};

ParsedUrl parse_full_url(const std::string& base_url, std::string_view rel_path) {
    ParsedUrl out;
    std::string full = base_url;
    if (!rel_path.empty()) {
        if (!rel_path.starts_with('/') || rel_path.starts_with("//")) return out;
        full.append(rel_path);
    }
    const std::wstring wfull = utf8_to_wide(full);
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wfull.c_str(), static_cast<DWORD>(wfull.size()), 0, &uc)) {
        return out;
    }
    out.is_https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.host = std::wstring(uc.lpszHostName, uc.dwHostNameLength);
    out.host_utf8 = wide_to_utf8(out.host);
    out.port = uc.nPort;
    out.path_and_query = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0 && uc.lpszExtraInfo) {
        out.path_and_query.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    if (out.path_and_query.empty()) {
        out.path_and_query = L"/";
    }
    out.valid = !out.host.empty();
    return out;
}

struct ScopedWinHttpHandle {
    HINTERNET h = nullptr;
    ScopedWinHttpHandle() = default;
    explicit ScopedWinHttpHandle(HINTERNET handle) noexcept : h(handle) {}
    ~ScopedWinHttpHandle() { reset(); }
    ScopedWinHttpHandle(const ScopedWinHttpHandle&) = delete;
    ScopedWinHttpHandle& operator=(const ScopedWinHttpHandle&) = delete;
    void reset(HINTERNET next = nullptr) noexcept {
        if (h) WinHttpCloseHandle(h);
        h = next;
    }
    explicit operator bool() const noexcept { return h != nullptr; }
};

std::string query_header_utf8(HINTERNET req, DWORD info_level, const wchar_t* name = WINHTTP_HEADER_NAME_BY_INDEX) {
    DWORD size = 0;
    WinHttpQueryHeaders(req, info_level, name, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return {};
    }
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(req, info_level, name, buf.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return wide_to_utf8(buf);
}

#endif

void sleep_interruptible(
    int total_ms,
    const std::atomic<bool>& stop_flag)
{
    int slept = 0;
    while (slept < total_ms &&
           !stop_flag.load(std::memory_order_acquire)) {
        const int step = std::min(50, total_ms - slept);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        slept += step;
    }
}

}

HttpClient::HttpClient(std::string base_url, std::string admin_token)
    : base_url_(normalize_base_url(std::move(base_url))),
      admin_token_(trim_ascii(admin_token)) {}

HttpClient::~HttpClient() {
    cancel_sse();
}

std::string HttpClient::base_url() const {
    std::lock_guard<std::mutex> lock(cfg_mu_);
    return base_url_;
}

std::string HttpClient::admin_token() const {
    std::lock_guard<std::mutex> lock(cfg_mu_);
    return admin_token_;
}

void HttpClient::set_timeouts_ms(int resolve_ms, int connect_ms, int send_ms, int receive_ms) {
    std::lock_guard<std::mutex> lock(cfg_mu_);
    resolve_timeout_ms_ = resolve_ms;
    connect_timeout_ms_ = connect_ms;
    send_timeout_ms_ = send_ms;
    receive_timeout_ms_ = receive_ms;
}

HttpResponse HttpClient::get(std::string_view path, int receive_timeout_ms) {
    return send_request("GET", path, {}, nullptr, 0, receive_timeout_ms);
}

HttpResponse HttpClient::download(std::string_view path, int receive_timeout_ms, const BodySink& sink) {
    return send_request("GET", path, {}, nullptr, 0, receive_timeout_ms, sink);
}

HttpResponse HttpClient::post_script(std::string_view path, const std::string& script) {
    return send_request("POST", path, "text/javascript; charset=utf-8", script.data(), script.size(), 15000);
}

HttpResponse HttpClient::post_json(std::string_view path, const std::string& json_body, int receive_timeout_ms, std::stop_token stop) {
    return send_request("POST", path, "application/json; charset=utf-8", json_body.data(), json_body.size(), receive_timeout_ms, {}, {}, stop);
}

HttpResponse HttpClient::patch_json(std::string_view path, const std::string& json_body, int receive_timeout_ms) {
    return send_request("PATCH", path, "application/json; charset=utf-8", json_body.data(), json_body.size(), receive_timeout_ms);
}

HttpResponse HttpClient::del(std::string_view path, int receive_timeout_ms) {
    return send_request("DELETE", path, {}, nullptr, 0, receive_timeout_ms);
}

HttpResponse HttpClient::post_multipart(
    std::string_view path,
    const std::vector<std::pair<std::string, std::string>>& fields,
    const std::vector<MultipartFile>& files,
    int receive_timeout_ms)
{
    std::random_device random;
    const std::string boundary = "----PrismT-" + std::to_string(random()) + "-" + std::to_string(random());
    std::string fields_body;
    for (const auto& [name, value] : fields) {
        fields_body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" +
                       escape_multipart_attr(name) + "\"\r\n\r\n" + value + "\r\n";
    }
    struct FilePart { const MultipartFile& input; std::string header; uint64_t size; };
    std::vector<FilePart> parts;
    parts.reserve(files.size());
    const auto end = "--" + boundary + "--\r\n";
    uint64_t total = fields_body.size() + end.size();
    for (const auto& input : files) {
        auto filename = input.filename;
        uint64_t size = 0;
        if (const auto* file = std::get_if<std::filesystem::path>(&input.source)) {
            if (!file->empty()) {
                const auto utf8 = file->filename().u8string();
                if (filename.empty()) filename.assign(utf8.begin(), utf8.end());
                std::error_code ec;
                size = std::filesystem::file_size(*file, ec);
                if (ec) return {.error = "Cannot read " + filename + ": " + ec.message()};
            }
        } else size = std::get<std::vector<uint8_t>>(input.source).size();
        if (filename.empty()) filename = "upload.bin";
        const auto type = input.content_type.empty() ? guess_content_type(filename) : input.content_type;
        auto header = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" +
                      escape_multipart_attr(input.field_name.empty() ? "files" : input.field_name) +
                      "\"; filename=\"" + escape_multipart_attr(filename) + "\"\r\nContent-Type: " + type + "\r\n\r\n";
        // WinHttpSendRequest takes a DWORD for a known-length body.
        total += header.size() + 2; // terminating CRLF
        if (size > UINT32_MAX || total > UINT32_MAX - size)
            return {.error = "Multipart upload exceeds the WinHTTP 4 GiB request limit"};
        total += size;
        parts.push_back({input, std::move(header), size});
    }
    const auto upload = [&](const BodySink& write, std::string& error) {
        if (!write(fields_body)) return false;
        std::array<char, 64 * 1024> buffer;
        for (const auto& part : parts) {
            if (!write(part.header)) return false;
            if (const auto* file = std::get_if<std::filesystem::path>(&part.input.source)) {
                if (!file->empty()) {
                    std::ifstream in(*file, std::ios::binary);
                    const auto name = file->filename().u8string();
                    if (!in) { error = "Cannot open file: " + std::string(name.begin(), name.end()); return false; }
                    for (uint64_t left = part.size; left > 0;) {
                        const auto n = static_cast<size_t>(std::min<uint64_t>(left, buffer.size()));
                        if (!in.read(buffer.data(), n)) {
                            error = "File changed or could not be read: " + std::string(name.begin(), name.end());
                            return false;
                        }
                        if (!write({buffer.data(), n})) return false;
                        left -= n;
                    }
                    if (in.peek() != std::char_traits<char>::eof() || in.bad()) {
                        error = "File changed while uploading: " + std::string(name.begin(), name.end());
                        return false;
                    }
                }
            } else {
                const auto& data = std::get<std::vector<uint8_t>>(part.input.source);
                if (!data.empty() && !write({reinterpret_cast<const char*>(data.data()), data.size()})) return false;
            }
            if (!write("\r\n")) return false;
        }
        return write(end);
    };
    return send_request("POST", path, "multipart/form-data; boundary=" + boundary, nullptr, total,
                        receive_timeout_ms, {}, upload);
}

HttpResponse HttpClient::send_request(
    std::string_view method,
    std::string_view path,
    std::string_view content_type,
    const void* body_data,
    uint64_t body_size,
    int receive_timeout_ms, const BodySink& sink, const BodyWriter& upload, std::stop_token stop)
{
    HttpResponse resp;
#ifndef _WIN32
    (void)method;
    (void)path;
    (void)content_type;
    (void)body_data;
    (void)body_size;
    (void)sink;
    (void)stop;
    (void)upload;
    (void)receive_timeout_ms;
    resp.error = "WinHTTP backend is only available on Windows";
    return resp;
#else
    std::string base;
    std::string token;
    int resolve_ms = 5000;
    int connect_ms = 5000;
    int send_ms = 30000;
    int default_recv_ms = 30000;
    {
        std::lock_guard<std::mutex> lock(cfg_mu_);
        base = base_url_;
        token = admin_token_;
        resolve_ms = resolve_timeout_ms_;
        connect_ms = connect_timeout_ms_;
        send_ms = send_timeout_ms_;
        default_recv_ms = receive_timeout_ms_;
    }
    const int recv_ms = receive_timeout_ms > 0 ? receive_timeout_ms : default_recv_ms;

    const ParsedUrl url = parse_full_url(base, path);
    if (!url.valid) {
        resp.error = "invalid URL: " + base + std::string(path);
        return resp;
    }

    const DWORD access_type = is_loopback_host(url.host_utf8)
                                  ? WINHTTP_ACCESS_TYPE_NO_PROXY
                                  : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    ScopedWinHttpHandle session(WinHttpOpen(
        L"PrismT-Desktop/1.0",
        access_type,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session) {
        resp.error = "WinHttpOpen failed: " + format_win32_error(GetLastError());
        return resp;
    }
    WinHttpSetTimeouts(session.h, resolve_ms, connect_ms, send_ms, recv_ms);

    ScopedWinHttpHandle conn(WinHttpConnect(session.h, url.host.c_str(), url.port, 0));
    if (!conn) {
        resp.error = "WinHttpConnect failed: " + format_win32_error(GetLastError());
        return resp;
    }

    const DWORD req_flags = url.is_https ? WINHTTP_FLAG_SECURE : 0;
    const std::wstring wmethod = utf8_to_wide(method);
    ScopedWinHttpHandle req(WinHttpOpenRequest(
        conn.h,
        wmethod.c_str(),
        url.path_and_query.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        req_flags));
    if (!req) {
        resp.error = "WinHttpOpenRequest failed: " + format_win32_error(GetLastError());
        return resp;
    }

    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects))) {
        resp.error = "Cannot disable redirects for the Studio API";
        return resp;
    }
    std::wstring headers;
    if (!content_type.empty()) {
        headers += L"Content-Type: " + utf8_to_wide(content_type) + L"\r\n";
    }
    if (!token.empty()) {
        headers += L"X-Prism-Token: " + utf8_to_wide(token) + L"\r\n";
    }
    if (!headers.empty()) {
        WinHttpAddRequestHeaders(
            req.h,
            headers.c_str(),
            static_cast<DWORD>(headers.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (body_size > UINT32_MAX || (!upload && body_size > (256u * 1024u * 1024u))) {
        resp.error = upload ? "Multipart upload exceeds the WinHTTP 4 GiB request limit" : "request body exceeds 256 MiB limit";
        return resp;
    }

    const DWORD total_len = static_cast<DWORD>(body_size);
    const BOOL sent = WinHttpSendRequest(
        req.h,
        WINHTTP_NO_ADDITIONAL_HEADERS,
        0,
        WINHTTP_NO_REQUEST_DATA,
        0,
        total_len,
        0);
    if (!sent) {
        resp.error = "WinHttpSendRequest failed: " + format_win32_error(GetLastError());
        return resp;
    }

    const auto write = [&](std::string_view bytes) {
        while (!bytes.empty()) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), 65536));
            DWORD written = 0;
            if (!WinHttpWriteData(req.h, bytes.data(), chunk, &written) || !written) {
                resp.error = "WinHttpWriteData failed: " + format_win32_error(GetLastError());
                return false;
            }
            bytes.remove_prefix(written);
        }
        return true;
    };
    if (upload) {
        if (!upload(write, resp.error)) return resp;
    } else if (body_size && !write({static_cast<const char*>(body_data), static_cast<size_t>(body_size)})) {
        return resp;
    }

    // Read-only previews can be canceled. Once the response arrives,
    // unregister the callback before reading headers or releasing the request.
    const auto handle = req.h;
    bool response_received = false;
    DWORD receive_error = ERROR_SUCCESS;
    {
        std::stop_callback cancel(stop, [&req] { req.reset(); });
        if (!stop.stop_requested()) {
            response_received = WinHttpReceiveResponse(handle, nullptr) != FALSE;
            if (!response_received) receive_error = GetLastError();
        }
    }
    if (stop.stop_requested()) {
        resp.error = "request canceled";
        return resp;
    }
    if (!response_received) {
        resp.error = "WinHttpReceiveResponse failed: " + format_win32_error(receive_error);
        return resp;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (WinHttpQueryHeaders(
            req.h,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status_code,
            &status_size,
            WINHTTP_NO_HEADER_INDEX)) {
        resp.status = static_cast<int>(status_code);
    }
    resp.content_type = query_header_utf8(req.h, WINHTTP_QUERY_CONTENT_TYPE);
    if (path.ends_with("/preview") && resp.ok())
        resp.preview_sizes = query_header_utf8(req.h, WINHTTP_QUERY_CUSTOM, L"X-Prism-Font-Sizes");

    if (sink && resp.ok()) {
        const auto count = [&](const wchar_t* name) {
            const auto value = query_header_utf8(req.h, WINHTTP_QUERY_CUSTOM, name);
            int n = -1;
            const auto [end, ec] = std::from_chars(value.data(), value.data()+value.size(), n);
            return ec == std::errc{} && end == value.data()+value.size() && n >= 0 ? n : -1;
        };
        resp.exported_pages = count(L"X-Prism-Exported-Pages");
        resp.skipped_pages = count(L"X-Prism-Skipped-Pages");
        resp.archive_entries = count(L"X-Prism-Archive-Entries");
        std::array<char, 64 * 1024> chunk;
        uint64_t received = 0;
        for (;;) {
            DWORD length = 0;
            if (!WinHttpReadData(req.h, chunk.data(), static_cast<DWORD>(chunk.size()), &length)) {
                resp.error = "download interrupted: " + format_win32_error(GetLastError());
                return resp;
            }
            if (!length) break;
            if (!sink({chunk.data(), length})) {
                resp.error = "cannot write downloaded data";
                return resp;
            }
            received += length;
        }
        const auto length = query_header_utf8(req.h, WINHTTP_QUERY_CONTENT_LENGTH);
        if (!length.empty()) {
            uint64_t expected = 0;
            const auto [end, ec] = std::from_chars(length.data(), length.data()+length.size(), expected);
            if (ec != std::errc{} || end != length.data()+length.size() || expected != received)
                resp.error = "incomplete download (Content-Length mismatch)";
        }
        return resp;
    }

    std::string out_body;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail)) {
            resp.error = "WinHttpQueryDataAvailable failed: " + format_win32_error(GetLastError());
            return resp;
        }
        if (avail == 0) break;

        const size_t old_sz = out_body.size();
        out_body.resize(old_sz + avail);
        DWORD read_bytes = 0;
        if (!WinHttpReadData(req.h, out_body.data() + old_sz, avail, &read_bytes)) {
            resp.error = "WinHttpReadData failed: " + format_win32_error(GetLastError());
            return resp;
        }
        out_body.resize(old_sz + read_bytes);
        if (read_bytes == 0) break;
    }
    resp.body = std::move(out_body);
    return resp;
#endif
}

void HttpClient::cancel_sse() {
#ifdef _WIN32
    const NativeHandle handle = active_sse_req_.exchange(0u, std::memory_order_seq_cst);
    if (handle != 0u) {
        WinHttpCloseHandle(reinterpret_cast<HINTERNET>(handle));
    }
#endif
}

void HttpClient::stream_sse(
    std::string_view path,
    const std::atomic<bool>& stop_flag,
    const std::function<void(const SseFrame&)>& on_event,
    const std::function<void(bool connected, const std::string& status_msg)>& on_state)
{
#ifndef _WIN32
    (void)path;
    (void)stop_flag;
    (void)on_event;
    if (on_state) on_state(false, "WinHTTP SSE unavailable on non-Windows platform");
#else
    int backoff_ms = 500;
    while (!stop_flag.load(std::memory_order_acquire)) {
        std::string base;
        std::string token;
        {
            std::lock_guard<std::mutex> lock(cfg_mu_);
            base = base_url_;
            token = admin_token_;
        }

        const ParsedUrl url = parse_full_url(base, path);
        if (!url.valid) {
            if (on_state) on_state(false, "invalid SSE URL");
            sleep_interruptible(backoff_ms, stop_flag);
            backoff_ms = std::min(backoff_ms * 2, 5000);
            continue;
        }

        const DWORD access_type = is_loopback_host(url.host_utf8)
                                      ? WINHTTP_ACCESS_TYPE_NO_PROXY
                                      : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
        ScopedWinHttpHandle session(WinHttpOpen(
            L"PrismT-Desktop-SSE/1.0",
            access_type,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
        if (!session) {
            if (on_state) on_state(false, "SSE session failed");
            sleep_interruptible(backoff_ms, stop_flag);
            backoff_ms = std::min(backoff_ms * 2, 5000);
            continue;
        }
        WinHttpSetTimeouts(
            session.h,
            kSseResolveTimeoutMs,
            kSseConnectTimeoutMs,
            kSseSendTimeoutMs,
            kSseHeartbeatReceiveTimeoutMs);

        ScopedWinHttpHandle conn(WinHttpConnect(session.h, url.host.c_str(), url.port, 0));
        if (!conn) {
            if (on_state) on_state(false, "SSE connect failed");
            sleep_interruptible(backoff_ms, stop_flag);
            backoff_ms = std::min(backoff_ms * 2, 5000);
            continue;
        }

        const DWORD req_flags = url.is_https ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET raw_req = WinHttpOpenRequest(
            conn.h,
            L"GET",
            url.path_and_query.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            req_flags);
        if (!raw_req) {
            if (on_state) on_state(false, "SSE request open failed");
            sleep_interruptible(backoff_ms, stop_flag);
            backoff_ms = std::min(backoff_ms * 2, 5000);
            continue;
        }

        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(raw_req, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects))) {
            WinHttpCloseHandle(raw_req);
            if (on_state) on_state(false, "Cannot disable SSE redirects");
            return;
        }
        std::wstring hdrs = L"Accept: text/event-stream\r\nCache-Control: no-cache\r\n";
        if (!token.empty()) {
            hdrs += L"X-Prism-Token: " + utf8_to_wide(token) + L"\r\n";
        }
        WinHttpAddRequestHeaders(
            raw_req,
            hdrs.c_str(),
            static_cast<DWORD>(hdrs.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

        const NativeHandle req_handle = reinterpret_cast<NativeHandle>(raw_req);
        active_sse_req_.store(req_handle, std::memory_order_seq_cst);

        auto release_req = [this, req_handle, raw_req]() {
            NativeHandle expected = req_handle;
            if (active_sse_req_.compare_exchange_strong(expected, 0u, std::memory_order_seq_cst)) {
                WinHttpCloseHandle(raw_req);
            }
        };

        if (stop_flag.load(std::memory_order_seq_cst)) {
            release_req();
            break;
        }

        bool connected = false;
        if (WinHttpSendRequest(raw_req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(raw_req, nullptr)) {
            DWORD status_code = 0;
            DWORD status_sz = sizeof(status_code);
            WinHttpQueryHeaders(
                raw_req,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &status_code,
                &status_sz,
                WINHTTP_NO_HEADER_INDEX);
            if (status_code >= 200 && status_code < 300) {
                connected = true;
                backoff_ms = 500;
                if (on_state) on_state(true, "SSE connected");

                std::string buffer;
                std::string cur_event;
                std::string cur_data;
                char chunk[4096];

                auto dispatch_if_ready = [&]() {
                    if (!cur_data.empty() || !cur_event.empty()) {
                        if (!cur_data.empty() && cur_data.back() == '\n') {
                            cur_data.pop_back();
                        }
                        if (on_event) {
                            on_event(SseFrame{cur_event.empty() ? std::string("message") : cur_event, cur_data});
                        }
                        cur_event.clear();
                        cur_data.clear();
                    }
                };

                while (!stop_flag.load(std::memory_order_acquire)) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(raw_req, &avail)) {
                        const DWORD err = GetLastError();
                        if (err == ERROR_WINHTTP_TIMEOUT && !stop_flag.load(std::memory_order_acquire)) {
                            continue;
                        }
                        break;
                    }
                    if (avail == 0) {
                        break;
                    }
                    const DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
                    DWORD read_bytes = 0;
                    const BOOL ok = WinHttpReadData(raw_req, chunk, to_read, &read_bytes);
                    if (!ok) {
                        const DWORD err = GetLastError();
                        if (err == ERROR_WINHTTP_TIMEOUT && !stop_flag.load(std::memory_order_acquire)) {
                            continue;
                        }
                        break;
                    }
                    if (read_bytes == 0) {
                        break;
                    }
                    buffer.append(chunk, read_bytes);

                    size_t pos = 0;
                    while (true) {
                        const size_t nl = buffer.find('\n', pos);
                        if (nl == std::string::npos) break;
                        std::string_view line(buffer.data() + pos, nl - pos);
                        if (!line.empty() && line.back() == '\r') {
                            line.remove_suffix(1);
                        }
                        pos = nl + 1;

                        if (line.empty()) {
                            dispatch_if_ready();
                        } else if (line.starts_with("event:")) {
                            std::string_view val = line.substr(6);
                            if (!val.empty() && val.front() == ' ') val.remove_prefix(1);
                            cur_event = std::string(val);
                        } else if (line.starts_with("data:")) {
                            std::string_view val = line.substr(5);
                            if (!val.empty() && val.front() == ' ') val.remove_prefix(1);
                            cur_data.append(val);
                            cur_data.push_back('\n');
                        }
                    }
                    if (pos > 0) {
                        buffer.erase(0, pos);
                    }
                }
            }
        }

        release_req();
        if (stop_flag.load(std::memory_order_acquire)) {
            break;
        }
        if (on_state) {
            on_state(false, connected ? "SSE disconnected; reconnecting..." : "Daemon offline; retrying SSE...");
        }
        sleep_interruptible(backoff_ms, stop_flag);
        backoff_ms = std::min(backoff_ms * 2, 5000);
    }
#endif
}

std::string executable_directory_utf8() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 4] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len > 0u && len < std::size(buf)) {
        const std::filesystem::path exe_path(std::wstring_view(buf, len));
        if (exe_path.has_parent_path()) {
            return wide_to_utf8(exe_path.parent_path().wstring());
        }
    }
#endif
    return {};
}

bool is_local_server_url(std::string_view url) noexcept {
    std::string_view s = url;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    if (const size_t pos = s.find("://"); pos != std::string_view::npos) {
        s.remove_prefix(pos + 3u);
    }
    if (const size_t slash = s.find('/'); slash != std::string_view::npos) {
        s = s.substr(0u, slash);
    }
    if (s.find_first_of("@?#\\") != std::string_view::npos) return false;
    const auto colon = s.starts_with("[::1]") ? size_t{5} : s.find(':');
    if (colon == std::string_view::npos || colon == s.size()) return is_loopback_host(s);
    if (s[colon] != ':' || !is_loopback_host(s.substr(0, colon))) return false;
    const auto port = s.substr(colon + 1);
    return !port.empty() && port.find_first_not_of("0123456789") == std::string_view::npos;
}

#ifdef _WIN32
struct WinsockInit {
    bool ok = false;
    WinsockInit() noexcept {
        WSADATA wsa = {};
        ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WinsockInit() noexcept {
        if (ok) {
            WSACleanup();
        }
    }
};

bool ensure_winsock_ready() noexcept {
    static WinsockInit s_wsa;
    return s_wsa.ok;
}

bool fast_tcp_port_open(const std::string& host_utf8, INTERNET_PORT port, int timeout_ms) noexcept {
    if (host_utf8.empty() || port == 0 || !ensure_winsock_ready()) {
        return false;
    }
    std::string host = host_utf8;
    if (host.size() >= 2u && host.front() == '[' && host.back() == ']') {
        host = host.substr(1u, host.size() - 2u);
    }
    const std::string port_str = std::to_string(port);

    addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return false;
    }

    const int capped_ms = std::clamp(timeout_ms, 20, 2000);
    bool open = false;
    for (addrinfo* p = res; p != nullptr && !open; p = p->ai_next) {
        SOCKET sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock == INVALID_SOCKET) {
            continue;
        }
        u_long non_blocking = 1u;
        if (ioctlsocket(sock, FIONBIO, &non_blocking) != 0) {
            closesocket(sock);
            continue;
        }
        const int rc = connect(sock, p->ai_addr, static_cast<int>(p->ai_addrlen));
        if (rc == 0) {
            open = true;
        } else {
            const int werr = WSAGetLastError();
            if (werr == WSAEWOULDBLOCK || werr == WSAEINPROGRESS) {
                fd_set wfds;
                fd_set efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(sock, &wfds);
                FD_SET(sock, &efds);
                timeval tv = {};
                tv.tv_sec = capped_ms / 1000;
                tv.tv_usec = (capped_ms % 1000) * 1000;
                const int sel = select(0, nullptr, &wfds, &efds, &tv);
                if (sel > 0 && FD_ISSET(sock, &wfds)) {
                    int so_err = 0;
                    int so_len = sizeof(so_err);
                    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len) == 0 && so_err == 0) {
                        open = true;
                    }
                }
            }
        }
        closesocket(sock);
    }
    freeaddrinfo(res);
    return open;
}
#endif

bool is_daemon_listening(const std::string& base_url, int timeout_ms) {
    const int t = std::clamp(timeout_ms, 50, 5000);
#ifdef _WIN32
    const ParsedUrl url = parse_full_url(base_url, "/");
    if (!url.valid) {
        return false;
    }
    const int tcp_cap = is_loopback_host(url.host_utf8) ? std::min(t, 120) : t;
    if (!fast_tcp_port_open(url.host_utf8, url.port, tcp_cap)) {
        return false;
    }
#endif
    HttpClient probe(base_url, {});
    probe.set_timeouts_ms(t, t, t, t);
    // The control plane serves its identity even while the operator is warming up.
    const HttpResponse r = probe.get("/", t);
    return r.error.empty() && r.status > 0;
}

ManagedDaemonProcess::~ManagedDaemonProcess() {
    terminate();
}

ManagedDaemonProcess::ManagedDaemonProcess(ManagedDaemonProcess&& other) noexcept
    : job_handle_(other.job_handle_), process_handle_(other.process_handle_) {
    other.job_handle_ = 0u;
    other.process_handle_ = 0u;
}

ManagedDaemonProcess& ManagedDaemonProcess::operator=(ManagedDaemonProcess&& other) noexcept {
    if (this != &other) {
        terminate();
        job_handle_ = other.job_handle_;
        process_handle_ = other.process_handle_;
        other.job_handle_ = 0u;
        other.process_handle_ = 0u;
    }
    return *this;
}

bool ManagedDaemonProcess::running() const noexcept {
#ifdef _WIN32
    if (process_handle_ == 0u) return false;
    DWORD exit_code = 0;
    if (!GetExitCodeProcess(reinterpret_cast<HANDLE>(process_handle_), &exit_code)) {
        return false;
    }
    return exit_code == STILL_ACTIVE;
#else
    return false;
#endif
}

void ManagedDaemonProcess::terminate() noexcept {
#ifdef _WIN32
    if (job_handle_ != 0u) {
        HANDLE hjob = reinterpret_cast<HANDLE>(job_handle_);
        TerminateJobObject(hjob, 0u);
        CloseHandle(hjob);
        job_handle_ = 0u;
    }
    if (process_handle_ != 0u) {
        HANDLE hproc = reinterpret_cast<HANDLE>(process_handle_);
        DWORD exit_code = 0;
        if (GetExitCodeProcess(hproc, &exit_code) && exit_code == STILL_ACTIVE) {
            TerminateProcess(hproc, 0u);
        }
        WaitForSingleObject(hproc, 1200u);
        CloseHandle(hproc);
        process_handle_ = 0u;
    }
#else
    job_handle_ = 0u;
    process_handle_ = 0u;
#endif
}

std::string discover_local_admin_token(const std::string& hint_dir) {
    if (const char* env_tok = std::getenv("PRISM_T_ADMIN_TOKEN")) {
        const std::string t = trim_ascii(env_tok);
        if (!t.empty()) return t;
    }

    std::vector<std::filesystem::path> candidates;
    const std::string exe_dir = executable_directory_utf8();
    if (!exe_dir.empty()) {
#ifdef _WIN32
        const std::filesystem::path ed(utf8_to_wide(exe_dir));
#else
        const std::filesystem::path ed(exe_dir);
#endif
        candidates.push_back(ed / "data" / "admin.key");
        candidates.push_back(ed / "admin.key");
    }
    if (!hint_dir.empty()) {
#ifdef _WIN32
        const std::filesystem::path h(utf8_to_wide(hint_dir));
#else
        const std::filesystem::path h(hint_dir);
#endif
        candidates.push_back(h / "data" / "admin.key");
        candidates.push_back(h / "admin.key");
    }
#ifdef _WIN32
    if (const wchar_t* local_app = _wgetenv(L"LOCALAPPDATA")) {
        if (local_app[0] != L'\0') {
            candidates.push_back(std::filesystem::path(local_app) / L"Prism-T" / L"admin.key");
        }
    }
#endif
    candidates.push_back(std::filesystem::path("data") / "admin.key");
    candidates.push_back(std::filesystem::path("..") / "data" / "admin.key");
    candidates.push_back(std::filesystem::path("..") / ".." / "data" / "admin.key");

    for (const auto& p : candidates) {
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) continue;
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs) continue;
        std::ostringstream oss;
        oss << ifs.rdbuf();
        const std::string tok = trim_ascii(oss.str());
        if (!tok.empty()) return tok;
    }
    return {};
}

bool launch_local_prismtd(
    const std::string& repo_root,
    const std::string& listen_addr,
    std::string* out_error,
    ManagedDaemonProcess* out_handle)
{
#ifndef _WIN32
    (void)repo_root;
    (void)listen_addr;
    (void)out_handle;
    if (out_error) *out_error = "launch_local_prismtd is only supported on Windows";
    return false;
#else
    std::vector<std::filesystem::path> exe_candidates;
    const std::string exe_dir = executable_directory_utf8();
    if (!exe_dir.empty()) {
        const std::filesystem::path ed(utf8_to_wide(exe_dir));
        exe_candidates.push_back(ed / L"prismtd.exe");
    }
    if (!repo_root.empty()) {
        const std::filesystem::path root(utf8_to_wide(repo_root));
        exe_candidates.push_back(root / L"prismtd.exe");
    }
    exe_candidates.push_back(std::filesystem::path(L"prismtd.exe"));
    exe_candidates.push_back(std::filesystem::path(L"..") / L"prismtd.exe");
    exe_candidates.push_back(std::filesystem::path(L"..") / L".." / L"prismtd.exe");

    std::filesystem::path found_exe;
    std::error_code ec;
    for (const auto& cand : exe_candidates) {
        if (std::filesystem::exists(cand, ec)) {
            found_exe = std::filesystem::absolute(cand, ec);
            break;
        }
    }
    if (found_exe.empty()) {
        if (out_error) *out_error = "prismtd.exe not found next to Prism-T.exe or in workspace";
        return false;
    }

    const std::wstring wlisten = utf8_to_wide(listen_addr.empty() ? std::string("127.0.0.1:3090") : listen_addr);
    std::wstring cmd = L"\"" + found_exe.wstring() + L"\" serve --listen " + wlisten;
    std::wstring work_dir = found_exe.parent_path().wstring();

    HANDLE hjob = nullptr;
    if (out_handle != nullptr) {
        hjob = CreateJobObjectW(nullptr, nullptr);
        if (hjob != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(hjob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
                CloseHandle(hjob);
                hjob = nullptr;
            }
        }
    }

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const DWORD create_flags = (out_handle != nullptr)
                                   ? (CREATE_NO_WINDOW | CREATE_SUSPENDED)
                                   : (CREATE_NO_WINDOW | DETACHED_PROCESS);
    const BOOL ok = CreateProcessW(
        found_exe.c_str(),
        cmd.data(),
        nullptr,
        nullptr,
        FALSE,
        create_flags,
        nullptr,
        work_dir.empty() ? nullptr : work_dir.c_str(),
        &si,
        &pi);
    if (!ok) {
        if (hjob) CloseHandle(hjob);
        if (out_error) *out_error = "CreateProcessW failed: " + format_win32_error(GetLastError());
        return false;
    }

    if (out_handle != nullptr) {
        if (hjob != nullptr && !AssignProcessToJobObject(hjob, pi.hProcess)) {
            CloseHandle(hjob);
            hjob = nullptr;
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        out_handle->terminate();
        out_handle->job_handle_ = reinterpret_cast<uintptr_t>(hjob);
        out_handle->process_handle_ = reinterpret_cast<uintptr_t>(pi.hProcess);
    } else {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return true;
#endif
}

}
