#pragma once
#include "domain.h"
#include <etch/etch.h>
#include <map>
#include <string>
#include <vector>

namespace prismt {

enum class ReaderMode { Single, Spread, Strip };
struct ReaderPage {
    int64_t library_id = 0;
    SourcePageAsset asset;
    std::string chapter;
};
struct ReaderTile {
    etch::LoadedTexture image;
    uint32_t x, y;
};
struct ReaderFrame {
    uint32_t request = 0;
    std::string error;
    float width = 0, height = 0;
    std::vector<ReaderTile> tiles;
    size_t bytes() const { return size_t(width) * size_t(height) * 16 / 3; }
    void release(etch::Context* ctx);
};
struct ReaderState {
    bool active = false, online = false, raw = false, rtl = false, hidden = false;
    bool fullscreen = false, dragging = false;
    int64_t source_id = 0;
    std::string title, progress_path, book;
    ReaderMode mode = ReaderMode::Single;
    int index = 0, saved = -1, visible_ahead = 0;
    float zoom = 1, pan_x = 0, pan_y = 0, offset = 0, pending = 0;
    uint64_t next_turn_ms = 0;
    int seek_preview = 0;
    int64_t work_id = 0;
    bool auto_layout = true, fit_width = false, align_top = true;
    std::vector<ReaderPage> pages;
    std::map<int, ReaderFrame> frames;
    int count() const { return static_cast<int>(pages.size()); }
    int stride() const { return mode == ReaderMode::Spread ? 2 : 1; }
    void reset_camera() {
        zoom = 1;
        align_top = true;
        pan_x = pan_y = offset = pending = 0;
    }
};
} // namespace prismt