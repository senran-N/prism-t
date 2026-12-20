#include "app_icon_data.h"
#include "http_client.h"
#include "studio_app.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

static_assert(ETCH_VERSION_MAJOR == 0 && ETCH_VERSION_MINOR == 3 && ETCH_VERSION_PATCH == 1 &&
              ETCH_ABI_VERSION == 3, "Prism-T requires Etch 0.3.1 (ABI 3)");
static_assert(INLAY_VERSION_MAJOR == 0 && INLAY_VERSION_MINOR == 3 && INLAY_VERSION_PATCH == 1 &&
              INLAY_ABI_VERSION == 2, "Prism-T requires Inlay 0.3.1 (ABI 2)");

#ifdef _WIN32
void attach_parent_console_if_needed() noexcept {
    auto handle_is_valid = [](DWORD std_id) noexcept -> bool {
        HANDLE h = GetStdHandle(std_id);
        return h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
    };
    const bool has_stdout = handle_is_valid(STD_OUTPUT_HANDLE);
    const bool has_stderr = handle_is_valid(STD_ERROR_HANDLE);
    if (has_stdout && has_stderr) return;

    if (GetConsoleWindow() == nullptr && !AttachConsole(ATTACH_PARENT_PROCESS)) {
        return;
    }
    SetConsoleOutputCP(CP_UTF8);
    FILE* fp = nullptr;
    if (!has_stdout) {
        freopen_s(&fp, "CONOUT$", "w", stdout);
    }
    if (!has_stderr) {
        freopen_s(&fp, "CONOUT$", "w", stderr);
    }
}
#else
void attach_parent_console_if_needed() noexcept {}
#endif

void print_usage() {
    std::printf(
        "Prism-T v" PRISMT_APP_VERSION " — Manga Localization Studio\n"
        "Usage: Prism-T [options]\n"
        "  --server <url>        Local service URL (default: http://127.0.0.1:3090)\n"
        "  --token <tok>         Admin token override (default: PRISM_T_ADMIN_TOKEN or admin.key)\n"
        "  --demo                Launch with interactive synthetic optical demo workspace\n"
        "  --search <title>      Open reading page and search selected sources\n"
        "  --page <name>         read | translate\n"
        "  --reader              Open directly in the reader\n"
        "  --headless <png>      Render headless PNG screenshot and exit\n"
        "  --width <px>          Viewport width (default: 1440)\n"
        "  --height <px>         Viewport height (default: 900)\n"
        "  --lang <zh|en>        UI language: zh | en (default: zh)\n"
        "  --dark / --light      Initial theme (default: --light Sakuga Paper)\n"
        "  --view <mode>         Stage view mode: final | raw | clean | split | diff\n"
        "  --tab <name>          Right inspector tab: bubble | narrative | quality\n"
        "  --left-tab <name>     Left dock tab: works | pages | sources\n"
        "  --modal <name>        Open modal on launch: about | settings | import\n"
        "  --settings-tab <name> Initial settings tab: model | performance | general | network\n"
        "  --palette             Open Command Palette on launch\n"
        "  --jobs                Open Jobs & Activity drawer on launch\n"
        "  --burst               Trigger CommitImpact burst (ideal for --headless)\n"
        "  --autostart           Auto-launch local prismtd.exe (default in windowed mode)\n"
        "  --no-autostart        Do not auto-launch local prismtd.exe\n"
        "  --renderer <driver>   Force SDL3 GPU driver: vulkan | direct3d12 | metal\n"
        "  -h, --help            Print this help message\n");
}

