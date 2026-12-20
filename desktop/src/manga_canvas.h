#pragma once

#include "domain.h"
#include "i18n.h"
#include "theme.h"
#include "vfx.h"

#include <etch/etch.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace prismt {

enum class StageViewMode : uint8_t {
    Final = 0,
    Raw = 1,
    CleanZ0 = 2,
    Split = 3,
    OpticalDiff = 4,
};

enum class CanvasTool : uint8_t {
    Select = 0,
    Pan = 1,
    DrawBox = 2,
};

struct MangaCanvasRenderDesc {
    etch::Context* ctx = nullptr;
    etch::Rect viewport_hint = {};
    const PageDomModel* dom = nullptr;
    const std::map<size_t, TextNodeView>* draft = nullptr;
    bool use_preview = false;
    const etch::DecodedImage* eyedropper = nullptr;
    int selected_node_idx = -1;
    StageViewMode view_mode = StageViewMode::Split;
    bool slash_diagonal = true;
    CanvasTool tool = CanvasTool::Select;
    bool show_boxes = true;
    bool show_flow_dag = true;
    bool loupe_enabled = false;
    bool job_busy = false;
    const MangaPalette& palette;
    const StudioFonts& fonts;
    const StudioIcons& icons;
    SakugaFxEngine* fx = nullptr;
    float dt = 0.0f;
    UiLang ui_lang = UiLang::Zh;
};

struct MangaCanvasInteraction {
    int selected_node_index = -1;
    bool selection_changed = false;
    std::optional<std::array<int, 4>> sample;
    bool node_double_clicked = false;
    bool node_bbox_committed = false;
    size_t edited_index = 0u;
    std::array<int, 4> new_bbox = {0, 0, 0, 0};
    bool new_box_drawn = false;
    std::array<int, 4> drawn_bbox = {0, 0, 0, 0};
    bool split_changed = false;
    float current_zoom = 1.0f;
};

class MangaCanvas {
public:
    void init(etch::Context* ctx) noexcept;
    void shutdown(etch::Context* ctx) noexcept;

    bool set_page_images(
        etch::Context* ctx,
        const std::vector<uint8_t>& raw_png,
        const std::vector<uint8_t>& comp_png,
        const std::vector<uint8_t>& clean_png = {}) noexcept;

    bool has_layer(PageImageLayer layer) const noexcept;
    bool set_page_layer(etch::Context* ctx, PageImageLayer layer, const etch::DecodedImage& image) noexcept;
    void invalidate_composite(etch::Context* ctx) noexcept;
    bool set_preview(etch::Context* ctx, const etch::DecodedImage& image) noexcept;
    void clear_preview(etch::Context* ctx) noexcept;
    bool has_preview() const noexcept { return bool(preview_tex_); }

    void set_synthetic_demo_page(etch::Context* ctx) noexcept;

    static PageDomModel make_demo_dom();

    void clear_images(etch::Context* ctx) noexcept;

    void reset_fit() noexcept;
    void zoom_by(float factor) noexcept;
    void set_zoom_100() noexcept;

    void set_split_pos(float pos_01) noexcept;
    float split_pos() const noexcept { return split_pos_; }

    void trigger_scan_sweep() noexcept;
    void trigger_border_flash() noexcept;

    etch::LoadedTexture reader_texture(bool raw) const noexcept { return raw ? raw_tex_ : comp_tex_; }
    bool has_images() const noexcept { return static_cast<bool>(raw_tex_) || static_cast<bool>(comp_tex_) || static_cast<bool>(clean_tex_); }
    uint32_t page_width() const noexcept { return page_w_; }
    uint32_t page_height() const noexcept { return page_h_; }

    MangaCanvasInteraction render(const MangaCanvasRenderDesc& desc) noexcept;

private:
    enum class DragKind : uint8_t {
        None = 0,
        Pan = 1,
        SplitCurtain = 2,
        MoveNode = 3,
        ResizeNode = 4,
        DrawNewBox = 5,
    };

    void ensure_fallback_texture_(etch::Context* ctx) noexcept;
    void compute_fit_camera_(etch::Rect canvas_bounds) noexcept;

    etch::ShaderSurfaceId stage_shader_ = 0u;
    etch::LoadedTexture raw_tex_ = {};
    etch::LoadedTexture clean_tex_ = {};
    void draw_draft_(const PageDomModel& dom, const std::map<size_t, TextNodeView>& edits, etch::Rect page,
                     float sx, float sy, const StudioFonts& fonts) const;
    etch::LoadedTexture comp_tex_ = {};
    etch::LoadedTexture preview_tex_ = {};
    bool last_preview_ = false;
    etch::LoadedTexture fallback_tex_ = {};
    bool needs_upload_flush_ = false;

    uint32_t page_w_ = 0u;
    uint32_t page_h_ = 0u;

    etch::Vec2 target_pan_ = {0.0f, 0.0f};
    float target_zoom_ = 1.0f;
    bool fit_pending_ = true;
    bool snap_camera_next_ = true;

    float split_pos_ = 0.50f;
    float scan_progress_ = 0.0f;
    bool scan_oneshot_ = false;
    float border_flash_ = 0.0f;
    float pulse_time_ = 0.0f;
    uint64_t stage_rev_ = 1u;

    uint32_t last_surf_w_ = 0u;
    uint32_t last_surf_h_ = 0u;
    std::array<float, 16> last_params_ = {};

    DragKind drag_kind_ = DragKind::None;
    bool prev_left_down_ = false;
    bool prev_pan_btn_down_ = false;
    etch::Vec2 drag_start_local_ = {};
    etch::Vec2 drag_start_pan_ = {};
    size_t drag_node_idx_ = 0u;
    std::array<int, 4> drag_orig_bbox_ = {0, 0, 0, 0};
    std::array<int, 4> live_bbox_ = {0, 0, 0, 0};
    etch::Vec2 draw_start_page_ = {};
    etch::Vec2 draw_curr_page_ = {};
};

}
