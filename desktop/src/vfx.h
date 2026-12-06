#pragma once

#include "theme.h"

#include <etch/etch.h>

#include <array>
#include <cstdint>

namespace prismt {

enum class SakugaBurstKind : uint8_t {
    ClickSpark = 0,
    SlashSwitch = 1,
    CommitImpact = 2,
    ExportFlash = 3,
    JobComplete = 4,
    ErrorShake = 5,
};

class SakugaFxEngine {
public:
    void init(etch::Context* ctx) noexcept;
    void shutdown(etch::Context* ctx) noexcept;

    void set_enabled(bool enabled) noexcept;
    bool enabled() const noexcept { return enabled_; }

    void set_reduced_motion(bool rm) noexcept;
    bool reduced_motion() const noexcept { return reduced_motion_; }

    void trigger(
        SakugaBurstKind kind,
        etch::Vec2 screen_pos,
        etch::Vec2 viewport_size,
        const MangaPalette& palette,
        const char* custom_sfx = nullptr) noexcept;

    // Advances active transient VFX; requests redraw ONLY while is_active() is true.
    void tick(float dt_seconds, etch::Context* ctx) noexcept;

    // Strictly false at rest -> guarantees 0% idle CPU & 0 idle redraws.
    bool is_active() const noexcept;

    // Damped horizontal/vertical camera micro-shake offset (zero at rest).
    etch::Vec2 shake_offset() const noexcept;

    // Draws subtle 45-degree comic drafting-board halftone ambience inside `bounds`.
    void render_paper_halftone(
        etch::Context* ctx,
        etch::Rect bounds,
        etch::Vec2 pan,
        float zoom,
        bool dark_mode) noexcept;

    // Draws fullscreen GPU shockwaves, radial speedlines (shuchusen), anime particles,
    // and rotated GPU Slug manga SFX callouts. Completely skipped when idle.
    void render_overlay(
        etch::Context* ctx,
        etch::Rect viewport,
        const MangaPalette& palette,
        const StudioFonts* fonts = nullptr) noexcept;

private:
    enum class ParticleShape : uint8_t {
        Star4 = 0,
        SlashShard = 1,
        InkDrop = 2,
        RingWave = 3,
    };

    struct Particle {
        ParticleShape shape = ParticleShape::Star4;
        etch::Vec2 pos = {};
        etch::Vec2 vel = {};
        float angle_rad = 0.0f;
        float angular_vel = 0.0f;
        float size_px = 8.0f;
        float aspect = 1.0f;
        float age = 0.0f;
        float life = 0.0f;
        float drag = 4.0f;
        etch::Color color = {};
        etch::Color outline = {};
    };

    struct SfxCallout {
        char text[36] = {};
        uint32_t text_len = 0u;
        etch::Vec2 pos = {};
        etch::Vec2 vel = {};
        float angle_rad = 0.0f;
        float base_size_px = 24.0f;
        float age = 0.0f;
        float life = 0.0f;
        etch::Color fill = {};
        etch::Color shadow = {};
    };

    static constexpr size_t kMaxParticles = 96u;
    static constexpr size_t kMaxSfx = 8u;

    void clear_active_() noexcept;
    float next_rand01_() noexcept;
    float rand_range_(float lo, float hi) noexcept;
    void spawn_particle_(const Particle& p) noexcept;
    void spawn_sfx_(
        const char* utf8,
        etch::Vec2 pos,
        float angle_rad,
        float base_size_px,
        float life,
        etch::Color fill,
        etch::Color shadow) noexcept;

    // Separate ShaderSurface instances so paper halftone and overlay shockwaves
    // can both evaluate cleanly in the same Etch frame (Etch caches 1 eval/frame/surface).
    etch::ShaderSurfaceId fx_shader_ = 0u;
    etch::ShaderSurfaceId paper_shader_ = 0u;

    bool enabled_ = true;
    bool reduced_motion_ = false;
    uint32_t rng_state_ = 0x5A1C0A1Bu;
    uint64_t fx_rev_ = 1u;

    // Paper halftone cache key (prevents redundant fragment passes on static frames).
    uint64_t paper_rev_ = 1u;
    uint32_t last_paper_w_ = 0u;
    uint32_t last_paper_h_ = 0u;
    float last_paper_pan_x_ = 0.0f;
    float last_paper_pan_y_ = 0.0f;
    float last_paper_zoom_ = 0.0f;
    bool last_paper_dark_ = false;

    // Shader shockwave state.
    etch::Vec2 shock_origin_uv_ = {0.5f, 0.5f};
    float shock_age_ = 0.0f;
    float shock_duration_ = 0.0f;
    float shock_peak_ = 0.0f;
    float shock_accent_mode_ = 0.0f;

    // Shader edge radial speedlines (shuchusen) state.
    float speedline_age_ = 0.0f;
    float speedline_duration_ = 0.0f;
    float speedline_peak_ = 0.0f;
    float speedline_seed_ = 1.0f;
    float speedline_accent_mode_ = 0.0f;

    // Micro camera shake state.
    float shake_age_ = 0.0f;
    float shake_duration_ = 0.0f;
    float shake_magnitude_ = 0.0f;

    std::array<Particle, kMaxParticles> particles_ = {};
    size_t particle_count_ = 0u;

    std::array<SfxCallout, kMaxSfx> sfx_ = {};
    size_t sfx_count_ = 0u;
};

// ============================================================================
// Reusable Manga / Zed Studio UI Controls
// ============================================================================

enum class ComicBtnStyle : uint8_t {
    Primary = 0,
    Secondary = 1,
    Accent = 2,
    Ghost = 3,
    Danger = 4,
};

bool comic_button(
    uint32_t elem_id,
    etch::Str label,
    uint16_t icon_id,
    ComicBtnStyle style,
    const MangaPalette& p,
    const StudioFonts& fonts,
    SakugaFxEngine* fx = nullptr,
    etch::Vec2 viewport = {},
    bool disabled = false,
    float height_px = 30.0f,
    etch::Str shortcut_hint = {}) noexcept;

bool comic_pill_tab(
    uint32_t tab_id,
    uint32_t hero_group_id,
    etch::Str label,
    uint16_t icon_id,
    bool active,
    const MangaPalette& p,
    const StudioFonts& fonts,
    int badge_count = -1) noexcept;

void comic_badge(
    etch::Str text,
    etch::Color bg,
    etch::Color fg,
    etch::Color border,
    const StudioFonts& fonts,
    uint16_t icon_id = etch::kInvalidIcon) noexcept;

void zed_section_header(
    etch::Str title,
    etch::Str meta,
    const MangaPalette& p,
    const StudioFonts& fonts,
    etch::Color accent_notch = {}) noexcept;

} // namespace prismt
