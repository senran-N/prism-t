#include "reading_progress.h"
#include "reader.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <locale>
#include <sstream>
#include <utility>

namespace prismt {

ReadingProgress::ReadingProgress(std::string directory) : directory_(std::move(directory)) {
    if (directory_.empty()) {
        if (char* root = SDL_GetPrefPath("Prism-T", "Studio")) {
            directory_ = root;
            SDL_free(root);
        }
    }
}

ReadingProgress::~ReadingProgress() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    if (writer_.joinable()) writer_.join();
}

std::string ReadingProgress::path_for(std::string_view key) const {
    if (directory_.empty()) return {};
    // Never persist URLs or search terms.
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : key) hash = (hash ^ c) * 1099511628211ull;
    return directory_ + "/reader-" + std::to_string(hash) + ".txt";
}

std::optional<ReadingPosition> ReadingProgress::load(const std::string& path, int count) {
    if (path.empty()) return {};
    {
        std::lock_guard lock(mutex_);
        if (const auto it = pending_.find(path); it != pending_.end() && it->second.page < count)
            return it->second;
    }
    std::ifstream file(std::filesystem::path(std::u8string(path.begin(), path.end())));
    file.imbue(std::locale::classic());
    ReadingPosition p;
    if (!(file >> p.page >> p.layout >> p.rtl >> p.raw >> p.offset >> p.zoom >> p.fit_width) ||
        p.page < 0 || p.page >= count || p.layout < 0 || p.layout > 2 ||
        !(p.offset >= 0 && p.offset < 1 && p.zoom >= .5f && p.zoom <= 4.f)) return {};
    return p;
}

int ReadingProgress::bookmark(std::string_view key, int count) {
    const auto p = load(path_for(key), count);
    return p ? p->page + 1 : 0;
}

void ReadingProgress::resume(ReaderState& r, std::string_view key) {
    r.progress_path = path_for(key);
    if (auto p = load(r.progress_path, r.count())) {
        r.auto_layout = false;
        r.index = p->page;
        r.mode = static_cast<ReaderMode>(p->layout);
        r.rtl = p->rtl;
        r.raw = p->raw;
        r.offset = p->offset;
        r.zoom = p->zoom;
        r.fit_width = p->fit_width;
    }
}

void ReadingProgress::save(const ReaderState& r) {
    if (r.progress_path.empty() || !std::isfinite(r.offset) || !std::isfinite(r.zoom)) return;
    std::lock_guard lock(mutex_);
    if (!writer_.joinable()) writer_ = std::thread(&ReadingProgress::run, this);
    pending_[r.progress_path] = {r.index, static_cast<int>(r.mode), r.rtl, r.raw,
                                 std::clamp(r.offset, 0.f, .99999f), r.zoom, r.fit_width};
    changed_.notify_all();
}

bool ReadingProgress::flush() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return pending_.empty(); });
    return !std::exchange(failed_, false);
}

static bool replace_position(const std::string& path, const ReadingPosition& p) {
    std::ostringstream record;
    record.imbue(std::locale::classic());
    record << p.page << ' ' << p.layout << ' ' << p.rtl << ' ' << p.raw << ' '
           << p.offset << ' ' << p.zoom << ' ' << p.fit_width << '\n';
    const auto text = record.str();
    const auto tmp = path + "." + std::to_string(SDL_GetPerformanceCounter()) + ".tmp";
    if (SDL_SaveFile(tmp.c_str(), text.data(), text.size()) && SDL_RenamePath(tmp.c_str(), path.c_str()))
        return true;
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Could not save reading progress: %s", SDL_GetError());
    SDL_RemovePath(tmp.c_str());
    return false;
}

void ReadingProgress::run() {
    std::unique_lock lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
        if (pending_.empty()) return;
        const auto [path, position] = *pending_.begin();
        lock.unlock();
        const bool ok = replace_position(path, position);
        lock.lock();
        if (!ok) failed_ = true;
        if (pending_.at(path) == position) pending_.erase(path);
        changed_.notify_all();
    }
}
} // namespace prismt
