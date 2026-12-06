// Prism-T Sakuga Stage Fragment Shader (Etch ShaderSurface, RGBA16F premultiplied linear)
//
// Fragment samplers (space2):
//   t0/s0: g_raw  (original manga page texture, sRGB)
//   t1/s1: g_comp (restored + typeset composite texture, sRGB)
//
// Uniform block (b0, space3 — 80 bytes):
//   viewport_time: (width_px, height_px, elapsed_seconds, frame_index)
//   params[0]:     (mode, split_pos_01, slash_tilt, scan_progress)
//                    mode: 0 = Composite, 1 = Raw, 2 = Sakuga Split Curtain, 3 = Optical Diff (L_inf > 0)
//   params[1]:     (loupe_u, loupe_v, loupe_radius_uv, loupe_zoom)
//   params[2]:     (light_mode, halftone_strength, pulse_time, aspect_ratio)
//   params[3]:     (has_raw, has_comp, border_flash, reserved)

#ifdef __spirv__
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]]
#endif
Texture2D<float4> g_raw : register(t0, space2);
#ifdef __spirv__
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]]
#endif
SamplerState g_raw_smp : register(s0, space2);

#ifdef __spirv__
[[vk::combinedImageSampler]] [[vk::binding(1, 2)]]
#endif
Texture2D<float4> g_comp : register(t1, space2);
#ifdef __spirv__
[[vk::combinedImageSampler]] [[vk::binding(1, 2)]]
#endif
SamplerState g_comp_smp : register(s1, space2);

#ifdef __spirv__
[[vk::binding(0, 3)]]
#endif
cbuffer SurfaceFS : register(b0, space3)
{
    float4 viewport_time;
    float4 params[4];
};

static const float3 kSakugaMagentaSrgb = float3(1.000f, 0.373f, 0.659f); // #FF5FA8
static const float3 kSakugaCyanSrgb    = float3(0.000f, 0.706f, 0.847f); // #00B4D8
static const float3 kSakugaInkSrgb     = float3(0.114f, 0.102f, 0.290f); // #1D1A4A
static const float3 kSakugaPaperSrgb   = float3(0.973f, 0.969f, 0.988f); // #F8F7FC
static const float3 kMidnightInkSrgb   = float3(0.063f, 0.055f, 0.141f); // #100E24

float3 srgb_to_linear(float3 c)
{
    float3 sc = saturate(c);
    float3 lo = sc / 12.92f;
    float3 hi = pow((sc + 0.055f) / 1.055f, 2.4f);
    return lerp(hi, lo, step(sc, float3(0.04045f, 0.04045f, 0.04045f)));
}

float3 linear_to_srgb(float3 c)
{
    float3 lc = max(c, float3(0.0f, 0.0f, 0.0f));
    float3 lo = lc * 12.92f;
    float3 hi = 1.055f * pow(lc, 1.0f / 2.4f) - 0.055f;
    return saturate(lerp(hi, lo, step(lc, float3(0.0031308f, 0.0031308f, 0.0031308f))));
}

float halftone_45(float2 px, float cell_px, float radius_scale)
{
    // 45-degree rotated screen coordinates for authentic manga screentone dots.
    static const float kInvSqrt2 = 0.70710678f;
    float2 rot = float2(px.x + px.y, px.y - px.x) * kInvSqrt2;
    float2 cell = frac(rot / max(cell_px, 2.0f)) - 0.5f;
    float d = length(cell);
    float r = saturate(radius_scale) * 0.46f;
    return 1.0f - smoothstep(r - 0.08f, r + 0.08f, d);
}

float4 sample_placeholder(float2 uv, float light_mode)
{
    float2 tile = floor(uv * float2(24.0f, 32.0f));
    float checker = fmod(tile.x + tile.y, 2.0f);
    float3 light_a = srgb_to_linear(kSakugaPaperSrgb);
    float3 light_b = srgb_to_linear(float3(0.925f, 0.918f, 0.965f));
    float3 dark_a  = srgb_to_linear(kMidnightInkSrgb);
    float3 dark_b  = srgb_to_linear(float3(0.105f, 0.095f, 0.215f));
    float3 base_col = lerp(lerp(dark_a, dark_b, checker), lerp(light_a, light_b, checker), light_mode);
    return float4(base_col, 1.0f);
}

