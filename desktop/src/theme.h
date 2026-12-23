#pragma once

#include <etch/etch.h>

#include <array>
#include <cstdint>

namespace prismt {

struct MangaPalette {
    bool dark = false;

    etch::Color canvas = {};
    etch::Color surface = {};
    etch::Color elevated = {};
    etch::Color chrome = {};
    etch::Color ink = {};
    etch::Color ink_secondary = {};
    etch::Color ink_muted = {};
    etch::Color border = {};
    etch::Color border_strong = {};
    etch::Color offset_shadow = {};
    etch::Color impact = {};
    etch::Color primary = {};
    etch::Color primary_hover = {};
    etch::Color cyan = {};
    etch::Color amber = {};
    etch::Color emerald = {};
    etch::Color danger = {};
    etch::Color selection = {};
    etch::Color subtle_tint = {};
};

MangaPalette sakuga_paper_palette() noexcept;
MangaPalette midnight_ink_palette() noexcept;
MangaPalette lerp_palette(const MangaPalette& a, const MangaPalette& b, float t) noexcept;
etch::Theme to_etch_theme(const MangaPalette& p) noexcept;

struct ComicCardShadows {
    etch::ShadowLayer layers[2] = {};
    uint8_t count = 2;
};

ComicCardShadows comic_card_shadows(const MangaPalette& p, float lift = 1.0f) noexcept;
void apply_comic_card_shadows(etch::BoxDesc& box, const MangaPalette& p, float lift = 1.0f) noexcept;
void apply_studio_elevation(etch::BoxDesc& box, const MangaPalette& p, float level = 1.0f) noexcept;

struct StudioFonts {
    uint16_t sans = etch::kFontSans;
    uint16_t bold = etch::kFontBold;
    uint16_t mono = etch::kFontMono;
    uint16_t cjk = etch::kInvalidFont;
    bool loaded_cjk = false;
    bool loaded_mono = false;
};

StudioFonts init_studio_fonts(etch::Context* ctx) noexcept;

struct StudioIcons {
    uint32_t prism_logo = etch::kInvalidSprite;
    void draw_logo(float size) const noexcept;
    uint16_t manga_page = etch::kInvalidIcon;
    uint16_t slash_split = etch::kInvalidIcon;
    uint16_t loupe = etch::kInvalidIcon;
    uint16_t spark_vfx = etch::kInvalidIcon;
    uint16_t shield_exact = etch::kInvalidIcon;
    uint16_t layers_z = etch::kInvalidIcon;
    uint16_t flow_dag = etch::kInvalidIcon;

    uint16_t search = etch::kInvalidIcon;
    uint16_t plus = etch::kInvalidIcon;
    uint16_t minus = etch::kInvalidIcon;
    uint16_t close = etch::kInvalidIcon;
    uint16_t check = etch::kInvalidIcon;
    uint16_t edit = etch::kInvalidIcon;
    uint16_t trash = etch::kInvalidIcon;
    uint16_t refresh = etch::kInvalidIcon;
    uint16_t download = etch::kInvalidIcon;
    uint16_t upload = etch::kInvalidIcon;
    uint16_t sliders = etch::kInvalidIcon;
    uint16_t sparkles = etch::kInvalidIcon;
    uint16_t play = etch::kInvalidIcon;
    uint16_t pause = etch::kInvalidIcon;
    uint16_t square = etch::kInvalidIcon;
    uint16_t crosshair = etch::kInvalidIcon;
    uint16_t undo = etch::kInvalidIcon;
    uint16_t redo = etch::kInvalidIcon;
    uint16_t info = etch::kInvalidIcon;
    uint16_t alert_circle = etch::kInvalidIcon;
    uint16_t alert_triangle = etch::kInvalidIcon;
    uint16_t check_circle = etch::kInvalidIcon;
    uint16_t clock = etch::kInvalidIcon;
    uint16_t sun = etch::kInvalidIcon;
    uint16_t moon = etch::kInvalidIcon;
    uint16_t eye = etch::kInvalidIcon;
    uint16_t eye_off = etch::kInvalidIcon;
    uint16_t users = etch::kInvalidIcon;
    uint16_t folder = etch::kInvalidIcon;
    uint16_t file_text = etch::kInvalidIcon;
    uint16_t terminal = etch::kInvalidIcon;
    uint16_t settings = etch::kInvalidIcon;
    uint16_t globe = etch::kInvalidIcon;
    uint16_t zap = etch::kInvalidIcon;
    uint16_t layers = etch::kInvalidIcon;
    uint16_t panel_left = etch::kInvalidIcon;
    uint16_t panel_right = etch::kInvalidIcon;
    uint16_t layout_grid = etch::kInvalidIcon;
    uint16_t chevron_left = etch::kInvalidIcon;
    uint16_t chevron_right = etch::kInvalidIcon;
    uint16_t chevron_down = etch::kInvalidIcon;
    uint16_t chevron_up = etch::kInvalidIcon;
    uint16_t arrow_left = etch::kInvalidIcon;
    uint16_t arrow_right = etch::kInvalidIcon;
    uint16_t arrow_up = etch::kInvalidIcon;
    uint16_t arrow_down = etch::kInvalidIcon;
    uint16_t external_link = etch::kInvalidIcon;
    uint16_t copy = etch::kInvalidIcon;
};

StudioIcons init_studio_icons(etch::Context* ctx) noexcept;

etch::ShaderSurfaceCreateDesc sakuga_stage_shader_desc(bool continuous_time = false, float max_fps = 60.0f) noexcept;
etch::ShaderSurfaceCreateDesc sakuga_fx_shader_desc(bool continuous_time = false, float max_fps = 60.0f) noexcept;

}