std::string detect_repo_root(const char* argv0) {
    std::error_code ec;
    std::filesystem::path start = std::filesystem::current_path(ec);
    const std::string exe_dir = prismt::executable_directory_utf8();
    if (!exe_dir.empty()) {
#ifdef _WIN32
        const int wn = MultiByteToWideChar(CP_UTF8, 0, exe_dir.data(), static_cast<int>(exe_dir.size()), nullptr, 0);
        if (wn > 0) {
            std::wstring w(static_cast<size_t>(wn), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, exe_dir.data(), static_cast<int>(exe_dir.size()), w.data(), wn);
            start = std::filesystem::path(std::move(w));
        }
#else
        start = std::filesystem::path(exe_dir);
#endif
    } else if (argv0 && argv0[0] != '\0') {
        std::filesystem::path exe_p(argv0);
        if (exe_p.is_relative()) exe_p = std::filesystem::absolute(exe_p, ec);
        if (exe_p.has_parent_path()) start = exe_p.parent_path();
    }
    std::filesystem::path cur = start;
    for (int depth = 0; depth < 6; ++depth) {
        if (std::filesystem::exists(cur / "prismtd.exe", ec) ||
            std::filesystem::exists(cur / "go.mod", ec)) {
#ifdef _WIN32
            const std::wstring w = cur.wstring();
            const int un = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            if (un > 0) {
                std::string out(static_cast<size_t>(un), '\0');
                WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), un, nullptr, nullptr);
                return out;
            }
#endif
            return cur.string();
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
    return exe_dir.empty() ? std::filesystem::current_path(ec).string() : exe_dir;
}

