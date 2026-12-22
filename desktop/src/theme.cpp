#include "theme.h"
#include "app_icon_data.h"

#include "sakuga_stage_dxil.h"
#include "sakuga_fx_dxil.h"

#if __has_include("sakuga_stage_spv.h")
#include "sakuga_stage_spv.h"
#define PRISMT_HAS_STAGE_SPV 1
#endif

#if __has_include("sakuga_fx_spv.h")
#include "sakuga_fx_spv.h"
#define PRISMT_HAS_FX_SPV 1
#endif

#if defined(__APPLE__) && __has_include("sakuga_stage_msl.h")
#include "sakuga_stage_msl.h"
#define PRISMT_HAS_STAGE_MSL 1
#endif

#if defined(__APPLE__) && __has_include("sakuga_fx_msl.h")
#include "sakuga_fx_msl.h"
#define PRISMT_HAS_FX_MSL 1
#endif

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace prismt {

namespace {

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

float clamp01(float v) noexcept {
    return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
}

#ifdef _WIN32
std::string windows_fonts_dir() {
    if (const char* windir = std::getenv("WINDIR")) {
        if (windir[0] != '\0') {
            return std::string(windir) + "\\Fonts\\";
        }
    }
    return "C:\\Windows\\Fonts\\";
}

uint16_t try_load_win_fonts(
    etch::Context* ctx,
    std::initializer_list<const char*> filenames,
    uint16_t slot_hint) noexcept
{
    const std::string dir = windows_fonts_dir();
    std::error_code ec;
    for (const char* name : filenames) {
        const std::string full = dir + name;
        if (!std::filesystem::exists(full, ec)) continue;
        const uint16_t loaded = etch::load_font_file(ctx, full.c_str(), slot_hint, 0);
        if (loaded != etch::kInvalidFont) {
            return loaded;
        }
    }
    return etch::kInvalidFont;
}
#endif

}

MangaPalette sakuga_paper_palette() noexcept {
    using etch::Color;
    return MangaPalette{
        .dark = false,
        .canvas = Color::rgb_hex(0xF8F7FC),
        .surface = Color::rgb_hex(0xFFFFFF),
        .elevated = Color::rgb_hex(0xFFFFFF),
        .chrome = Color::rgb_hex(0xF3F2F9),
        .ink = Color::rgb_hex(0x1D1A4A),
        .ink_secondary = Color::rgb_hex(0x47456E),
        .ink_muted = Color::rgb_hex(0x727096),
        .border = Color::rgb_hex(0xE4E2F0),
        .border_strong = Color::rgb_hex(0xCAC6E2),
        .offset_shadow = Color::rgb_hex(0xD3CEF0),
        .impact = Color::rgb_hex(0xFF5FA8),
        .primary = Color::rgb_hex(0x5B50F0),
        .primary_hover = Color::rgb_hex(0x4B40E0),
        .cyan = Color::rgb_hex(0x00A8CC),
        .amber = Color::rgb_hex(0xD97706),
        .emerald = Color::rgb_hex(0x059669),
        .danger = Color::rgb_hex(0xE11D48),
        .selection = Color::rgba8(91, 80, 240, 38),
        .subtle_tint = Color::rgb_hex(0xEEECF9),
    };
}

MangaPalette midnight_ink_palette() noexcept {
    using etch::Color;
    return MangaPalette{
        .dark = true,
        .canvas = Color::rgb_hex(0x100E24),
        .surface = Color::rgb_hex(0x17152B),
        .elevated = Color::rgb_hex(0x201E38),
        .chrome = Color::rgb_hex(0x141226),
        .ink = Color::rgb_hex(0xF4F3FF),
        .ink_secondary = Color::rgb_hex(0xC4C1DF),
        .ink_muted = Color::rgb_hex(0x8A86AE),
        .border = Color::rgb_hex(0x2B2848),
        .border_strong = Color::rgb_hex(0x3F3B68),
        .offset_shadow = Color::rgb_hex(0x060512),
        .impact = Color::rgb_hex(0xFF6BB0),
        .primary = Color::rgb_hex(0x8B80FF),
        .primary_hover = Color::rgb_hex(0x9E94FF),
        .cyan = Color::rgb_hex(0x22D3EE),
        .amber = Color::rgb_hex(0xFBBF24),
        .emerald = Color::rgb_hex(0x34D399),
        .danger = Color::rgb_hex(0xFB7185),
        .selection = Color::rgba8(139, 128, 255, 64),
        .subtle_tint = Color::rgb_hex(0x232040),
    };
}

MangaPalette lerp_palette(const MangaPalette& a, const MangaPalette& b, float t) noexcept {
    const float u = clamp01(t);
    using etch::Color;
    return MangaPalette{
        .dark = (u >= 0.5f) ? b.dark : a.dark,
        .canvas = Color::lerp_oklab(a.canvas, b.canvas, u),
        .surface = Color::lerp_oklab(a.surface, b.surface, u),
        .elevated = Color::lerp_oklab(a.elevated, b.elevated, u),
        .chrome = Color::lerp_oklab(a.chrome, b.chrome, u),
        .ink = Color::lerp_oklab(a.ink, b.ink, u),
        .ink_secondary = Color::lerp_oklab(a.ink_secondary, b.ink_secondary, u),
        .ink_muted = Color::lerp_oklab(a.ink_muted, b.ink_muted, u),
        .border = Color::lerp_oklab(a.border, b.border, u),
        .border_strong = Color::lerp_oklab(a.border_strong, b.border_strong, u),
        .offset_shadow = Color::lerp_oklab(a.offset_shadow, b.offset_shadow, u),
        .impact = Color::lerp_oklab(a.impact, b.impact, u),
        .primary = Color::lerp_oklab(a.primary, b.primary, u),
        .primary_hover = Color::lerp_oklab(a.primary_hover, b.primary_hover, u),
        .cyan = Color::lerp_oklab(a.cyan, b.cyan, u),
        .amber = Color::lerp_oklab(a.amber, b.amber, u),
        .emerald = Color::lerp_oklab(a.emerald, b.emerald, u),
        .danger = Color::lerp_oklab(a.danger, b.danger, u),
        .selection = Color::lerp_oklab(a.selection, b.selection, u),
        .subtle_tint = Color::lerp_oklab(a.subtle_tint, b.subtle_tint, u),
    };
}

etch::Theme to_etch_theme(const MangaPalette& p) noexcept {
    using etch::Color;
    etch::Theme t = p.dark ? etch::Theme::dark() : etch::Theme::light();
    t.id = etch::ThemeId::Custom;

    t.bg_canvas = p.canvas;
    t.bg_surface = p.surface;
    t.bg_elevated = p.elevated;
    t.bg_chrome = p.chrome;
    t.bg_popup = p.elevated;
    t.bg_tooltip = p.dark ? Color::rgb_hex(0x282356) : p.elevated;
    t.bg_input = p.surface;
    t.bg_table = p.surface;
    t.bg_node_canvas = p.canvas;

    t.surface_control = p.chrome;
    t.surface_hover = p.subtle_tint;
    t.surface_active = Color::lerp_oklab(p.subtle_tint, p.primary, 0.16f);
    t.surface_disabled = Color::lerp_oklab(p.canvas, p.chrome, 0.5f);
    t.surface_subtle = with_alpha(p.subtle_tint, p.dark ? 215u : 225u);
    t.surface_subtle_hover = with_alpha(Color::lerp_oklab(p.subtle_tint, p.primary, 0.12f), 240u);
    t.surface_subtle_body = with_alpha(p.surface, 236u);
    t.surface_selected = Color::lerp_oklab(p.surface, p.primary, p.dark ? 0.24f : 0.12f);

    t.text_primary = p.ink;
    t.text_secondary = p.ink_secondary;
    t.text_body = p.ink;
    t.text_code = p.ink;
    t.text_muted = p.ink_muted;
    t.text_disabled = Color::lerp_oklab(p.ink_muted, p.canvas, 0.45f);

    t.accent = p.primary;
    t.accent_secondary = p.impact;
    t.accent_primary = p.primary;
    t.focus_ring = p.impact;
    t.danger = p.danger;
    t.warning = p.amber;

    t.border_subtle = p.border;
    t.border_line = p.border;
    t.border_input = p.border_strong;
    t.border_node = p.border_strong;
    t.border_control = p.border;
    t.border_tooltip = p.border_strong;

    t.selection = p.selection;
    t.selection_hover = with_alpha(p.primary, p.dark ? 32u : 20u);
    t.zebra_row = with_alpha(p.primary, p.dark ? 12u : 8u);
    t.active_line = with_alpha(p.impact, p.dark ? 24u : 18u);
    t.area_fill_top = with_alpha(p.primary, 72u);
    t.area_fill_bottom = with_alpha(p.primary, 0u);
    t.divider_hover = with_alpha(p.impact, 175u);
    t.divider_thumb_hover = with_alpha(p.ink, 190u);

    t.grid_minor = with_alpha(p.ink, p.dark ? 14u : 12u);
    t.grid_major = with_alpha(p.ink, p.dark ? 28u : 24u);
    t.canvas_border = p.border;
    t.marquee_fill = with_alpha(p.impact, 36u);
    t.marquee_border = with_alpha(p.impact, 215u);

    t.backdrop = p.dark ? Color::rgba8(7, 5, 20, 175) : Color::rgba8(29, 26, 74, 88);
    t.shadow = p.offset_shadow;

    t.scrollbar_track = Color::transparent();
    t.scrollbar_thumb = with_alpha(p.ink_muted, 84u);
    t.scrollbar_thumb_hover = with_alpha(p.primary, 155u);
    t.scrollbar_thumb_drag = with_alpha(p.impact, 210u);

    t.syntax_comment = p.ink_muted;
    t.syntax_string = p.emerald;
    t.syntax_number = p.amber;
    t.syntax_keyword = p.impact;

    t.radius_small_px = 6.0f;
    t.radius_control_px = 8.0f;
    t.radius_table_px = 10.0f;
    t.radius_input_px = 8.0f;
    t.radius_panel_px = 12.0f;
    t.radius_pill_px = 999.0f;

    t.on_primary = Color::white();
    t.on_error = Color::white();
    return t;
}

ComicCardShadows comic_card_shadows(const MangaPalette& p, float lift) noexcept {
    const float k = (lift < 0.0f) ? 0.0f : lift;
    ComicCardShadows s;
    s.layers[0] = etch::ShadowLayer{
        .offset = {4.0f * k, 4.0f * k},
        .blur_px = 0.0f,
        .spread_px = 0.0f,
        .color = p.offset_shadow,
        .inset = false,
    };
    s.layers[1] = etch::ShadowLayer{
        .offset = {0.0f, 6.0f * k},
        .blur_px = 16.0f * k,
        .spread_px = -2.0f,
        .color = p.dark ? etch::Color::rgba8(4, 3, 14, 130) : etch::Color::rgba8(29, 26, 74, 24),
        .inset = false,
    };
    s.count = (k > 0.01f) ? 2u : 0u;
    return s;
}

void apply_comic_card_shadows(etch::BoxDesc& box, const MangaPalette& p, float lift) noexcept {
    const ComicCardShadows cs = comic_card_shadows(p, lift);
    box.shadow_count = cs.count;
    for (uint8_t i = 0; i < cs.count; ++i) {
        box.shadows[i] = cs.layers[i];
    }
}

void apply_studio_elevation(etch::BoxDesc& box, const MangaPalette& p, float level) noexcept {
    const float k = (level < 0.0f) ? 0.0f : level;
    if (k <= 0.01f) {
        box.shadow_count = 0u;
        return;
    }
    box.shadow_count = 2u;
    box.shadows[0] = etch::ShadowLayer{
        .offset = {0.0f, 1.5f * k},
        .blur_px = 4.0f * k,
        .spread_px = 0.0f,
        .color = p.dark ? etch::Color::rgba8(4, 3, 14, 105) : etch::Color::rgba8(29, 26, 74, 16),
        .inset = false,
    };
    box.shadows[1] = etch::ShadowLayer{
        .offset = {0.0f, 8.0f * k},
        .blur_px = 24.0f * k,
        .spread_px = -3.0f,
        .color = p.dark ? etch::Color::rgba8(4, 3, 14, 155) : etch::Color::rgba8(29, 26, 74, 28),
        .inset = false,
    };
}

StudioFonts init_studio_fonts(etch::Context* ctx) noexcept {
    StudioFonts fonts;
    if (!ctx) return fonts;

#ifdef _WIN32
    const uint16_t sans_id = try_load_win_fonts(
        ctx, {"NotoSans-Regular.ttf", "segoeui.ttf", "NotoSansSC-VF.ttf", "msyh.ttc"}, etch::kFontSans);
    if (sans_id != etch::kInvalidFont) {
        fonts.sans = sans_id;
    }
    const uint16_t bold_id = try_load_win_fonts(
        ctx, {"NotoSans-Bold.ttf", "segoeuib.ttf", "msyhbd.ttc", "YuGothB.ttc"}, etch::kFontBold);
    if (bold_id != etch::kInvalidFont) {
        fonts.bold = bold_id;
    }

    const uint16_t mono_id = try_load_win_fonts(
        ctx, {"CascadiaMono.ttf", "CascadiaCode.ttf", "JetBrainsMono-Regular.ttf", "consola.ttf"}, etch::kFontMono);
    if (mono_id != etch::kInvalidFont) {
        fonts.mono = mono_id;
        fonts.loaded_mono = true;
    }

    // Dedicated CJK fallbacks covering Chinese + Japanese Kana/Kanji at proper Regular & Bold weights
    // (prefer static Regular/Bold faces over NotoSansSC-VF whose default VF instance is Thin/100).
    const uint16_t cjk_reg_id = try_load_win_fonts(
        ctx, {"msyh.ttc", "YuGothM.ttc", "YuGothR.ttc", "NotoSansSC-VF.ttf"}, etch::kInvalidFont);
    const uint16_t cjk_bold_id = try_load_win_fonts(
        ctx, {"msyhbd.ttc", "YuGothB.ttc", "msyh.ttc", "NotoSansSC-VF.ttf"}, etch::kInvalidFont);
    if (cjk_reg_id != etch::kInvalidFont) {
        fonts.cjk = cjk_reg_id;
        fonts.loaded_cjk = true;
        etch::set_font_fallback(ctx, fonts.sans, cjk_reg_id);
        etch::set_font_fallback(ctx, fonts.mono, cjk_reg_id);
        etch::set_font_fallback(ctx, fonts.bold, (cjk_bold_id != etch::kInvalidFont) ? cjk_bold_id : cjk_reg_id);
    }
#else
    fonts.sans = etch::load_system_font(ctx, etch::str_lit("Noto Sans"), etch::FontWeight::Regular, etch::kFontSans);
    fonts.bold = etch::load_system_font(ctx, etch::str_lit("Noto Sans"), etch::FontWeight::Bold, etch::kFontBold);
    fonts.mono = etch::load_system_font(ctx, etch::str_lit("JetBrains Mono"), etch::FontWeight::Mono, etch::kFontMono);
    fonts.loaded_mono = (fonts.mono != etch::kInvalidFont);
#endif

    if (etch::is_font_loaded(ctx, fonts.mono)) {
        etch::set_font_tabular_numbers(ctx, fonts.mono, true);
    }
    if (etch::is_font_loaded(ctx, fonts.sans)) {
        etch::set_font_tabular_numbers(ctx, fonts.sans, true);
    }
    return fonts;
}

void StudioIcons::draw_logo(float size) const noexcept {
    if (prism_logo == etch::kInvalidSprite) return;
    etch::image({.sprite_id = prism_logo, .width = etch::Sizing::fixed(size), .height = etch::Sizing::fixed(size)});
}

StudioIcons init_studio_icons(etch::Context* ctx) noexcept {
    StudioIcons ic;
    if (!ctx) return ic;

    etch::SvgStrokeDesc stroke = {};
    stroke.view_box = {0.0f, 0.0f, 24.0f, 24.0f};
    stroke.stroke_width = 1.9f;
    stroke.cap = etch::StrokeCap::Round;
    stroke.join = etch::StrokeJoin::Round;

    ic.prism_logo = etch::create_sprite_rgba(ctx, {
        .rgba_pixels = kAppIconRgba,
        .width = kAppIconWidth,
        .height = kAppIconHeight,
        .debug_name = "prismt_logo",
    });

    ic.manga_page = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 4 3 L 20 3 A 1.5 1.5 0 0 1 21.5 4.5 L 21.5 19.5 A 1.5 1.5 0 0 1 20 21 L 4 21 A 1.5 1.5 0 0 1 2.5 19.5 L 2.5 4.5 A 1.5 1.5 0 0 1 4 3 Z M 2.5 10.5 L 21.5 8.5 M 11.5 9.5 L 10 21"),
        stroke);

    ic.slash_split = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 16 3 L 8 21 M 3 7 L 10 7 L 7 17 L 3 17 Z M 17 7 L 21 7 L 21 17 L 14 17 Z"),
        stroke);

    ic.loupe = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 18 10.5 A 7.5 7.5 0 1 0 3 10.5 A 7.5 7.5 0 1 0 18 10.5 Z M 21 21 L 16 16 M 10.5 7 L 10.5 14 M 7 10.5 L 14 10.5"),
        stroke);

    ic.spark_vfx = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 12 2 L 14.4 9.6 L 22 12 L 14.4 14.4 L 12 22 L 9.6 14.4 L 2 12 L 9.6 9.6 Z M 5 4 L 7 6 M 19 4 L 17 6 M 5 20 L 7 18 M 19 20 L 17 18"),
        stroke);

    ic.shield_exact = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 12 2.5 L 20 5.5 L 20 11.5 C 20 16.5 16.5 20 12 21.5 C 7.5 20 4 16.5 4 11.5 L 4 5.5 Z M 8.5 12 L 11 14.5 L 16 9.5"),
        stroke);

    ic.layers_z = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 12 3 L 21 7.5 L 12 12 L 3 7.5 Z M 3 12.2 L 12 16.7 L 21 12.2 M 3 16.8 L 12 21.3 L 21 16.8"),
        stroke);

    ic.flow_dag = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 20 5 A 2.5 2.5 0 1 0 15 5 A 2.5 2.5 0 1 0 20 5 Z M 9 12 A 2.5 2.5 0 1 0 4 12 A 2.5 2.5 0 1 0 9 12 Z M 20 19 A 2.5 2.5 0 1 0 15 19 A 2.5 2.5 0 1 0 20 19 Z M 15.2 6.4 L 8.8 10.6 M 8.8 13.4 L 15.2 17.6"),
        stroke);

    ic.search = etch::builtin_icon(ctx, etch::str_lit("search"));
    ic.plus = etch::builtin_icon(ctx, etch::str_lit("plus"));
    ic.minus = etch::builtin_icon(ctx, etch::str_lit("minus"));
    ic.close = etch::builtin_icon(ctx, etch::str_lit("x"));
    ic.check = etch::builtin_icon(ctx, etch::str_lit("check"));
    ic.edit = etch::builtin_icon(ctx, etch::str_lit("edit"));
    ic.trash = etch::builtin_icon(ctx, etch::str_lit("trash"));
    ic.refresh = etch::builtin_icon(ctx, etch::str_lit("refresh-cw"));
    ic.download = etch::builtin_icon(ctx, etch::str_lit("download"));
    ic.upload = etch::builtin_icon(ctx, etch::str_lit("upload"));
    ic.sliders = etch::builtin_icon(ctx, etch::str_lit("sliders-horizontal"));
    ic.sparkles = etch::builtin_icon(ctx, etch::str_lit("sparkles"));
    ic.play = etch::builtin_icon(ctx, etch::str_lit("play"));
    ic.pause = etch::builtin_icon(ctx, etch::str_lit("pause"));
    ic.square = etch::builtin_icon(ctx, etch::str_lit("square"));
    ic.crosshair = etch::builtin_icon(ctx, etch::str_lit("crosshair"));
    ic.undo = etch::builtin_icon(ctx, etch::str_lit("undo"));
    ic.redo = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 21 7 L 21 13 L 15 13 M 21 13 A 9 9 0 0 0 6 8.3 L 3 11"),
        stroke);
    ic.info = etch::builtin_icon(ctx, etch::str_lit("info"));
    ic.alert_circle = etch::builtin_icon(ctx, etch::str_lit("alert-circle"));
    ic.alert_triangle = etch::builtin_icon(ctx, etch::str_lit("alert-triangle"));
    ic.check_circle = etch::builtin_icon(ctx, etch::str_lit("check-circle"));
    ic.clock = etch::builtin_icon(ctx, etch::str_lit("clock"));
    ic.sun = etch::builtin_icon(ctx, etch::str_lit("sun"));
    ic.moon = etch::builtin_icon(ctx, etch::str_lit("moon"));
    ic.eye = etch::builtin_icon(ctx, etch::str_lit("eye"));
    ic.eye_off = etch::builtin_icon(ctx, etch::str_lit("eye-off"));
    ic.users = etch::builtin_icon(ctx, etch::str_lit("users"));
    ic.folder = etch::builtin_icon(ctx, etch::str_lit("folder"));
    ic.file_text = etch::builtin_icon(ctx, etch::str_lit("file-text"));
    ic.terminal = etch::builtin_icon(ctx, etch::str_lit("terminal"));
    ic.settings = etch::builtin_icon(ctx, etch::str_lit("settings"));
    ic.globe = etch::builtin_icon(ctx, etch::str_lit("globe"));
    ic.zap = etch::builtin_icon(ctx, etch::str_lit("zap"));
    ic.layers = etch::builtin_icon(ctx, etch::str_lit("layers"));
    ic.panel_left = etch::builtin_icon(ctx, etch::str_lit("panel-left"));
    ic.panel_right = etch::builtin_icon(ctx, etch::str_lit("panel-right"));
    ic.layout_grid = etch::builtin_icon(ctx, etch::str_lit("layout-grid"));
    ic.chevron_left = etch::builtin_icon(ctx, etch::str_lit("chevron-left"));
    ic.chevron_right = etch::builtin_icon(ctx, etch::str_lit("chevron-right"));
    ic.chevron_down = etch::builtin_icon(ctx, etch::str_lit("chevron-down"));
    ic.chevron_up = etch::builtin_icon(ctx, etch::str_lit("chevron-up"));
    ic.arrow_left = etch::builtin_icon(ctx, etch::str_lit("arrow-left"));
    ic.arrow_right = etch::builtin_icon(ctx, etch::str_lit("arrow-right"));
    ic.arrow_up = etch::builtin_icon(ctx, etch::str_lit("arrow-up"));
    ic.arrow_down = etch::builtin_icon(ctx, etch::str_lit("arrow-down"));
    ic.external_link = etch::builtin_icon(ctx, etch::str_lit("external-link"));
    ic.copy = etch::register_svg_stroke_icon(
        ctx,
        etch::str_lit("M 9 9 L 19 9 A 2 2 0 0 1 21 11 L 21 19 A 2 2 0 0 1 19 21 L 11 21 A 2 2 0 0 1 9 19 Z M 5 15 L 4 15 A 2 2 0 0 1 3 13 L 3 5 A 2 2 0 0 1 5 3 L 13 3 A 2 2 0 0 1 15 5 L 15 6"),
        stroke);

    return ic;
}

