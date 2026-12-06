#include "vfx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace prismt {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

float clampf(float v, float lo, float hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

etch::Color scale_alpha(etch::Color c, float factor) noexcept {
    const float a = clampf(static_cast<float>(c.a) * factor, 0.0f, 255.0f);
    c.a = static_cast<uint8_t>(a + 0.5f);
    return c;
}

uint32_t clamp_surface_dim(float logical_px, uint32_t min_px, uint32_t max_px) noexcept {
    if (!std::isfinite(logical_px) || logical_px <= 0.0f) return min_px;
    const uint32_t px = static_cast<uint32_t>(std::lround(logical_px));
    return std::clamp(px, min_px, max_px);
}

// Builds a razor-sharp 4-point anime sakuga spark star polygon centered at `center`.
void build_star4_points(
    etch::Vec2 center,
    float outer_r,
    float inner_r,
    float angle_rad,
    etch::Vec2 out_pts[8]) noexcept
{
    const float ca = std::cos(angle_rad);
    const float sa = std::sin(angle_rad);
    for (int i = 0; i < 8; ++i) {
        const float theta = static_cast<float>(i) * (kPi * 0.25f);
        const float r = ((i & 1) == 0) ? outer_r : inner_r;
        const float lx = std::cos(theta) * r;
        const float ly = std::sin(theta) * r;
        out_pts[i] = {
            center.x + lx * ca - ly * sa,
            center.y + lx * sa + ly * ca,
        };
    }
}

// Builds a tapered diamond/slash shard polygon oriented along `angle_rad`.
void build_slash_shard_points(
    etch::Vec2 center,
    float half_len,
    float half_wid,
    float angle_rad,
    etch::Vec2 out_pts[4]) noexcept
{
    const float ca = std::cos(angle_rad);
    const float sa = std::sin(angle_rad);
    const etch::Vec2 local[4] = {
        {half_len * 1.15f, 0.0f},
        {-half_len * 0.15f, half_wid},
        {-half_len * 1.0f, 0.0f},
        {-half_len * 0.15f, -half_wid},
    };
    for (int i = 0; i < 4; ++i) {
        out_pts[i] = {
            center.x + local[i].x * ca - local[i].y * sa,
            center.y + local[i].x * sa + local[i].y * ca,
        };
    }
}

} // namespace

// ============================================================================
// SakugaFxEngine
// ============================================================================

void SakugaFxEngine::init(etch::Context* ctx) noexcept {
    if (!ctx) return;
    if (fx_shader_ == 0u) {
        fx_shader_ = etch::create_shader_surface(ctx, sakuga_fx_shader_desc(false, 60.0f));
    }
    if (paper_shader_ == 0u) {
        paper_shader_ = etch::create_shader_surface(ctx, sakuga_fx_shader_desc(false, 60.0f));
    }
    const etch::SystemPreferences prefs = etch::system_preferences(ctx);
    if (prefs.reduced_motion) {
        set_reduced_motion(true);
    }
}

void SakugaFxEngine::shutdown(etch::Context* ctx) noexcept {
    clear_active_();
    if (ctx) {
        if (fx_shader_ != 0u) {
            etch::destroy_shader_surface(ctx, fx_shader_);
        }
        if (paper_shader_ != 0u) {
            etch::destroy_shader_surface(ctx, paper_shader_);
        }
    }
    fx_shader_ = 0u;
    paper_shader_ = 0u;
}

void SakugaFxEngine::set_enabled(bool enabled) noexcept {
    enabled_ = enabled;
    if (!enabled_) {
        clear_active_();
    }
}

void SakugaFxEngine::set_reduced_motion(bool rm) noexcept {
    reduced_motion_ = rm;
    if (reduced_motion_) {
        clear_active_();
    }
}

void SakugaFxEngine::clear_active_() noexcept {
    particle_count_ = 0u;
    sfx_count_ = 0u;
    shock_age_ = 0.0f;
    shock_duration_ = 0.0f;
    shock_peak_ = 0.0f;
    speedline_age_ = 0.0f;
    speedline_duration_ = 0.0f;
    speedline_peak_ = 0.0f;
    shake_age_ = 0.0f;
    shake_duration_ = 0.0f;
    shake_magnitude_ = 0.0f;
}

