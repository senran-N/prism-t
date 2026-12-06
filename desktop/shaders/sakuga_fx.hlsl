#ifdef __spirv__
[[vk::binding(0, 3)]]
#endif
cbuffer SurfaceFS : register(b0, space3)
{
    float4 viewport_time;
    float4 params[4];
};

static const float3 kSakugaMagentaSrgb = float3(1.000f, 0.373f, 0.659f);
static const float3 kSakugaCyanSrgb    = float3(0.000f, 0.706f, 0.847f);
static const float3 kSakugaAmberSrgb   = float3(0.961f, 0.620f, 0.043f);
static const float3 kSakugaInkSrgb     = float3(0.114f, 0.102f, 0.290f);
static const float3 kLavenderLightSrgb = float3(0.840f, 0.820f, 1.000f);

float3 srgb_to_linear(float3 c)
{
    float3 sc = saturate(c);
    float3 lo = sc / 12.92f;
    float3 hi = pow((sc + 0.055f) / 1.055f, 2.4f);
    return lerp(hi, lo, step(sc, float3(0.04045f, 0.04045f, 0.04045f)));
}

float hash11(float p)
{
    float x = frac(p * 0.1031f);
    x *= x + 33.33f;
    x *= x + x;
    return frac(x);
}

float halftone_45(float2 px, float cell_px, float radius_scale)
{
    static const float kInvSqrt2 = 0.70710678f;
    float2 rot = float2(px.x + px.y, px.y - px.x) * kInvSqrt2;
    float2 cell = frac(rot / max(cell_px, 2.0f)) - 0.5f;
    float d = length(cell);
    float r = saturate(radius_scale) * 0.45f;
    return 1.0f - smoothstep(r - 0.08f, r + 0.08f, d);
}

float3 select_accent(float accent_mode)
{
    if (accent_mode < 0.5f) {
        return srgb_to_linear(kSakugaMagentaSrgb);
    }
    if (accent_mode < 1.5f) {
        return srgb_to_linear(kSakugaCyanSrgb);
    }
    return srgb_to_linear(kSakugaAmberSrgb);
}

float4 ps_main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    const float origin_u             = params[0].x;
    const float origin_v             = params[0].y;
    const float shock_progress       = saturate(params[0].z);
    const float shock_intensity      = saturate(params[0].w);
    const float speedline_intensity  = saturate(params[1].x);
    const float speedline_seed       = params[1].y;
    const float accent_mode          = params[1].z;
    const float light_mode           = saturate(params[1].w);
    const float paper_halftone_alpha = saturate(params[2].x);
    const float pan_x                = params[2].y;
    const float pan_y                = params[2].z;
    const float zoom                 = max(params[2].w, 0.1f);

    if (shock_intensity <= 0.0001f && speedline_intensity <= 0.0001f && paper_halftone_alpha <= 0.0001f) {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const float vp_w = max(viewport_time.x, 1.0f);
    const float vp_h = max(viewport_time.y, 1.0f);
    const float aspect = vp_w / vp_h;

    const float3 ink_lin    = lerp(srgb_to_linear(kLavenderLightSrgb), srgb_to_linear(kSakugaInkSrgb), light_mode);
    const float3 accent_lin = select_accent(accent_mode);

    float3 premul_rgb = float3(0.0f, 0.0f, 0.0f);
    float  accum_a    = 0.0f;

    if (paper_halftone_alpha > 0.0001f) {
        float2 board_px = (position.xy - float2(pan_x, pan_y)) / clamp(zoom, 0.5f, 3.0f);
        float dot_m = halftone_45(board_px, 14.0f, 0.24f);
        float a = dot_m * paper_halftone_alpha;
        premul_rgb += ink_lin * a;
        accum_a = max(accum_a, a);
    }

    if (shock_intensity > 0.0001f) {
        float2 d = float2((uv.x - origin_u) * aspect, uv.y - origin_v);
        float r = length(d);
        float ring_r = 0.03f + shock_progress * 1.12f;
        float band_half = lerp(0.032f, 0.012f, shock_progress);
        float fade = (1.0f - shock_progress * 0.85f) * shock_intensity;

        float ring_dist = abs(r - ring_r);
        float core_ring = 1.0f - smoothstep(band_half * 0.28f, band_half * 0.95f, ring_dist);
        float ink_outline = (1.0f - smoothstep(band_half * 0.85f, band_half * 1.45f, ring_dist))
                          * smoothstep(band_half * 0.45f, band_half * 0.90f, ring_dist);

        float wake_delta = ring_r - r;
        float wake_env = smoothstep(band_half * 5.2f, 0.0f, wake_delta) * step(0.0f, wake_delta);
        float wake_dots = halftone_45(position.xy, 6.5f, wake_env * 0.85f) * wake_env;

        float a_core = core_ring * 0.72f * fade;
        float a_ink  = ink_outline * 0.68f * fade;
        float a_wake = wake_dots * 0.52f * fade;

        float3 shock_col = accent_lin * (a_core + a_wake * 0.85f)
                         + ink_lin * (a_ink + a_wake * 0.25f)
                         + float3(1.0f, 1.0f, 1.0f) * (core_ring * 0.28f * fade);
        float shock_a = saturate(a_core + a_ink + a_wake);

        premul_rgb = shock_col + premul_rgb * (1.0f - shock_a);
        accum_a    = shock_a + accum_a * (1.0f - shock_a);
    }

    if (speedline_intensity > 0.0001f) {
        float2 p = float2((uv.x - 0.5f) * aspect, uv.y - 0.5f);
        float rad = length(p);
        float max_rad = length(float2(0.5f * aspect, 0.5f));
        float r_norm = rad / max(max_rad, 0.001f);

        float angle = atan2(p.y, p.x);
        float ang01 = (angle + 3.14159265f) * (1.0f / 6.28318531f);

        float sector_a = floor(ang01 * 96.0f);
        float frac_a   = abs(frac(ang01 * 96.0f) - 0.5f);
        float h_a      = hash11(sector_a + speedline_seed * 17.3f);

        float sector_b = floor(ang01 * 160.0f);
        float frac_b   = abs(frac(ang01 * 160.0f) - 0.5f);
        float h_b      = hash11(sector_b + speedline_seed * 31.7f + 19.0f);

        float start_a = 0.58f + h_a * 0.22f;
        float start_b = 0.64f + h_b * 0.20f;

        float reach_a = saturate((r_norm - start_a) / max(1.0f - start_a, 0.05f));
        float reach_b = saturate((r_norm - start_b) / max(1.0f - start_b, 0.05f));

        float width_a = (0.04f + 0.16f * h_a) * reach_a;
        float width_b = (0.03f + 0.11f * h_b) * reach_b;

        float spike_a = (1.0f - smoothstep(width_a * 0.55f, width_a + 0.015f, frac_a)) * smoothstep(0.0f, 0.15f, reach_a);
        float spike_b = (1.0f - smoothstep(width_b * 0.55f, width_b + 0.015f, frac_b)) * smoothstep(0.0f, 0.15f, reach_b);

        float is_accent = step(0.76f, h_a);
        float line_a = saturate(max(spike_a * 0.72f, spike_b * 0.45f)) * speedline_intensity;
        float3 line_col = lerp(ink_lin, accent_lin, is_accent * 0.85f);

        premul_rgb = line_col * line_a + premul_rgb * (1.0f - line_a);
        accum_a    = line_a + accum_a * (1.0f - line_a);
    }

    float a = saturate(accum_a);
    return float4(max(premul_rgb, float3(0.0f, 0.0f, 0.0f)), a);
}