bool parse_args(int argc, char** argv, prismt::LaunchOptions& opts, bool& out_show_help) {
    out_show_help = false;
    opts.repo_root = detect_repo_root(argc > 0 ? argv[0] : nullptr);
    bool autostart_explicit = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto next_val = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Missing value for %s\n", flag);
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            out_show_help = true;
            return true;
        } else if (arg == "--server") {
            const char* v = next_val("--server");
            if (!v) return false;
            opts.server_url = v;
        } else if (arg == "--token") {
            const char* v = next_val("--token");
            if (!v) return false;
            opts.admin_token = v;
        } else if (arg == "--search") {
            const char* v = next_val("--search");
            if (!v || !*v)
                return false;
            opts.initial_query = v;
            opts.initial_page = prismt::StudioPage::Read;
            opts.initial_reading_tab = prismt::ReadingTab::Search;
        } else if (arg == "--page") {
            const char* v = next_val("--page");
            if (!v)
                return false;
            if (std::string_view(v) == "read")
                opts.initial_page = prismt::StudioPage::Read;
            else if (std::string_view(v) == "translate")
                opts.initial_page = prismt::StudioPage::Translate;
            else
                return false;
        } else if (arg == "--reader") {
            opts.open_reader = true;
        } else if (arg == "--demo") {
            opts.demo_mode = true;
        } else if (arg == "--headless") {
            const char* v = next_val("--headless");
            if (!v) return false;
            opts.headless_png = v;
        } else if (arg == "--width") {
            const char* v = next_val("--width");
            if (!v) return false;
            opts.width = static_cast<uint32_t>(std::clamp(std::atoi(v), 640, 4096));
        } else if (arg == "--height") {
            const char* v = next_val("--height");
            if (!v) return false;
            opts.height = static_cast<uint32_t>(std::clamp(std::atoi(v), 480, 2560));
        } else if (arg == "--dark") {
            opts.dark_mode = true;
        } else if (arg == "--light") {
            opts.dark_mode = false;
        } else if (arg == "--lang") {
            const char* v = next_val("--lang");
            if (!v) return false;
            const std::string_view sv(v);
            if (sv == "zh" || sv == "zh-CN" || sv == "zh-cn" || sv == "cn") {
                opts.ui_lang = prismt::UiLang::Zh;
            } else if (sv == "en" || sv == "en-US" || sv == "en-us") {
                opts.ui_lang = prismt::UiLang::En;
            } else {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Unknown --lang '%s' (expected zh|en)\n", v);
                return false;
            }
        } else if (arg == "--view") {
            const char* v = next_val("--view");
            if (!v) return false;
            const std::string_view sv(v);
            if (sv == "final") opts.initial_view = prismt::StageViewMode::Final;
            else if (sv == "raw") opts.initial_view = prismt::StageViewMode::Raw;
            else if (sv == "clean" || sv == "z0") opts.initial_view = prismt::StageViewMode::CleanZ0;
            else if (sv == "split") opts.initial_view = prismt::StageViewMode::Split;
            else if (sv == "diff") opts.initial_view = prismt::StageViewMode::OpticalDiff;
            else {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Unknown --view mode '%s' (expected final|raw|clean|split|diff)\n", v);
                return false;
            }
        } else if (arg == "--tab") {
            const char* v = next_val("--tab");
            if (!v) return false;
            const std::string_view sv(v);
            if (sv == "bubble") opts.initial_right_tab = prismt::RightDockTab::Bubble;
            else if (sv == "narrative") opts.initial_right_tab = prismt::RightDockTab::Narrative;
            else if (sv == "quality" || sv == "telemetry") opts.initial_right_tab = prismt::RightDockTab::Quality;
            else {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Unknown --tab '%s' (expected bubble|narrative|quality)\n", v);
                return false;
            }
        } else if (arg == "--left-tab") {
            const char* v = next_val("--left-tab");
            if (!v) return false;
            const std::string_view sv(v);
            if (sv == "works") opts.initial_left_tab = prismt::LeftDockTab::Works;
            else if (sv == "pages") opts.initial_left_tab = prismt::LeftDockTab::Pages;
            else if (sv == "sources") {
                opts.initial_page = prismt::StudioPage::Read;
                opts.initial_reading_tab = prismt::ReadingTab::Sources;
            } else {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Unknown --left-tab '%s' (expected works|pages|sources)\n", v);
                return false;
            }
        } else if (arg == "--modal") {
            const char* v = next_val("--modal");
            if (!v) return false;
            const std::string_view sv(v);
            if (sv == "about") opts.initial_modal = prismt::ActiveModal::About;
            else if (sv == "settings") opts.initial_modal = prismt::ActiveModal::Settings;
            else if (sv == "import") opts.initial_modal = prismt::ActiveModal::ImportTranslate;
            else {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Unknown --modal '%s' (expected about|settings|import)\n", v);
                return false;
            }
        } else if (arg == "--settings-tab") {
            const char* v = next_val("--settings-tab");
            if (!v) return false;
            const std::string_view sv(v);
            if (sv == "model") opts.initial_settings_tab = prismt::SettingsTab::Model;
            else if (sv == "performance" || sv == "perf") opts.initial_settings_tab = prismt::SettingsTab::Performance;
            else if (sv == "general" || sv == "appearance") opts.initial_settings_tab = prismt::SettingsTab::General;
            else if (sv == "network" || sv == "net") opts.initial_settings_tab = prismt::SettingsTab::Network;
            else {
                attach_parent_console_if_needed();
                std::fprintf(stderr, "Unknown --settings-tab '%s' (expected model|performance|general|network)\n", v);
                return false;
            }
        } else if (arg == "--palette") {
            opts.open_palette = true;
        } else if (arg == "--jobs") {
            opts.open_jobs = true;
        } else if (arg == "--burst") {
            opts.trigger_burst = true;
        } else if (arg == "--autostart") {
            opts.autostart_daemon = true;
            autostart_explicit = true;
        } else if (arg == "--no-autostart") {
            opts.autostart_daemon = false;
            autostart_explicit = true;
        } else if (arg == "--renderer") {
            const char* v = next_val("--renderer");
            if (!v) return false;
            opts.gpu_driver = v;
        } else {
            attach_parent_console_if_needed();
            std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return false;
        }
    }
    if (!autostart_explicit) {
        opts.autostart_daemon = (!opts.demo_mode && opts.headless_png.empty());
    }
    return true;
}

struct ContextGuard {
    etch::Context* ctx = nullptr;
    SDL_Window* window = nullptr;
    bool quit_sdl = false;

    ContextGuard() = default;
    ~ContextGuard() noexcept {
        if (ctx) {
            if (window) {
                etch::release_window(ctx, window);
            }
            etch::destroy_context(ctx);
            etch::set_current_context(nullptr);
        }
        if (window) {
            SDL_DestroyWindow(window);
        }
        if (quit_sdl) {
            SDL_Quit();
        }
    }

    ContextGuard(const ContextGuard&) = delete;
    ContextGuard& operator=(const ContextGuard&) = delete;
};

struct RefreshCallbackGuard {
    etch::Context* ctx = nullptr;

    explicit RefreshCallbackGuard(etch::Context* c) noexcept : ctx(c) {}
    ~RefreshCallbackGuard() noexcept {
        if (ctx) {
            etch::set_window_refresh_callback(ctx, nullptr, nullptr);
        }
    }