float SakugaFxEngine::next_rand01_() noexcept {
    uint32_t x = rng_state_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state_ = x ? x : 0x5A1C0A1Bu;
    return static_cast<float>(rng_state_ & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

float SakugaFxEngine::rand_range_(float lo, float hi) noexcept {
    return lo + (hi - lo) * next_rand01_();
}

void SakugaFxEngine::spawn_particle_(const Particle& p) noexcept {
    if (particle_count_ < kMaxParticles) {
        particles_[particle_count_++] = p;
        return;
    }
    // Overwrite oldest particle to keep burst crisp without heap allocation.
    size_t oldest_idx = 0u;
    float max_norm_age = -1.0f;
    for (size_t i = 0u; i < kMaxParticles; ++i) {
        const float norm = (particles_[i].life > 1e-4f) ? (particles_[i].age / particles_[i].life) : 1.0f;
        if (norm > max_norm_age) {
            max_norm_age = norm;
            oldest_idx = i;
        }
    }
    particles_[oldest_idx] = p;
}

void SakugaFxEngine::spawn_sfx_(
    const char* utf8,
    etch::Vec2 pos,
    float angle_rad,
    float base_size_px,
    float life,
    etch::Color fill,
    etch::Color shadow) noexcept
{
    if (!utf8 || utf8[0] == '\0') return;
    SfxCallout c = {};
    const size_t raw_len = std::strlen(utf8);
    const size_t copy_len = std::min(raw_len, sizeof(c.text) - 1u);
    std::memcpy(c.text, utf8, copy_len);
    c.text[copy_len] = '\0';
    c.text_len = static_cast<uint32_t>(copy_len);
    c.pos = pos;
    c.vel = {rand_range_(-18.0f, 18.0f), -56.0f};
    c.angle_rad = angle_rad;
    c.base_size_px = base_size_px;
    c.age = 0.0f;
    c.life = life;
    c.fill = fill;
    c.shadow = shadow;

    if (sfx_count_ < kMaxSfx) {
        sfx_[sfx_count_++] = c;
    } else {
        size_t oldest_idx = 0u;
        float max_age = -1.0f;
        for (size_t i = 0u; i < kMaxSfx; ++i) {
            if (sfx_[i].age > max_age) {
                max_age = sfx_[i].age;
                oldest_idx = i;
            }
        }
        sfx_[oldest_idx] = c;
    }
}

void SakugaFxEngine::trigger(
    SakugaBurstKind kind,
    etch::Vec2 screen_pos,
    etch::Vec2 viewport_size,
    const MangaPalette& palette,
    const char* custom_sfx) noexcept
{
    if (!enabled_ || reduced_motion_) return;

    const float vp_w = (viewport_size.x > 1.0f) ? viewport_size.x : 1280.0f;
    const float vp_h = (viewport_size.y > 1.0f) ? viewport_size.y : 720.0f;
    const float u = clampf(screen_pos.x / vp_w, 0.02f, 0.98f);
    const float v = clampf(screen_pos.y / vp_h, 0.02f, 0.98f);

    const etch::Color ink_outline = palette.dark ? etch::Color::rgb_hex(0x0A081A) : palette.ink;
    const etch::Color bright_white = etch::Color::white();

    switch (kind) {
        case SakugaBurstKind::ClickSpark: {
            // Subtle, crisp sparks without flashing speedlines.
            for (int i = 0; i < 6; ++i) {
                const float theta = (static_cast<float>(i) / 6.0f) * kTwoPi + rand_range_(-0.28f, 0.28f);
                const float spd = rand_range_(90.0f, 185.0f);
                Particle p;
                p.shape = (i % 2 == 0) ? ParticleShape::Star4 : ParticleShape::SlashShard;
                p.pos = screen_pos;
                p.vel = {std::cos(theta) * spd, std::sin(theta) * spd};
                p.angle_rad = theta;
                p.angular_vel = rand_range_(-5.0f, 5.0f);
                p.size_px = rand_range_(5.0f, 8.5f);
                p.aspect = 2.6f;
                p.life = rand_range_(0.26f, 0.38f);
                p.drag = 6.2f;
                p.color = (i % 3 == 0) ? palette.impact : ((i % 3 == 1) ? palette.primary : palette.cyan);
                p.outline = ink_outline;
                spawn_particle_(p);
            }
            Particle ring;
            ring.shape = ParticleShape::RingWave;
            ring.pos = screen_pos;
            ring.size_px = 34.0f;
            ring.life = 0.28f;
            ring.color = palette.impact;
            ring.outline = ink_outline;
            spawn_particle_(ring);

            if (custom_sfx && custom_sfx[0] != '\0') {
                spawn_sfx_(custom_sfx, {screen_pos.x, screen_pos.y - 24.0f}, rand_range_(-0.14f, 0.14f),
                           18.0f, 0.65f, palette.impact, ink_outline);
            }
            break;
        }

        case SakugaBurstKind::SlashSwitch: {
            // Diagonal katana slash sparks + brief cyan/magenta edge speedlines + "シュッ!"
            const float slash_angle = -1.18f;
            for (int i = 0; i < 16; ++i) {
                const float spread = rand_range_(-0.42f, 0.42f);
                const float dir_sign = (i % 2 == 0) ? 1.0f : -1.0f;
                const float theta = slash_angle + spread + ((dir_sign < 0.0f) ? kPi : 0.0f);
                const float spd = rand_range_(180.0f, 430.0f);
                Particle p;
                p.shape = (i % 3 == 0) ? ParticleShape::Star4 : ParticleShape::SlashShard;
                p.pos = {
                    screen_pos.x + rand_range_(-24.0f, 24.0f),
                    screen_pos.y + rand_range_(-52.0f, 52.0f),
                };
                p.vel = {std::cos(theta) * spd, std::sin(theta) * spd};
                p.angle_rad = theta;
                p.angular_vel = (p.shape == ParticleShape::Star4) ? rand_range_(-7.0f, 7.0f) : 0.0f;
                p.size_px = rand_range_(8.0f, 15.0f);
                p.aspect = 3.8f;
                p.life = rand_range_(0.32f, 0.50f);
                p.drag = 5.4f;
                p.color = (i % 3 == 0) ? palette.cyan : ((i % 2 == 0) ? palette.impact : bright_white);
                p.outline = ink_outline;
                spawn_particle_(p);
            }

            shock_origin_uv_ = {u, v};
            shock_age_ = 0.0f;
            shock_duration_ = 0.40f;
            shock_peak_ = 0.68f;
            shock_accent_mode_ = 1.0f; // Cyan slash

            speedline_age_ = 0.0f;
            speedline_duration_ = 0.28f;
            speedline_peak_ = 0.48f;
            speedline_seed_ += 1.37f;
            speedline_accent_mode_ = 1.0f;

            spawn_sfx_(
                (custom_sfx && custom_sfx[0]) ? custom_sfx : "シュッ!",
                {screen_pos.x + 74.0f, screen_pos.y - 62.0f},
                -0.20f,
                28.0f,
                0.76f,
                palette.cyan,
                ink_outline);
            break;
        }

        case SakugaBurstKind::CommitImpact: {
            // High-impact comic burst: star4 + shards + ink drops + expanding ring + shockwave + speedlines + "ドン!"
            for (int i = 0; i < 24; ++i) {
                const float theta = (static_cast<float>(i) / 24.0f) * kTwoPi + rand_range_(-0.15f, 0.15f);
                const float spd = rand_range_(160.0f, 460.0f);
                Particle p;
                if (i % 4 == 0) {
                    p.shape = ParticleShape::Star4;
                    p.size_px = rand_range_(9.0f, 16.0f);
                    p.color = palette.impact;
                } else if (i % 4 == 1 || i % 4 == 2) {
                    p.shape = ParticleShape::SlashShard;
                    p.size_px = rand_range_(9.0f, 17.0f);
                    p.aspect = 3.4f;
                    p.color = (i % 2 == 0) ? palette.primary : palette.impact;
                } else {
                    p.shape = ParticleShape::InkDrop;
                    p.size_px = rand_range_(4.0f, 7.5f);
                    p.color = palette.ink;
                }
                p.pos = screen_pos;
                p.vel = {std::cos(theta) * spd, std::sin(theta) * spd};
                p.angle_rad = theta;
                p.angular_vel = (p.shape == ParticleShape::Star4) ? rand_range_(-6.0f, 6.0f) : 0.0f;
                p.life = rand_range_(0.36f, 0.62f);
                p.drag = 4.6f;
                p.outline = ink_outline;
                spawn_particle_(p);
            }

            Particle ring_inner;
            ring_inner.shape = ParticleShape::RingWave;
            ring_inner.pos = screen_pos;
            ring_inner.size_px = 96.0f;
            ring_inner.life = 0.42f;
            ring_inner.color = palette.impact;
            ring_inner.outline = ink_outline;
            spawn_particle_(ring_inner);

            shock_origin_uv_ = {u, v};
            shock_age_ = 0.0f;
            shock_duration_ = 0.48f;
            shock_peak_ = 0.92f;
            shock_accent_mode_ = 0.0f; // Sakuga magenta

            speedline_age_ = 0.0f;
            speedline_duration_ = 0.36f;
            speedline_peak_ = 0.72f;
            speedline_seed_ += 2.13f;
            speedline_accent_mode_ = 0.0f;

            shake_age_ = 0.0f;
            shake_duration_ = 0.18f;
            shake_magnitude_ = 3.5f;

            spawn_sfx_(
                (custom_sfx && custom_sfx[0]) ? custom_sfx : "ドン!",
                {screen_pos.x + 84.0f, screen_pos.y - 68.0f},
                -0.16f,
                34.0f,
                0.86f,
                palette.impact,
                ink_outline);
            break;
        }

        case SakugaBurstKind::ExportFlash: {
            // Radiant cyan/white export glint + speedlines + "ピカッ!"
            for (int i = 0; i < 18; ++i) {
                const float theta = (static_cast<float>(i) / 18.0f) * kTwoPi + rand_range_(-0.18f, 0.18f);
                const float spd = rand_range_(140.0f, 360.0f);
                Particle p;
                p.shape = (i % 2 == 0) ? ParticleShape::Star4 : ParticleShape::SlashShard;
                p.pos = screen_pos;
                p.vel = {std::cos(theta) * spd, std::sin(theta) * spd};
                p.angle_rad = theta;
                p.angular_vel = rand_range_(-5.0f, 5.0f);
                p.size_px = rand_range_(8.0f, 15.0f);
                p.aspect = 3.0f;
                p.life = rand_range_(0.35f, 0.56f);
                p.drag = 4.4f;
                p.color = (i % 3 == 0) ? palette.cyan : ((i % 3 == 1) ? palette.emerald : palette.primary);
                p.outline = ink_outline;
                spawn_particle_(p);
            }

            Particle ring;
            ring.shape = ParticleShape::RingWave;
            ring.pos = screen_pos;
            ring.size_px = 110.0f;
            ring.life = 0.44f;
            ring.color = palette.cyan;
            ring.outline = ink_outline;
            spawn_particle_(ring);

            shock_origin_uv_ = {u, v};
            shock_age_ = 0.0f;
            shock_duration_ = 0.46f;
            shock_peak_ = 0.85f;
            shock_accent_mode_ = 1.0f; // Cyan

            speedline_age_ = 0.0f;
            speedline_duration_ = 0.34f;
            speedline_peak_ = 0.62f;
            speedline_seed_ += 3.09f;
            speedline_accent_mode_ = 1.0f;

            spawn_sfx_(
                (custom_sfx && custom_sfx[0]) ? custom_sfx : "ピカッ!",
                {screen_pos.x, screen_pos.y - 34.0f},
                0.12f,
                28.0f,
                0.84f,
                palette.cyan,
                ink_outline);
            break;
        }

        case SakugaBurstKind::JobComplete: {
            // Celebratory emerald/magenta/gold burst + speedlines + "完了!"
            for (int i = 0; i < 28; ++i) {
                const float theta = (static_cast<float>(i) / 28.0f) * kTwoPi + rand_range_(-0.14f, 0.14f);
                const float spd = rand_range_(170.0f, 480.0f);
                Particle p;
                p.shape = (i % 3 == 0) ? ParticleShape::Star4
                        : ((i % 3 == 1) ? ParticleShape::SlashShard : ParticleShape::InkDrop);
                p.pos = screen_pos;
                p.vel = {std::cos(theta) * spd, std::sin(theta) * spd - 35.0f};
                p.angle_rad = theta;
                p.angular_vel = rand_range_(-6.5f, 6.5f);
                p.size_px = (p.shape == ParticleShape::InkDrop) ? rand_range_(4.5f, 7.5f) : rand_range_(9.0f, 16.0f);
                p.aspect = 3.2f;
                p.life = rand_range_(0.40f, 0.68f);
                p.drag = 4.2f;
                if (i % 4 == 0) p.color = palette.impact;
                else if (i % 4 == 1) p.color = palette.cyan;
                else if (i % 4 == 2) p.color = palette.emerald;
                else p.color = palette.amber;
                p.outline = ink_outline;
                spawn_particle_(p);
            }

            Particle ring;
            ring.shape = ParticleShape::RingWave;
            ring.pos = screen_pos;
            ring.size_px = 130.0f;
            ring.life = 0.48f;
            ring.color = palette.emerald;
            ring.outline = ink_outline;
            spawn_particle_(ring);

            shock_origin_uv_ = {u, v};
            shock_age_ = 0.0f;
            shock_duration_ = 0.52f;
            shock_peak_ = 0.90f;
            shock_accent_mode_ = 0.0f; // Magenta shockwave

            speedline_age_ = 0.0f;
            speedline_duration_ = 0.40f;
            speedline_peak_ = 0.78f;
            speedline_seed_ += 4.21f;
            speedline_accent_mode_ = 0.0f;

            spawn_sfx_(
                (custom_sfx && custom_sfx[0]) ? custom_sfx : "完了!",
                {screen_pos.x, screen_pos.y - 38.0f},
                -0.10f,
                32.0f,
                0.92f,
                palette.emerald,
                ink_outline);
            break;
        }

        case SakugaBurstKind::ErrorShake: {
            // Crisp amber/danger warning impact + micro-shake + "バシッ!" (no radial speedlines).
            for (int i = 0; i < 12; ++i) {
                const float theta = (static_cast<float>(i) / 12.0f) * kTwoPi + rand_range_(-0.2f, 0.2f);
                const float spd = rand_range_(120.0f, 280.0f);
                Particle p;
                p.shape = (i % 2 == 0) ? ParticleShape::SlashShard : ParticleShape::InkDrop;
                p.pos = screen_pos;
                p.vel = {std::cos(theta) * spd, std::sin(theta) * spd};
                p.angle_rad = theta;
                p.size_px = rand_range_(6.0f, 11.0f);
                p.aspect = 2.8f;
                p.life = rand_range_(0.28f, 0.44f);
                p.drag = 5.8f;
                p.color = (i % 2 == 0) ? palette.danger : palette.amber;
                p.outline = ink_outline;
                spawn_particle_(p);
            }

            shock_origin_uv_ = {u, v};
            shock_age_ = 0.0f;
            shock_duration_ = 0.34f;
            shock_peak_ = 0.65f;
            shock_accent_mode_ = 2.0f; // Amber warning shockwave

            shake_age_ = 0.0f;
            shake_duration_ = 0.26f;
            shake_magnitude_ = 7.0f;

            spawn_sfx_(
                (custom_sfx && custom_sfx[0]) ? custom_sfx : "バシッ!",
                {screen_pos.x, screen_pos.y - 30.0f},
                0.16f,
                26.0f,
                0.78f,
                palette.danger,
                ink_outline);
            break;
        }
    }

    ++fx_rev_;
}

void SakugaFxEngine::tick(float dt_seconds, etch::Context* ctx) noexcept {
    if (!enabled_ || reduced_motion_) {
        clear_active_();
        return;
    }

    const float dt = (std::isfinite(dt_seconds) && dt_seconds > 0.0f) ? dt_seconds : 0.0f;
    if (dt > 0.0f) {
        // Advance particles with frame-rate-independent analytic exponential drag.
        size_t dst = 0u;
        for (size_t i = 0u; i < particle_count_; ++i) {
            Particle& p = particles_[i];
            p.age += dt;
            if (p.age >= p.life) continue;

            if (p.shape != ParticleShape::RingWave) {
                const float k = (p.drag > 0.01f) ? p.drag : 0.01f;
                const float decay = std::exp(-k * dt);
                const float disp_scale = (1.0f - decay) / k;
                p.pos.x += p.vel.x * disp_scale;
                p.pos.y += p.vel.y * disp_scale;
                p.vel.x *= decay;
                p.vel.y *= decay;
                if (p.shape == ParticleShape::InkDrop) {
                    p.vel.y += 260.0f * dt; // Subtle comic ink gravity.
                }
                p.angle_rad += p.angular_vel * dt;
            }
            if (dst != i) particles_[dst] = p;
            ++dst;
        }
        particle_count_ = dst;

        // Advance manga SFX callouts.
        size_t sfx_dst = 0u;
        for (size_t i = 0u; i < sfx_count_; ++i) {
            SfxCallout& c = sfx_[i];
            c.age += dt;
            if (c.age >= c.life) continue;
            const float decay = std::exp(-3.8f * dt);
            const float disp_scale = (1.0f - decay) / 3.8f;
            c.pos.x += c.vel.x * disp_scale;
            c.pos.y += c.vel.y * disp_scale;
            c.vel.x *= decay;
            c.vel.y *= decay;
            if (sfx_dst != i) sfx_[sfx_dst] = c;
            ++sfx_dst;
        }
        sfx_count_ = sfx_dst;

        // Advance shader shockwave.
        if (shock_duration_ > 0.0f) {
            shock_age_ += dt;
            if (shock_age_ >= shock_duration_) {
                shock_age_ = 0.0f;
                shock_duration_ = 0.0f;
                shock_peak_ = 0.0f;
            }
            ++fx_rev_;
        }

        // Advance shader radial speedlines.
        if (speedline_duration_ > 0.0f) {
            speedline_age_ += dt;
            if (speedline_age_ >= speedline_duration_) {
                speedline_age_ = 0.0f;
                speedline_duration_ = 0.0f;
                speedline_peak_ = 0.0f;
            }
            ++fx_rev_;
        }

        // Advance camera micro-shake.
        if (shake_duration_ > 0.0f) {
            shake_age_ += dt;
            if (shake_age_ >= shake_duration_) {
                shake_age_ = 0.0f;
                shake_duration_ = 0.0f;
                shake_magnitude_ = 0.0f;
            }
        }
    }

    // Strict zero idle CPU invariant: ONLY request redraw while effects are alive.
    if (is_active() && ctx) {
        etch::request_redraw(ctx);
    }
}

bool SakugaFxEngine::is_active() const noexcept {
    if (!enabled_ || reduced_motion_) return false;
    return particle_count_ > 0u ||
           sfx_count_ > 0u ||
           (shock_duration_ > 0.0f && shock_age_ < shock_duration_) ||
           (speedline_duration_ > 0.0f && speedline_age_ < speedline_duration_) ||
           (shake_duration_ > 0.0f && shake_age_ < shake_duration_);
}

etch::Vec2 SakugaFxEngine::shake_offset() const noexcept {
    if (!enabled_ || reduced_motion_ || shake_duration_ <= 0.0f || shake_age_ >= shake_duration_) {
        return {0.0f, 0.0f};
    }
    const float t = clampf(shake_age_ / shake_duration_, 0.0f, 1.0f);
    const float env = (1.0f - t) * (1.0f - t) * shake_magnitude_;
    return {
        std::sin(shake_age_ * 78.0f) * env,
        std::cos(shake_age_ * 63.0f) * env * 0.45f,
    };
}

void SakugaFxEngine::render_paper_halftone(
    etch::Context* ctx,
    etch::Rect bounds,
    etch::Vec2 pan,
    float zoom,
    bool dark_mode) noexcept
{
    if (!ctx || paper_shader_ == 0u || bounds.w <= 1.0f || bounds.h <= 1.0f) return;

    const uint32_t surf_w = clamp_surface_dim(bounds.w, 64u, 2048u);
    const uint32_t surf_h = clamp_surface_dim(bounds.h, 64u, 2048u);
    const float clamped_zoom = clampf(zoom, 0.25f, 4.0f);
    const bool changed = (surf_w != last_paper_w_) ||
                         (surf_h != last_paper_h_) ||
                         (std::fabs(pan.x - last_paper_pan_x_) > 0.25f) ||
                         (std::fabs(pan.y - last_paper_pan_y_) > 0.25f) ||
                         (std::fabs(clamped_zoom - last_paper_zoom_) > 0.005f) ||
                         (dark_mode != last_paper_dark_);
    if (changed) {
        last_paper_w_ = surf_w;
        last_paper_h_ = surf_h;
        last_paper_pan_x_ = pan.x;
        last_paper_pan_y_ = pan.y;
        last_paper_zoom_ = clamped_zoom;
        last_paper_dark_ = dark_mode;
        ++paper_rev_;
    }

    etch::ShaderSurfaceEvalDesc eval = {};
    eval.width = surf_w;
    eval.height = surf_h;
    eval.revision = paper_rev_;
    eval.enabled = true;
    // params[0]: no shockwave, params[1]: no speedlines + light_mode, params[2]: subtle paper halftone
    eval.params[0] = {0.5f, 0.5f, 0.0f, 0.0f};
    eval.params[1] = {0.0f, 0.0f, 0.0f, dark_mode ? 0.0f : 1.0f};
    eval.params[2] = {dark_mode ? 0.10f : 0.12f, pan.x, pan.y, clamped_zoom};
    eval.params[3] = {0.0f, 0.0f, 0.0f, 0.0f};

    SDL_GPUTexture* tex = etch::eval_shader_surface(ctx, paper_shader_, eval);
    if (tex) {
        etch::draw_image({
            .texture = tex,
            .rect = bounds,
            .tint = etch::Color::white(),
            .foreground = false,
        });
    }
}

void SakugaFxEngine::render_overlay(
    etch::Context* ctx,
    etch::Rect viewport,
    const MangaPalette& palette,
    const StudioFonts* fonts) noexcept
{
    if (!ctx || !is_active() || viewport.w <= 1.0f || viewport.h <= 1.0f) {
        return;
    }

    const float shock_t = (shock_duration_ > 0.0f) ? clampf(shock_age_ / shock_duration_, 0.0f, 1.0f) : 0.0f;
    const float shock_intensity = (shock_duration_ > 0.0f && shock_age_ < shock_duration_)
        ? shock_peak_ * (1.0f - shock_t * 0.65f)
        : 0.0f;

    const float speed_t = (speedline_duration_ > 0.0f) ? clampf(speedline_age_ / speedline_duration_, 0.0f, 1.0f) : 0.0f;
    // Sharp punch-in then crisp exponential decay for authentic anime impact frames.
    const float speed_env = (speed_t < 0.16f) ? (speed_t / 0.16f) : std::pow(1.0f - (speed_t - 0.16f) / 0.84f, 1.6f);
    const float speed_intensity = (speedline_duration_ > 0.0f && speedline_age_ < speedline_duration_)
        ? speedline_peak_ * clampf(speed_env, 0.0f, 1.0f)
        : 0.0f;

    etch::begin_box({
        .id = etch::id("prismt_sakuga_fx_overlay"),
        .width = etch::Sizing::fixed(viewport.w),
        .height = etch::Sizing::fixed(viewport.h),
        .z_index = 240,
        .pointer_passthrough = true,
        .hitbox_behavior = etch::HitboxBehavior::Passthrough,
        .position_mode = etch::PositionMode::Fixed,
        .insets = etch::Insets::trbl(viewport.y, 0.0f, 0.0f, viewport.x,
                                     etch::InsetFlag_Left | etch::InsetFlag_Top),
    });

    // 1. Fullscreen HLSL shockwave + radial speedlines (SKIPPED completely when both are 0!).
    if (fx_shader_ != 0u && (shock_intensity > 0.001f || speed_intensity > 0.001f)) {
        const uint32_t surf_w = clamp_surface_dim(viewport.w, 64u, 2048u);
        const uint32_t surf_h = clamp_surface_dim(viewport.h, 64u, 2048u);
        etch::ShaderSurfaceEvalDesc eval = {};
        eval.width = surf_w;
        eval.height = surf_h;
        eval.revision = fx_rev_;
        eval.enabled = true;
        eval.params[0] = {shock_origin_uv_.x, shock_origin_uv_.y, shock_t, shock_intensity};
        eval.params[1] = {
            speed_intensity,
            speedline_seed_,
            (shock_intensity > 0.001f) ? shock_accent_mode_ : speedline_accent_mode_,
            palette.dark ? 0.0f : 1.0f,
        };
        eval.params[2] = {0.0f, 0.0f, 0.0f, 1.0f};
        eval.params[3] = {0.0f, 0.0f, 0.0f, 0.0f};

        SDL_GPUTexture* fx_tex = etch::eval_shader_surface(ctx, fx_shader_, eval);
        if (fx_tex) {
            etch::draw_image({
                .texture = fx_tex,
                .rect = {0.0f, 0.0f, viewport.w, viewport.h},
                .tint = etch::Color::white(),
                .foreground = true,
            });
        }
    }

    // 2. Foreground GPU vector particles (rings, 4-point sakuga stars, tapered slash shards, ink drops).
    for (size_t i = 0u; i < particle_count_; ++i) {
        const Particle& p = particles_[i];
        const float t = clampf(p.age / std::max(p.life, 1e-4f), 0.0f, 1.0f);
        const float fade = 1.0f - t * t;
        const etch::Vec2 local_pos = {p.pos.x - viewport.x, p.pos.y - viewport.y};

        switch (p.shape) {
            case ParticleShape::RingWave: {
                const float ease_out = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
                const float radius = 8.0f + ease_out * p.size_px;
                const float thick = std::max(1.2f, (1.0f - t) * 4.2f);
                etch::draw_ring({
                    .center = local_pos,
                    .radius = radius,
                    .thickness = thick,
                    .color = scale_alpha(p.color, fade * 0.92f),
                    .glow_color = scale_alpha(p.color, fade * 0.45f),
                    .glow_px = 5.0f * (1.0f - t),
                    .round_caps = false,
                    .foreground = true,
                });
                etch::draw_ring({
                    .center = local_pos,
                    .radius = radius + thick * 0.7f,
                    .thickness = 1.15f,
                    .color = scale_alpha(p.outline, fade * 0.75f),
                    .round_caps = false,
                    .foreground = true,
                });
                break;
            }
            case ParticleShape::Star4: {
                const float scale_env = (t < 0.18f) ? (0.4f + (t / 0.18f) * 0.75f) : (1.15f * (1.0f - (t - 0.18f) / 0.82f));
                const float outer_r = std::max(2.0f, p.size_px * scale_env);
                const float inner_r = outer_r * 0.28f;
                etch::Vec2 pts[8];
                build_star4_points(local_pos, outer_r, inner_r, p.angle_rad, pts);
                etch::draw_filled_polygon({
                    .points = pts,
                    .fill = scale_alpha(p.color, fade),
                    .stroke_color = scale_alpha(p.outline, fade * 0.9f),
                    .stroke_width = 1.2f,
                    .foreground = true,
                });
                break;
            }
            case ParticleShape::SlashShard: {
                const float shrink = 1.0f - t * 0.72f;
                const float half_len = std::max(2.5f, p.size_px * shrink);
                const float half_wid = std::max(1.2f, (p.size_px / std::max(p.aspect, 1.0f)) * shrink);
                etch::Vec2 pts[4];
                build_slash_shard_points(local_pos, half_len, half_wid, p.angle_rad, pts);
                etch::draw_filled_polygon({
                    .points = pts,
                    .fill = scale_alpha(p.color, fade),
                    .stroke_color = scale_alpha(p.outline, fade * 0.85f),
                    .stroke_width = 1.0f,
                    .foreground = true,
                });
                break;
            }
            case ParticleShape::InkDrop: {
                const float sz = std::max(2.0f, p.size_px * (1.0f - t * 0.6f));
                etch::draw_rect({
                    .rect = {local_pos.x - sz * 0.5f, local_pos.y - sz * 0.5f, sz, sz * 1.25f},
                    .fill = scale_alpha(p.color, fade * 0.95f),
                    .radius = etch::Corners::all(sz * 0.5f),
                    .foreground = true,
                    .angle_rad = p.angle_rad,
                });
                break;
            }
        }
    }

    // 3. Rotated GPU Slug manga SFX callouts with bold comic offset shadow!
    const uint16_t sfx_font = (fonts && etch::is_font_loaded(ctx, fonts->bold)) ? fonts->bold : etch::kFontBold;
    for (size_t i = 0u; i < sfx_count_; ++i) {
        const SfxCallout& c = sfx_[i];
        const float t = clampf(c.age / std::max(c.life, 1e-4f), 0.0f, 1.0f);
        // Overshoot anime pop-in (0..0.14), crisp hold (0.14..0.68), smooth dissolve (0.68..1.0).
        float pop_scale = 1.0f;
        if (t < 0.14f) {
            const float u = t / 0.14f;
            pop_scale = 0.55f + 0.65f * std::sin(u * (kPi * 0.68f));
        } else if (t < 0.26f) {
            const float u = (t - 0.14f) / 0.12f;
            pop_scale = 1.15f - 0.15f * u;
        }
        const float opacity = (t < 0.65f) ? 1.0f : clampf(1.0f - (t - 0.65f) / 0.35f, 0.0f, 1.0f);
        if (opacity <= 0.01f) continue;

        const etch::Str sfx_str{c.text, c.text_len, false};
        const etch::Vec2 measured = etch::measure_text(sfx_str, sfx_font, c.base_size_px, 1.5f);
        const float box_w = std::max(72.0f, measured.x + 40.0f);
        const float box_h = std::max(44.0f, measured.y + 26.0f);
        const float lx = (c.pos.x - viewport.x) - box_w * 0.5f;
        const float ly = (c.pos.y - viewport.y) - box_h * 0.5f;

        etch::push_layer({
            .opacity = opacity,
            .scale = {pop_scale, pop_scale},
            .pivot_norm = {0.5f, 0.5f},
            .rotation_rad = c.angle_rad,
        });
        etch::begin_box({
            .id = etch::id_index(etch::id("prismt_sfx_callout"), static_cast<uint32_t>(i)),
            .width = etch::Sizing::fixed(box_w),
            .height = etch::Sizing::fixed(box_h),
            .z_index = 250,
            .pointer_passthrough = true,
            .hitbox_behavior = etch::HitboxBehavior::Passthrough,
            .position_mode = etch::PositionMode::Fixed,
            .insets = etch::Insets::trbl(viewport.y + ly, 0.0f, 0.0f, viewport.x + lx,
                                         etch::InsetFlag_Left | etch::InsetFlag_Top),
        });
        const etch::Vec2 center = {box_w * 0.5f, box_h * 0.5f};
        const etch::Color halo_col = palette.dark ? etch::Color::rgb_hex(0x100E24) : etch::Color::white();
        // Hard comic sticker drop shadow behind SFX letters.
        etch::draw_text({
            .text = sfx_str,
            .pos = {center.x + 3.5f, center.y + 3.5f},
            .font_id = sfx_font,
            .size = c.base_size_px,
            .color = c.shadow,
            .letter_spacing = 1.5f,
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .foreground = true,
        });
        // Crisp 4-way sticker outline halo for unmistakable legibility over screentone/sparks.
        constexpr etch::Vec2 kHaloOffs[4] = {{-2.0f, 0.0f}, {2.0f, 0.0f}, {0.0f, -2.0f}, {0.0f, 2.0f}};
        for (const etch::Vec2 off : kHaloOffs) {
            etch::draw_text({
                .text = sfx_str,
                .pos = {center.x + off.x, center.y + off.y},
                .font_id = sfx_font,
                .size = c.base_size_px,
                .color = halo_col,
                .letter_spacing = 1.5f,
                .align_x = etch::AlignX::Center,
                .align_y = etch::AlignY::Center,
                .foreground = true,
            });
        }
        // Double-struck bold comic fill so Kana/Kanji SFX pop with anime brushwork weight!
        etch::draw_text({
            .text = sfx_str,
            .pos = {center.x + 0.7f, center.y},
            .font_id = sfx_font,
            .size = c.base_size_px,
            .color = c.fill,
            .letter_spacing = 1.5f,
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .foreground = true,
        });
        etch::draw_text({
            .text = sfx_str,
            .pos = center,
            .font_id = sfx_font,
            .size = c.base_size_px,
            .color = c.fill,
            .letter_spacing = 1.5f,
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .foreground = true,
        });
        etch::end_box();
        etch::pop_layer();
    }

    etch::end_box();
}

// ============================================================================
// Reusable Manga / Zed Studio UI Controls
// ============================================================================

bool comic_button(
    uint32_t elem_id,
    etch::Str label,
    uint16_t icon_id,
    ComicBtnStyle style,
    const MangaPalette& p,
    const StudioFonts& fonts,
    SakugaFxEngine* fx,
    etch::Vec2 viewport,
    bool disabled,
    float height_px,
    etch::Str shortcut_hint) noexcept
{
    const bool is_hovered = !disabled && etch::hovered(elem_id);
    const bool is_pressed = !disabled && etch::pressed(elem_id);
    const bool is_focused = !disabled && etch::focused(elem_id);

    if (is_hovered) {
        etch::set_cursor(etch::Cursor::Hand);
    } else if (disabled && etch::hovered(elem_id)) {
        etch::set_cursor(etch::Cursor::NotAllowed);
    }

    // Bouncy spring squash-and-stretch impulse on click.
    const uint32_t spring_id = etch::id_index(elem_id, 0x5A1C01u);
    const float squash = etch::spring(spring_id, 1.0f, 1.0f, etch::SpringSpec::bouncy());

    etch::Color bg = p.surface;
    etch::Color hover_bg = p.subtle_tint;
    etch::Color fg = p.ink;
    etch::Color border = p.dark ? p.border_strong : p.ink;
    float border_w = 1.5f;
    bool has_offset_shadow = true;

    switch (style) {
        case ComicBtnStyle::Primary:
            bg = p.primary;
            hover_bg = p.primary_hover;
            fg = etch::Color::white();
            border = p.dark ? p.primary_hover : p.ink;
            break;
        case ComicBtnStyle::Secondary:
            bg = p.surface;
            hover_bg = p.subtle_tint;
            fg = p.ink;
            border = p.dark ? p.border_strong : p.ink;
            break;
        case ComicBtnStyle::Accent:
            bg = p.impact;
            hover_bg = etch::Color::lerp_oklab(p.impact, etch::Color::white(), 0.12f);
            fg = etch::Color::white();
            border = p.dark ? p.impact : p.ink;
            break;
        case ComicBtnStyle::Ghost:
            bg = etch::Color::transparent();
            hover_bg = p.subtle_tint;
            fg = is_hovered ? p.ink : p.ink_secondary;
            border = is_hovered ? p.border_strong : etch::Color::transparent();
            border_w = is_hovered ? 1.0f : 0.0f;
            has_offset_shadow = false;
            break;
        case ComicBtnStyle::Danger:
            bg = p.danger;
            hover_bg = etch::Color::lerp_oklab(p.danger, etch::Color::black(), 0.14f);
            fg = etch::Color::white();
            border = p.dark ? p.danger : p.ink;
            break;
    }

    if (disabled) {
        bg = etch::Color::lerp_oklab(p.canvas, p.chrome, 0.55f);
        hover_bg = bg;
        fg = p.ink_muted;
        border = p.border;
        has_offset_shadow = false;
    }

    const bool has_label = (label.chars != nullptr && label.length > 0u);
    const bool has_icon = (icon_id != etch::kInvalidIcon);
    const bool has_hint = (shortcut_hint.chars != nullptr && shortcut_hint.length > 0u);
    const float pad_x = has_label ? 12.0f : 8.0f;

    etch::BoxDesc box = {};
    box.id = elem_id;
    box.axis = etch::Axis::Row;
    box.width = etch::Sizing::fit();
    box.height = etch::Sizing::fixed(height_px);
    box.padding = etch::Padding::xy(pad_x, 0.0f);
    box.gap = 6.0f;
    box.align_x = etch::AlignX::Center;
    box.align_y = etch::AlignY::Center;
    box.background = bg;
    box.hover_background = hover_bg;
    box.border_color = is_focused ? p.impact : border;
    box.border_width = is_focused ? 2.0f : border_w;
    box.radius = etch::Corners::all(8.0f);
    box.continuous_corners = true;
    box.focusable = !disabled;
    box.hover_scale = disabled ? 1.0f : 1.02f;
    box.press_scale = disabled ? 1.0f : 0.96f;
    box.transition = etch::SpringSpec::snappy();
    box.opacity = disabled ? 0.65f : 1.0f;

    if (has_offset_shadow) {
        const float off = is_pressed ? 1.0f : 3.0f;
        box.shadow_count = 1u;
        box.shadows[0] = etch::ShadowLayer{
            .offset = {off, off},
            .blur_px = 0.0f,
            .spread_px = 0.0f,
            .color = p.offset_shadow,
            .inset = false,
        };
    }

    const bool use_squash = (std::fabs(squash - 1.0f) > 0.002f);
    if (use_squash) {
        const float sx = clampf(squash, 0.88f, 1.12f);
        const float sy = clampf(2.0f - sx, 0.88f, 1.12f);
        etch::push_layer({.scale = {sx, sy}, .pivot_norm = {0.5f, 0.5f}});
    }

    etch::begin_box(box);
    if (has_icon) {
        etch::icon({
            .icon_id = icon_id,
            .size_px = 14.0f,
            .color = fg,
        });
    }
    if (has_label) {
        etch::text(label, {
            .color = fg,
            .font_size_px = 12.5f,
            .font_id = (style == ComicBtnStyle::Ghost) ? fonts.sans : fonts.bold,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }
    if (has_hint) {
        const etch::Color hint_bg = (style == ComicBtnStyle::Secondary || style == ComicBtnStyle::Ghost)
            ? p.chrome
            : etch::Color::rgba8(255, 255, 255, 42);
        const etch::Color hint_fg = (style == ComicBtnStyle::Secondary || style == ComicBtnStyle::Ghost)
            ? p.ink_muted
            : etch::Color::rgba8(255, 255, 255, 225);
        etch::begin_box({
            .padding = etch::Padding::xy(5.0f, 1.0f),
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .background = hint_bg,
            .border_color = (style == ComicBtnStyle::Secondary || style == ComicBtnStyle::Ghost)
                ? p.border
                : etch::Color::rgba8(255, 255, 255, 70),
            .border_width = 1.0f,
            .radius = etch::Corners::all(4.0f),
        });
        etch::text(shortcut_hint, {
            .color = hint_fg,
            .font_size_px = 10.0f,
            .font_id = fonts.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
        etch::end_box();
    }
    etch::end_box();

    if (use_squash) {
        etch::pop_layer();
    }

    const bool activated = !disabled &&
        (etch::clicked(elem_id) ||
         (is_focused && (etch::consume_key_pressed(13u /* Return */) || etch::consume_key_pressed(32u /* Space */))));

    if (activated) {
        etch::spring_impulse(spring_id, -3.4f);
        if (fx) {
            const etch::Rect b = etch::element_bounds(elem_id);
            const etch::Vec2 center = (b.w > 0.0f && b.h > 0.0f)
                ? etch::Vec2{b.x + b.w * 0.5f, b.y + b.h * 0.5f}
                : etch::pointer_pos();
            if (std::isfinite(center.x) && std::isfinite(center.y)) {
                fx->trigger(SakugaBurstKind::ClickSpark, center, viewport, p);
            }
        }
    }

    return activated;
}

bool comic_pill_tab(
    uint32_t tab_id,
    uint32_t hero_group_id,
    etch::Str label,
    uint16_t icon_id,
    bool active,
    const MangaPalette& p,
    const StudioFonts& fonts,
    int badge_count) noexcept
{
    const bool is_hovered = etch::hovered(tab_id);
    if (is_hovered) {
        etch::set_cursor(etch::Cursor::Hand);
    }

    etch::begin_box({
        .id = tab_id,
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(28.0f),
        .padding = etch::Padding::xy(10.0f, 0.0f),
        .gap = 6.0f,
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = active ? etch::Color::transparent()
                             : (is_hovered ? with_alpha(p.subtle_tint, 180u) : etch::Color::transparent()),
        .radius = etch::Corners::all(7.0f),
        .focusable = true,
        .continuous_corners = true,
        .press_scale = 0.97f,
        .transition = etch::SpringSpec::snappy(),
    });

    // Shared-element hero pill background glides cleanly across sibling tabs in `hero_group_id`!
    if (active) {
        etch::BoxDesc pill = {};
        pill.id = etch::id_index(tab_id, 0x7AB1u);
        pill.width = etch::Sizing::grow();
        pill.height = etch::Sizing::grow();
        pill.background = p.surface;
        pill.border_color = p.dark ? p.primary : p.ink;
        pill.border_width = 1.5f;
        pill.radius = etch::Corners::all(7.0f);
        pill.continuous_corners = true;
        pill.hero_id = hero_group_id;
        pill.transition = etch::SpringSpec::snappy();
        pill.z_index = -1;
        pill.position_mode = etch::PositionMode::Absolute;
        pill.insets = etch::Insets::all(0.0f);
        pill.hitbox_behavior = etch::HitboxBehavior::Passthrough;
        pill.shadow_count = 1u;
        pill.shadows[0] = etch::ShadowLayer{
            .offset = {2.0f, 2.0f},
            .blur_px = 0.0f,
            .spread_px = 0.0f,
            .color = p.offset_shadow,
            .inset = false,
        };
        etch::box(pill);
    }

    const etch::Color fg = active ? p.ink : (is_hovered ? p.ink : p.ink_muted);
    if (icon_id != etch::kInvalidIcon) {
        etch::icon({
            .icon_id = icon_id,
            .size_px = 13.0f,
            .color = active ? p.primary : fg,
        });
    }
    if (label.chars && label.length > 0u) {
        etch::text(label, {
            .color = fg,
            .font_size_px = 12.0f,
            .font_id = active ? fonts.bold : fonts.sans,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }
    if (badge_count >= 0) {
        char buf[24] = {};
        const int n = std::snprintf(buf, sizeof(buf), "%d", badge_count);
        if (n > 0) {
            const etch::Color b_bg = active ? p.impact : p.chrome;
            const etch::Color b_fg = active ? etch::Color::white() : p.ink_secondary;
            const etch::Color b_bd = active ? p.ink : p.border_strong;
            comic_badge(etch::Str{buf, static_cast<uint32_t>(n), false}, b_bg, b_fg, b_bd, fonts);
        }
    }

    etch::end_box();

    return etch::clicked(tab_id) ||
           (etch::focused(tab_id) && (etch::consume_key_pressed(13u) || etch::consume_key_pressed(32u)));
}

void comic_badge(
    etch::Str text,
    etch::Color bg,
    etch::Color fg,
    etch::Color border,
    const StudioFonts& fonts,
    uint16_t icon_id) noexcept
{
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(20.0f),
        .padding = etch::Padding::xy(7.0f, 0.0f),
        .gap = 4.0f,
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
        .background = bg,
        .border_color = border,
        .border_width = (border.a > 0u) ? 1.0f : 0.0f,
        .radius = etch::Corners::all(999.0f),
    });
    if (icon_id != etch::kInvalidIcon) {
        etch::icon({
            .icon_id = icon_id,
            .size_px = 11.0f,
            .color = fg,
        });
    }
    if (text.chars && text.length > 0u) {
        etch::text(text, {
            .color = fg,
            .font_size_px = 10.5f,
            .font_id = fonts.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }
    etch::end_box();
}

void zed_section_header(
    etch::Str title,
    etch::Str meta,
    const MangaPalette& p,
    const StudioFonts& fonts,
    etch::Color accent_notch) noexcept
{
    const etch::Color bar_col = (accent_notch.a > 0u) ? accent_notch : p.primary;

    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(28.0f),
        .padding = etch::Padding::xy(10.0f, 0.0f),
        .gap = 8.0f,
        .align_y = etch::AlignY::Center,
        .background = p.chrome,
        .border_color = p.border,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });

    // Crisp 3px vertical comic ink/accent bar on the left.
    etch::box({
        .width = etch::Sizing::fixed(3.0f),
        .height = etch::Sizing::fixed(14.0f),
        .background = bar_col,
        .radius = etch::Corners::all(1.5f),
    });

    if (title.chars && title.length > 0u) {
        etch::text(title, {
            .color = p.ink,
            .font_size_px = 11.5f,
            .font_id = fonts.bold,
            .letter_spacing = 0.55f,
            .wrap = false,
        });
    }

    // Flexible spacer pushes tabular mono metadata flush right.
    etch::box({
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(1.0f),
    });

    if (meta.chars && meta.length > 0u) {
        etch::text(meta, {
            .color = p.ink_muted,
            .font_size_px = 11.0f,
            .font_id = fonts.mono,
            .wrap = false,
            .opentype_flags = etch::OpenTypeFlag_TabularNums,
        });
    }

    etch::end_box();
}

} // namespace prismt