etch::ShaderSurfaceCreateDesc sakuga_stage_shader_desc(bool continuous_time, float max_fps) noexcept {
    etch::ShaderSurfaceCreateDesc desc = {};
    desc.dxil = {g_sakuga_stage_dxil, sizeof(g_sakuga_stage_dxil), "ps_main"};
#ifdef PRISMT_HAS_STAGE_SPV
    desc.spirv = {g_sakuga_stage_spv, sizeof(g_sakuga_stage_spv), "ps_main"};
#endif
#ifdef PRISMT_HAS_STAGE_MSL
    desc.msl = {g_sakuga_stage_msl, sizeof(g_sakuga_stage_msl), "ps_main"};
#endif
    desc.continuous_time = continuous_time;
    desc.max_fps = max_fps;
    desc.num_samplers = 2u;
    desc.sampler_mirror_repeat = false;
    desc.enable_feedback = false;
    return desc;
}

etch::ShaderSurfaceCreateDesc sakuga_fx_shader_desc(bool continuous_time, float max_fps) noexcept {
    etch::ShaderSurfaceCreateDesc desc = {};
    desc.dxil = {g_sakuga_fx_dxil, sizeof(g_sakuga_fx_dxil), "ps_main"};
#ifdef PRISMT_HAS_FX_SPV
    desc.spirv = {g_sakuga_fx_spv, sizeof(g_sakuga_fx_spv), "ps_main"};
#endif
#ifdef PRISMT_HAS_FX_MSL
    desc.msl = {g_sakuga_fx_msl, sizeof(g_sakuga_fx_msl), "ps_main"};
#endif
    desc.continuous_time = continuous_time;
    desc.max_fps = max_fps;
    desc.num_samplers = 0u;
    desc.sampler_mirror_repeat = false;
    desc.enable_feedback = false;
    return desc;
}

}