float4 evaluate_stage(float2 uv, float2 screen_px, float aspect)
{
    const float mode              = params[0].x;
    const float split_pos         = saturate(params[0].y);
    const float slash_tilt        = params[0].z;
    const float light_mode        = saturate(params[2].x);
    const float halftone_strength = saturate(params[2].y);
    const float pulse_time        = params[2].z + viewport_time.z;
    const bool  has_raw           = params[3].x > 0.5f;
    const bool  has_comp          = params[3].y > 0.5f;

    float2 clamped_uv = saturate(uv);
    float4 raw_col  = has_raw  ? g_raw.SampleLevel(g_raw_smp, clamped_uv, 0.0f)   : sample_placeholder(clamped_uv, light_mode);
    float4 comp_col = has_comp ? g_comp.SampleLevel(g_comp_smp, clamped_uv, 0.0f) : raw_col;
    if (!has_raw && has_comp) {
        raw_col = comp_col;
    }

    const float3 magenta_lin = srgb_to_linear(kSakugaMagentaSrgb);
    const float3 cyan_lin    = srgb_to_linear(kSakugaCyanSrgb);
    const float3 ink_lin     = srgb_to_linear(kSakugaInkSrgb);

    // Mode 0: Composite
    if (mode < 0.5f) {
        return comp_col;
    }
    // Mode 1: Raw original
    if (mode < 1.5f) {
        return raw_col;
    }
    // Mode 2: Sakuga Split Curtain with diagonal manga-blade cut
    if (mode < 2.5f) {
        float signed_cut = (clamped_uv.x - split_pos) + (clamped_uv.y - 0.5f) * slash_tilt;
        float inv_norm = rsqrt(1.0f + slash_tilt * slash_tilt);
        float dist_uv = signed_cut * inv_norm;
        float px_width = max(viewport_time.x, 1.0f);
        float dist_px = abs(dist_uv) * px_width;

        // Soft anti-aliased boundary between Raw (left) and Composite (right).
        float side = smoothstep(-0.75f, 0.75f, dist_uv * px_width);
        float4 col = lerp(raw_col, comp_col, side);

        // Travelling Sakuga shimmer along the blade coordinate.
        float blade_t = clamped_uv.y * 1.4f - clamped_uv.x * slash_tilt;
        float shimmer = 0.78f + 0.22f * sin(blade_t * 18.0f - pulse_time * 7.5f);
        float glint = pow(saturate(0.5f + 0.5f * sin(blade_t * 9.0f - pulse_time * 5.0f)), 4.0f);

        float outer_glow = exp(-dist_px * 0.26f) * 0.72f * shimmer;
        float ink_edge   = (1.0f - smoothstep(1.8f, 3.6f, dist_px)) * smoothstep(0.9f, 1.8f, dist_px);
        float core_white = 1.0f - smoothstep(0.65f, 1.65f, dist_px);

        float3 rgb = col.rgb;
        rgb = lerp(rgb, ink_lin, ink_edge * 0.65f);
        rgb += magenta_lin * (outer_glow * (0.85f + 0.55f * glint));
        rgb = lerp(rgb, float3(1.0f, 1.0f, 1.0f), core_white * (0.92f + 0.08f * shimmer));
        return float4(rgb, max(col.a, saturate(outer_glow + core_white)));
    }

    // Mode 3: Optical Diff (L_inf > 0 bit-exact preservation verifier)
    float3 raw_srgb  = linear_to_srgb(raw_col.rgb);
    float3 comp_srgb = linear_to_srgb(comp_col.rgb);
    float3 diff_srgb = abs(comp_srgb - raw_srgb);
    float max_diff = max(max(diff_srgb.r, diff_srgb.g), max(diff_srgb.b, abs(comp_col.a - raw_col.a)));

    // Dim unchanged L_inf == 0 pixels gently so modified regions pop immediately.
    float3 dim_tint = lerp(srgb_to_linear(kMidnightInkSrgb), ink_lin * 0.35f, light_mode);
    float3 unchanged_rgb = lerp(raw_col.rgb * 0.42f, dim_tint, 0.22f);

    if (max_diff <= 0.004f) {
        return float4(unchanged_rgb, raw_col.a);
    }

    // Vivid pulsing Sakuga magenta/cyan 45-degree halftone highlight for any pixel with L_inf > 0.
    float strength = saturate((max_diff - 0.004f) * 4.5f);
    float pulse = 0.5f + 0.5f * sin(pulse_time * 4.2f + (clamped_uv.x * aspect + clamped_uv.y) * 6.0f);
    float dot_mask = halftone_45(screen_px, 6.0f, 0.45f + 0.45f * strength);
    float3 vivid = lerp(magenta_lin, cyan_lin, 0.32f * pulse + 0.25f * (1.0f - strength));
    float blend_amt = saturate(0.62f + 0.33f * strength);
    float3 diff_rgb = lerp(comp_col.rgb, vivid * (0.85f + 0.35f * pulse), blend_amt);
    float ht_amt = halftone_strength * (0.45f + 0.35f * pulse);
    diff_rgb = lerp(diff_rgb, vivid * 1.18f, dot_mask * ht_amt);
    return float4(diff_rgb, max(raw_col.a, comp_col.a));
}