    RefreshCallbackGuard(const RefreshCallbackGuard&) = delete;
    RefreshCallbackGuard& operator=(const RefreshCallbackGuard&) = delete;
};

int run_headless_mode(const prismt::LaunchOptions& opts) {
    ContextGuard guard;
    guard.ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .gpu_driver = opts.gpu_driver.empty() ? nullptr : opts.gpu_driver.c_str(),
        .respect_reduced_motion = false,
    });
    if (!guard.ctx) {
        std::fprintf(stderr, "Failed to create headless Etch GPU context.\n");
        return 1;
    }

    prismt::StudioApp app;
    app.init(guard.ctx, nullptr, opts);

    const float dt = 1.0f / 60.0f;
    const etch::Vec2 vp{static_cast<float>(opts.width), static_cast<float>(opts.height)};

    if (!opts.demo_mode) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(opts.initial_query.empty() ? 1800 : 28000);
        auto ready = [&] {
            if (opts.initial_page == prismt::StudioPage::Translate || opts.open_reader)
                return app.state().active_dom.has_value() && !app.state().page_image_request;
            if (!app.state().daemon_online)
                return false;
            const auto& hub = app.state().reading;
            if (!opts.initial_query.empty() && hub.query.empty())
                return false;
            for (const auto& g : hub.groups)
                if (g.request)
                    return false;
            for (const auto& [_, request] : hub.covers)
                if (request)
                    return false;
            return true;
        };
        while (std::chrono::steady_clock::now() < deadline && !ready()) {
            etch::begin_frame(guard.ctx, {.viewport_w = opts.width, .viewport_h = opts.height, .dt_seconds = dt});
            app.tick_and_render(dt, vp);
            etch::end_frame(guard.ctx);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    for (int f = 0; f < 24; ++f) {
        etch::begin_frame(guard.ctx, {.viewport_w = opts.width, .viewport_h = opts.height, .dt_seconds = dt});
        app.tick_and_render(dt, vp);
        etch::end_frame(guard.ctx);
    }

    if (opts.trigger_burst) {
        app.trigger_demo_burst("ドン!");
        for (int f = 0; f < 8; ++f) {
            etch::begin_frame(guard.ctx, {.viewport_w = opts.width, .viewport_h = opts.height, .dt_seconds = dt});
            app.tick_and_render(dt, vp);
            etch::end_frame(guard.ctx);
        }
    }

    std::error_code ec;
    const std::filesystem::path out_p(opts.headless_png);
    if (out_p.has_parent_path()) {
        std::filesystem::create_directories(out_p.parent_path(), ec);
    }

    const bool ok = etch::render_headless_png(guard.ctx, opts.width, opts.height, opts.headless_png.c_str(), app.palette().canvas);
    const etch::FrameStats st = etch::frame_stats(guard.ctx);
    if (ok) {
        std::printf("Headless PNG saved: %s (%ux%u, %u DC, %u prims)\n",
                    opts.headless_png.c_str(), opts.width, opts.height, st.draw_call_count, st.prim_count);
    } else {
        std::fprintf(stderr, "Failed to render headless PNG: %s\n", opts.headless_png.c_str());
    }

    return ok ? 0 : 1;
}

struct WindowRunner {
    etch::Context* ctx = nullptr;
    SDL_Window* window = nullptr;
    prismt::StudioApp* app = nullptr;
    bool rendering = false;
    bool failed = false;
};

void render_one_window_frame(WindowRunner* r, float dt) noexcept {
    if (!r || !r->ctx || !r->window || !r->app || r->rendering || r->failed) return;
    int px_w = 0, px_h = 0;
    SDL_GetWindowSizeInPixels(r->window, &px_w, &px_h);
    if (px_w <= 0 || px_h <= 0) return;

    r->rendering = true;
    etch::begin_window_frame(r->ctx, r->window, dt);
    const float scale = std::max(0.5f, etch::dpi_scale(r->ctx));
    const etch::Vec2 logical_vp{
        static_cast<float>(px_w) / scale,
        static_cast<float>(px_h) / scale,
    };
    r->app->tick_and_render(dt, logical_vp);
    etch::end_window_frame(r->ctx);
    const auto result = etch::render_window(r->ctx, r->app->palette().canvas, r->window);
    if (result == etch::WindowRenderResult::Failed) {
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Prism-T frame submission failed: %s", SDL_GetError());
        r->failed = true;
    }
    r->rendering = false;
}

