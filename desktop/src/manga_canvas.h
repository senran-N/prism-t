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
    Split = 2,
    OpticalDiff = 3,
};

enum class CanvasTool : uint8_t {
    Select = 0,
    Pan = 1,
    DrawBox = 2,
};

struct MangaCanvasInteraction {
    int selected_node_index = -1;
    bool selection_changed = false;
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

    // Decodes PNG/JPG/WebP from memory, uploads sRGB mipmapped GPU textures, and fits to view.
    bool set_page_images(
        etch::Context* ctx,
        const std::vector<uint8_t>& raw_png,
        const std::vector<uint8_t>& comp_png) noexcept;

    // Generates a crisp procedural 768x1080 manga page with bit-exact L_inf == 0 unmasked artwork
    // and distinct raw vs localized speech bubbles / SFX for --demo & headless visual verification.
    void set_synthetic_demo_page(etch::Context* ctx) noexcept;

    // Builds matching PageDomModel nodes & metrics aligned with set_synthetic_demo_page().
    static PageDomModel make_demo_dom();

    void clear_images(etch::Context* ctx) noexcept;

    void reset_fit() noexcept;
    void zoom_by(float factor) noexcept;
    void set_zoom_100() noexcept;

    void set_split_pos(float pos_01) noexcept;
    float split_pos() const noexcept { return split_pos_; }

    void trigger_scan_sweep() noexcept;
    void trigger_border_flash() noexcept;

    bool has_images() const noexcept { return static_cast<bool>(raw_tex_) || static_cast<bool>(comp_tex_); }
    uint32_t page_width() const noexcept { return page_w_; }
    uint32_t page_height() const noexcept { return page_h_; }

    MangaCanvasInteraction render(
        etch::Context* ctx,
        etch::Rect viewport_hint,
        const PageDomModel* dom,
        int selected_node_idx,
        StageViewMode view_mode,
        bool slash_diagonal,
        CanvasTool tool,
        bool show_boxes,
        bool show_flow_dag,
        bool loupe_enabled,
        bool job_busy,
        const MangaPalette& palette,
        const StudioFonts& fonts,
        const StudioIcons& icons,
        SakugaFxEngine* fx,
        float dt,
        UiLang ui_lang = UiLang::Zh) noexcept;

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
    etch::LoadedTexture comp_tex_ = {};
    etch::LoadedTexture fallback_tex_ = {};
    bool needs_upload_flush_ = false;

    uint32_t page_w_ = 0u;
    uint32_t page_h_ = 0u;

    // Camera state (pan is page center offset from canvas center in logical px).
    etch::Vec2 target_pan_ = {0.0f, 0.0f};
    float target_zoom_ = 1.0f;
    bool fit_pending_ = true;
    bool snap_camera_next_ = true;

    // Shader state & revision cache.
    float split_pos_ = 0.50f;
    float scan_progress_ = 0.0f;
    bool scan_oneshot_ = false;
    float border_flash_ = 0.0f;
    float pulse_time_ = 0.0f;
    uint64_t stage_rev_ = 1u;

    // Cached last evaluated shader params to skip redundant GPU passes at rest.
    uint32_t last_surf_w_ = 0u;
    uint32_t last_surf_h_ = 0u;
    std::array<float, 16> last_params_ = {};

    // Explicit interaction state machine.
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

} // namespace prismt