float4 ps_main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    const float vp_w = max(viewport_time.x, 1.0f);
    const float vp_h = max(viewport_time.y, 1.0f);
    const float aspect = (params[2].w > 0.01f) ? params[2].w : (vp_w / vp_h);
    const float scan_progress = params[0].w;
    const float loupe_u = params[1].x;
    const float loupe_v = params[1].y;
    const float loupe_radius_uv = params[1].z;
    const float loupe_zoom = params[1].w;
    const float light_mode = saturate(params[2].x);
    const float pulse_time = params[2].z + viewport_time.z;
    const float border_flash = saturate(params[3].z);

    float4 col = evaluate_stage(uv, position.xy, aspect);

    const float3 magenta_lin = srgb_to_linear(kSakugaMagentaSrgb);
    const float3 cyan_lin    = srgb_to_linear(kSakugaCyanSrgb);
    const float3 ink_lin     = srgb_to_linear(kSakugaInkSrgb);

    // Animated Sakuga halftone scan wave sweeping down the page during live analyze/translate/rerender.
    if (scan_progress > 0.0001f && scan_progress < 1.15f) {
        float dy = scan_progress - uv.y;
        if (dy > -0.03f && dy < 0.18f) {
            float lead_line = exp(-abs(dy) * 145.0f);
            float trail = smoothstep(0.18f, 0.0f, max(dy, 0.0f)) * step(0.0f, dy);
            float dots = halftone_45(position.xy, 7.0f, trail * 0.92f);
            float3 wave_col = lerp(cyan_lin, magenta_lin, saturate(1.0f - trail * 1.3f));
            col.rgb = lerp(col.rgb, wave_col, dots * trail * 0.42f);
            col.rgb += lerp(magenta_lin, float3(1.0f, 1.0f, 1.0f), 0.55f) * lead_line * 0.95f;
        }
    }

    // Crisp inner Sakuga flash frame on page update / save.
    if (border_flash > 0.0001f) {
        float edge_px = min(min(uv.x, 1.0f - uv.x) * vp_w, min(uv.y, 1.0f - uv.y) * vp_h);
        float frame_mask = (1.0f - smoothstep(2.0f, 6.0f, edge_px)) * border_flash;
        float glow_mask  = exp(-edge_px * 0.09f) * 0.35f * border_flash;
        col.rgb = lerp(col.rgb, magenta_lin, frame_mask * 0.85f);
        col.rgb += magenta_lin * glow_mask;
    }

    // Precision GPU circular magnifier loupe with inked #1D1A4A outer ring + #FF5FA8 inner rim.
    if (loupe_radius_uv > 0.001f && loupe_zoom > 1.0f) {
        float2 delta = float2((uv.x - loupe_u) * aspect, uv.y - loupe_v);
        float dist = length(delta);
        float px_per_v = vp_h;
        float dist_px = (dist - loupe_radius_uv) * px_per_v;

        // Subtle shadow outside the loupe rim.
        float shadow = exp(-max(dist_px - 2.5f, 0.0f) * 0.22f) * step(0.0f, dist_px) * 0.35f;
        col.rgb *= (1.0f - shadow);

        if (dist_px < 4.0f) {
            float2 zoomed_uv = float2(loupe_u, loupe_v) + (uv - float2(loupe_u, loupe_v)) / loupe_zoom;
            float4 zoomed = evaluate_stage(zoomed_uv, position.xy, aspect);

            // Tiny precision center crosshair inside loupe.
            float2 center_px = abs(delta) * px_per_v;
            float cross_h = (1.0f - smoothstep(0.4f, 1.0f, center_px.y)) * step(center_px.x, 7.0f) * step(2.0f, center_px.x);
            float cross_v = (1.0f - smoothstep(0.4f, 1.0f, center_px.x)) * step(center_px.y, 7.0f) * step(2.0f, center_px.y);
            float cross_mask = max(cross_h, cross_v) * 0.65f;
            zoomed.rgb = lerp(zoomed.rgb, magenta_lin, cross_mask);

            float inside = 1.0f - smoothstep(-0.75f, 0.75f, dist_px);
            col = lerp(col, zoomed, inside);

            // Inner #FF5FA8 glowing rim and outer inked #1D1A4A ring.
            float inner_rim = 1.0f - smoothstep(0.6f, 1.8f, abs(dist_px + 1.4f));
            float outer_ring = 1.0f - smoothstep(1.1f, 2.2f, abs(dist_px - 1.2f));
            float3 outer_col = lerp(float3(0.95f, 0.94f, 1.0f), ink_lin, light_mode);
            float rim_pulse = 0.85f + 0.15f * sin(pulse_time * 6.0f);
            col.rgb = lerp(col.rgb, magenta_lin * rim_pulse, inner_rim * 0.95f);
            col.rgb = lerp(col.rgb, outer_col, outer_ring * 0.96f);
            col.a = max(col.a, max(inside, max(inner_rim, outer_ring)));
        }
    }

    float a = saturate(col.a);
    return float4(max(col.rgb, float3(0.0f, 0.0f, 0.0f)) * a, a);
}