void on_window_refresh(etch::Context*, SDL_Window* win, float dt_seconds, void* userdata) noexcept {
    auto* r = static_cast<WindowRunner*>(userdata);
    if (!r || win != r->window) return;
    render_one_window_frame(r, dt_seconds);
}

int run_windowed_mode(const prismt::LaunchOptions& opts) {
    ContextGuard guard;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    guard.quit_sdl = true;

    const Uint64 win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
    guard.window = etch::create_desktop_window(
        "Prism-T",
        static_cast<float>(opts.width),
        static_cast<float>(opts.height),
        win_flags);
    if (!guard.window) {
        std::fprintf(stderr, "Failed to create desktop window: %s\n", SDL_GetError());
        return 1;
    }
    if (SDL_Surface* icon_surf = SDL_CreateSurfaceFrom(
            prismt::kAppIconWidth,
            prismt::kAppIconHeight,
            SDL_PIXELFORMAT_RGBA32,
            const_cast<uint8_t*>(prismt::kAppIconRgba),
            prismt::kAppIconWidth * 4)) {
        SDL_SetWindowIcon(guard.window, icon_surf);
        SDL_DestroySurface(icon_surf);
    }
    etch::set_desktop_window_min_size(guard.window, 1024.0f, 640.0f);

    guard.ctx = etch::create_context({
        .window = guard.window,
        .max_prims_per_frame = 4096u,
        .gpu_driver = opts.gpu_driver.empty() ? nullptr : opts.gpu_driver.c_str(),
        .respect_reduced_motion = true,
    });
    if (!guard.ctx) {
        std::fprintf(stderr, "Failed to create Etch GPU context.\n");
        return 1;
    }

    etch::set_window_chrome({
        .enabled = true,
        .resizable = true,
        .border_thickness = 6.0f,
        .corner_size = 12.0f,
    }, guard.window);

    prismt::StudioApp app;
    app.init(guard.ctx, guard.window, opts);

    if (opts.trigger_burst) {
        app.trigger_demo_burst("起動!");
    }

    WindowRunner runner{guard.ctx, guard.window, &app, false};
    RefreshCallbackGuard refresh_guard{guard.ctx};
    etch::set_window_refresh_callback(guard.ctx, &on_window_refresh, &runner);

    if (!SDL_ShowWindow(guard.window)) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "Cannot show Prism-T: %s", SDL_GetError());
        return 1;
    }
    SDL_RaiseWindow(guard.window);
    render_one_window_frame(&runner, 0.0f);

    Uint64 prev_ns = SDL_GetTicksNS();
    bool running = true;
    while (running && !runner.failed && !app.should_quit()) {
        SDL_Event ev;
        const int32_t wait_ms = app.next_wait_timeout_ms();
        if (etch::wait_events(guard.ctx, &ev, wait_ms)) {
            do {
                etch::process_event(guard.ctx, ev);
                if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                    running = false;
                }
            } while (SDL_PollEvent(&ev));
        }
        if (!running || app.should_quit()) break;

        const Uint64 now_ns = SDL_GetTicksNS();
        float dt = static_cast<float>(now_ns - prev_ns) * 1e-9f;
        prev_ns = now_ns;
        dt = std::clamp(dt, 0.0f, 0.05f);

        render_one_window_frame(&runner, dt);
    }

    return runner.failed ? 1 : 0;
}

}

int main(int argc, char** argv) {
    prismt::LaunchOptions opts;
    bool show_help = false;
    if (!parse_args(argc, argv, opts, show_help)) {
        attach_parent_console_if_needed();
        print_usage();
        return 2;
    }
    if (show_help) {
        attach_parent_console_if_needed();
        print_usage();
        return 0;
    }
    if (!opts.headless_png.empty()) {
        attach_parent_console_if_needed();
        return run_headless_mode(opts);
    }
    return run_windowed_mode(opts);
}
