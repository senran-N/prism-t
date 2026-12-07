from __future__ import annotations

from pathlib import Path
import cv2
import numpy as np
import pytest
from PIL import Image, ImageDraw

from prism_t_engine.codec import decode_image_b64, encode_png_b64
from prism_t_engine.deep_fusion import (
    _extract_stroke_style_and_core,
    compute_coarea_stroke_width,
    extract_stroke_style_and_halo,
)
from prism_t_engine.pipeline import harmonize_page_typography, typeset_and_render_page
from prism_t_engine.schemas import PageDOM, PatchLayers, RenderRequest, StyleSpec, TextNode
from prism_t_engine.segmentation import (
    analyze_bubble_contour_and_tail,
    estimate_source_font_scale,
)
from prism_t_engine.typesetter_sdf import (
    build_interior_sdf,
    load_font,
    resolve_font_path,
    solve_font_weight_for_stroke_width,
    solve_sdf_knuth_plass_layout,
)


@pytest.mark.parametrize("scale", [1, 2])
def test_topological_fill_vs_outline_separation_on_dark_textured_backgrounds(scale: int) -> None:
    H, W = 130 * scale, 180 * scale
    yy, xx = np.indices((H, W))
    # Dark roof-tile-like textured monochrome background (mean ~ 105, range 75..135)
    tile = np.clip(105 + 22 * np.sin((xx + yy) / (4.0 * scale)) + 12 * np.cos((xx - yy) / (3.0 * scale)), 65, 145).astype(np.uint8)
    bg = np.stack([tile, tile, tile], axis=-1)

    core = np.zeros((H, W), dtype=np.uint8)
    cv2.putText(core, "H", (50 * scale, 96 * scale), cv2.FONT_HERSHEY_SIMPLEX, 2.4 * scale, 1, 6 * scale)
    rim_k = 2 * (3 * scale) + 1
    rim = (cv2.dilate(core, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (rim_k, rim_k))) > 0) & (core == 0)
    full_mask = (core > 0) | rim

    # Case A: Black fill wrapped in bright white outline over dark textured roof tiles.
    # White outline has MUCH higher contrast against dark roof than black fill, yet topology proves black is fill!
    img_bw = bg.copy()
    img_bw[rim] = [251, 251, 251]
    img_bw[core > 0] = [6, 6, 6]
    st_bw, _, _ = extract_stroke_style_and_halo(
        roi_rgb=img_bw,
        stroke_alpha=full_mask.astype(np.float32),
        stroke_w=6.0 * scale,
        stroke_mod=0.1,
        orientation="vertical",
        bubble_kind="floating_sfx",
        pigment_support=full_mask,
        substrate_support=~full_mask,
    )
    assert max(st_bw.fg_color_rgba[:3]) < 30, f"expected black fill, got {st_bw.fg_color_rgba}"
    assert st_bw.outline_width_px > 0.5
    assert min(st_bw.outline_color_rgba[:3]) > 225, f"expected white outline, got {st_bw.outline_color_rgba}"

    # Case B: White fill wrapped in black outline over the same dark background (polarity reversed!).
    img_wb = bg.copy()
    img_wb[rim] = [8, 8, 8]
    img_wb[core > 0] = [250, 250, 250]
    st_wb, _, _ = extract_stroke_style_and_halo(
        roi_rgb=img_wb,
        stroke_alpha=full_mask.astype(np.float32),
        stroke_w=6.0 * scale,
        stroke_mod=0.1,
        orientation="vertical",
        bubble_kind="floating_sfx",
        pigment_support=full_mask,
        substrate_support=~full_mask,
    )
    assert min(st_wb.fg_color_rgba[:3]) > 225, f"expected white fill, got {st_wb.fg_color_rgba}"
    assert st_wb.outline_width_px > 0.5
    assert max(st_wb.outline_color_rgba[:3]) < 35, f"expected black outline, got {st_wb.outline_color_rgba}"

    # Case C: Truncated outline mask stopping on AA gray slope [195] while pure white [254] sits 1..2px outside active
    if scale == 1:
        aa_rim = (cv2.dilate(core, np.ones((3, 3), np.uint8)) > 0) & (core == 0)
        outer_white = (cv2.dilate(core, np.ones((7, 7), np.uint8)) > 0) & (core == 0) & (~aa_rim)
        img_trunc = bg.copy()
        img_trunc[outer_white] = [254, 254, 254]
        img_trunc[aa_rim] = [195, 195, 195]
        img_trunc[core > 0] = [6, 6, 6]
        trunc_mask = (core > 0) | aa_rim
        st_tr, _, _ = extract_stroke_style_and_halo(
            roi_rgb=img_trunc,
            stroke_alpha=trunc_mask.astype(np.float32),
            stroke_w=6.0,
            stroke_mod=0.1,
            orientation="vertical",
            bubble_kind="floating_sfx",
            pigment_support=trunc_mask,
            substrate_support=~(trunc_mask | outer_white),
        )
        assert max(st_tr.fg_color_rgba[:3]) < 25
        assert st_tr.outline_width_px > 0.5
        assert min(st_tr.outline_color_rgba[:3]) >= 240, f"expected refined pure-white outline, got {st_tr.outline_color_rgba}"


def test_coarea_stroke_width_accuracy_scale_covariance_and_continuous_weight_matching() -> None:
    # 1. Exact width & scale covariance on anti-aliased strokes
    measured_by_w: dict[float, list[float]] = {3.0: [], 6.0: []}
    for w_true in (3.0, 6.0):
        for scale in (1, 2):
            H, W = 120 * scale, 120 * scale
            ss = 4
            yy, xx = np.mgrid[: H * ss, : W * ss].astype(np.float32) / float(ss)
            # Two long vertical anti-aliased bars of exact width (w_true * scale)
            half_w = 0.5 * w_true * scale
            bar1 = (np.abs(xx - 40.0 * scale) <= half_w) & (yy >= 12.0 * scale) & (yy <= 108.0 * scale)
            bar2 = (np.abs(xx - 80.0 * scale) <= half_w) & (yy >= 12.0 * scale) & (yy <= 108.0 * scale)
            hi = (bar1 | bar2).astype(np.float32)
            alpha = cv2.resize(hi, (W, H), interpolation=cv2.INTER_AREA)
            sw = compute_coarea_stroke_width(alpha)
            measured_by_w[w_true].append(sw)
            assert abs(sw - w_true * scale) <= 0.15 * w_true * scale

        ratio = measured_by_w[w_true][1] / max(measured_by_w[w_true][0], 1e-6)
        assert 1.85 <= ratio <= 2.15, f"coarea width not scale-covariant: {measured_by_w[w_true]}"

    # 2. Continuous variable-font weight solving increases smoothly and preserves typeface family
    reg_path = resolve_font_path("gothic", needs_cjk=True, bold=False, required_text="请稍等")
    bold_path = resolve_font_path("gothic", needs_cjk=True, bold=True, required_text="请稍等")
    assert reg_path is not None and bold_path is not None
    if Path(reg_path).name.lower() == "notosanssc-vf.ttf":
        assert Path(bold_path).name.lower() == "notosanssc-vf.ttf"
        solved = [solve_font_weight_for_stroke_width("gothic", 36.0, sw, needs_cjk=True) for sw in (2.2, 3.0, 4.0, 5.2)]
        assert solved[0] < solved[1] < solved[2] < solved[3], f"expected strictly increasing weights, got {solved}"
        assert 200 <= solved[0] and solved[-1] <= 900

        # Rendered ink mass increases monotonically with solved font_weight at identical font size
        sdf, pole = build_interior_sdf((120, 260), (0, 0), [])
        _, a_reg = solve_sdf_knuth_plass_layout(
            "请稍等", [], sdf, pole,
            StyleSpec(orientation="horizontal", font_category="gothic", source_font_size_px=34.0, font_weight=400),
        )
        _, a_heavy = solve_sdf_knuth_plass_layout(
            "请稍等", [], sdf, pole,
            StyleSpec(orientation="horizontal", font_category="gothic", source_font_size_px=34.0, font_weight=840),
        )
        assert float(np.sum(a_heavy)) > float(np.sum(a_reg)) * 1.45

        # weight_scale >= 1.10 with font_weight=0 enforces bold floor (>= 700)
        _, a_wscale = solve_sdf_knuth_plass_layout(
            "请稍等", [], sdf, pole,
            StyleSpec(orientation="horizontal", font_category="gothic", source_font_size_px=34.0, weight_scale=1.16),
        )
        assert float(np.sum(a_wscale)) > float(np.sum(a_reg)) * 1.25


@pytest.mark.parametrize("scale", [1, 2])
def test_clipped_spiky_shout_bubble_and_tight_multicolumn_scale(scale: int) -> None:
    # 1. Spiky shout bubble clipped on top by a flat panel frame and on bottom by the page edge
    H, W = 280 * scale, 320 * scale
    canvas = np.full((H, W, 3), 175, dtype=np.uint8)
    # Draw spiky jagged polygon spanning top panel border (y=24) down to image bottom (y=H)
    pts_shout = np.array([
        [75, 24], [245, 24],
        [258, 52], [238, 72], [262, 102], [236, 128], [264, 158], [238, 186], [260, 222], [242, 250], [252, 279],
        [68, 279], [78, 250], [60, 222], [82, 186], [56, 158], [84, 128], [58, 102], [82, 72], [62, 52],
    ], dtype=np.int32) * scale
    cv2.fillPoly(canvas, [pts_shout], (255, 255, 255))
    cv2.polylines(canvas, [pts_shout], True, (12, 12, 12), 2 * scale)
    # Horizontal black panel border at y=24
    cv2.line(canvas, (0, 24 * scale), (W - 1, 24 * scale), (10, 10, 10), 3 * scale)
    # Text strokes inside shout bubble
    tb = [110 * scale, 56 * scale, 100 * scale, 180 * scale]
    cv2.rectangle(canvas, (120 * scale, 70 * scale), (148 * scale, 220 * scale), (12, 12, 12), -1)
    cv2.rectangle(canvas, (168 * scale, 70 * scale), (196 * scale, 220 * scale), (12, 12, 12), -1)
    ink = (cv2.cvtColor(canvas[tb[1] : tb[1] + tb[3], tb[0] : tb[0] + tb[2]], cv2.COLOR_RGB2GRAY) < 100).astype(np.uint8)
    poly_s, kind_s, _, _ = analyze_bubble_contour_and_tail(canvas, tb, ink)
    assert poly_s and kind_s == "shout_spiky", f"expected shout_spiky for clipped spiky bubble, got {kind_s}"

    # 2. Genuine clipped rectangular narration box (straight side walls) remains narration_box
    rect_img = np.full((H, W, 3), 175, dtype=np.uint8)
    cv2.rectangle(rect_img, (75 * scale, 24 * scale), (245 * scale, H - 1), (255, 255, 255), -1)
    cv2.rectangle(rect_img, (75 * scale, 24 * scale), (245 * scale, H - 1), (12, 12, 12), 2 * scale)
    cv2.rectangle(rect_img, (120 * scale, 70 * scale), (148 * scale, 220 * scale), (12, 12, 12), -1)
    cv2.rectangle(rect_img, (168 * scale, 70 * scale), (196 * scale, 220 * scale), (12, 12, 12), -1)
    ink_r = (cv2.cvtColor(rect_img[tb[1] : tb[1] + tb[3], tb[0] : tb[0] + tb[2]], cv2.COLOR_RGB2GRAY) < 100).astype(np.uint8)
    poly_r, kind_r, _, _ = analyze_bubble_contour_and_tail(rect_img, tb, ink_r)
    assert poly_r and kind_r == "narration_box", f"expected narration_box for straight clipped box, got {kind_r}"

    # 3. Tight 2-column vertical bubble merged into 1 projection span must NOT collapse to h / len(chars)
    bh, bw = 260 * scale, 96 * scale
    merged = np.zeros((bh, bw), dtype=np.uint8)
    for col_x in (6 * scale, 48 * scale):
        for r_i in range(7):
            y0 = (8 + r_i * 35) * scale
            merged[y0 : y0 + 30 * scale, col_x : col_x + 40 * scale] = 1
    # Bridge the narrow 2px gap between the two columns (as neural dilation / coarse_roi does)
    merged[80 * scale : 86 * scale, 44 * scale : 50 * scale] = 1
    est_2col = estimate_source_font_scale(
        merged, vertical=True, source_text="ちょっと待ってくださいませ！", expected_tracks=2
    )
    collapsed_1col = (float(bh) / 14.0) * 1.05
    assert est_2col > collapsed_1col * 1.45, f"tight 2-column bubble collapsed: est={est_2col:.2f} vs 1col={collapsed_1col:.2f}"
    assert 30.0 * scale <= est_2col <= 48.0 * scale


def test_heavy_uniform_narration_box_selects_gothic_while_light_selects_mincho() -> None:
    # Heavy uniform sans-serif strokes inside a narration_box (sw/em >= 0.14, v_over_h ~ 1.0)
    H, W = 120, 120
    img_heavy = np.full((H, W, 3), 252, dtype=np.uint8)
    f_heavy = load_font("gothic", 36, needs_cjk=True, weight=860, required_text="待")
    pil_h = Image.fromarray(img_heavy)
    ImageDraw.Draw(pil_h).text((42, 38), "待", fill=(10, 10, 10), font=f_heavy)
    img_heavy = np.asarray(pil_h, dtype=np.uint8)
    mask_h = (cv2.cvtColor(img_heavy, cv2.COLOR_RGB2GRAY) < 200).astype(np.float32)
    st_h, _, _, _ = _extract_stroke_style_and_core(
        img_heavy, mask_h, 5.0, 0.1, "vertical", "narration_box",
        pigment_support=mask_h > 0, substrate_support=mask_h == 0, est_em=36.0,
    )
    assert st_h.font_category == "gothic", f"heavy uniform box should stay gothic, got {st_h.font_category}"

    # Light vertical narration box (sw/em < 0.10) still selects mincho
    img_light = np.full((H, W, 3), 252, dtype=np.uint8)
    f_light = load_font("mincho", 36, needs_cjk=True, weight=300, required_text="待")
    pil_l = Image.fromarray(img_light)
    ImageDraw.Draw(pil_l).text((42, 38), "待", fill=(10, 10, 10), font=f_light)
    img_light = np.asarray(pil_l, dtype=np.uint8)
    mask_l = (cv2.cvtColor(img_light, cv2.COLOR_RGB2GRAY) < 200).astype(np.float32)
    st_l, _, _, _ = _extract_stroke_style_and_core(
        img_light, mask_l, 2.0, 0.2, "vertical", "narration_box",
        pigment_support=mask_l > 0, substrate_support=mask_l == 0, est_em=36.0,
    )
    assert st_l.font_category == "mincho", f"light vertical narration box should select mincho, got {st_l.font_category}"


def test_weight_and_scale_aware_harmonization_preserves_heavy_shout_and_bimodal_clusters() -> None:
    # 1. Heavy emphatic bubble must NOT be flattened down to regular dialogue bubbles
    reg1 = StyleSpec(orientation="vertical", source_font_size_px=23.0, stroke_width_px=2.3, font_weight=400)
    reg2 = StyleSpec(orientation="vertical", source_font_size_px=25.0, stroke_width_px=2.5, font_weight=420)
    heavy = StyleSpec(orientation="vertical", source_font_size_px=38.0, stroke_width_px=5.8, font_weight=860)
    harmonize_page_typography([
        {"bubble_kind": "speech_oval", "style": reg1},
        {"bubble_kind": "speech_oval", "style": reg2},
        {"bubble_kind": "speech_oval", "style": heavy},
    ])
    assert abs(reg1.source_font_size_px - reg2.source_font_size_px) <= 1.0
    assert heavy.source_font_size_px == pytest.approx(38.0)
    assert heavy.font_weight == 860

    # 2. Two bimodal equal-weight scale clusters remain distinct
    smalls = [
        StyleSpec(orientation="vertical", source_font_size_px=s, stroke_width_px=2.1, font_weight=400)
        for s in (20.0, 21.0, 22.0)
    ]
    larges = [
        StyleSpec(orientation="vertical", source_font_size_px=s, stroke_width_px=4.0, font_weight=400)
        for s in (38.0, 39.0, 40.0)
    ]
    harmonize_page_typography([{"bubble_kind": "speech_oval", "style": st} for st in smalls + larges])
    assert all(19.5 <= st.source_font_size_px <= 22.5 for st in smalls)
    assert all(37.5 <= st.source_font_size_px <= 40.5 for st in larges)

    # 3. Bold outlined floating siblings (sw=5.0 at s0=35 -> sw/s0=0.143 < 0.22) harmonize font_weight & outline
    f_a = StyleSpec(
        orientation="vertical", source_font_size_px=36.0, stroke_width_px=5.0, font_weight=660,
        fg_color_rgba=[8, 8, 8, 255], outline_width_px=2.5, outline_color_rgba=[252, 252, 252, 255],
    )
    f_b = StyleSpec(
        orientation="vertical", source_font_size_px=34.0, stroke_width_px=4.8, font_weight=700,
        fg_color_rgba=[10, 10, 10, 255], outline_width_px=2.1, outline_color_rgba=[248, 248, 248, 255],
    )
    harmonize_page_typography([
        {"bubble_kind": "floating_sfx", "style": f_a},
        {"bubble_kind": "floating_sfx", "style": f_b},
    ])
    assert f_a.source_font_size_px == f_b.source_font_size_px == pytest.approx(35.0)
    assert f_a.font_weight == f_b.font_weight == 680


def test_keep_original_and_hanzi_variant_surface_text_preserve_bit_exact_raw_pixels() -> None:
    H, W = 120, 600
    rng = np.random.default_rng(19)
    raw = rng.integers(80, 160, size=(H, W, 3), dtype=np.uint8)
    raw_b64 = encode_png_b64(raw)

    def _make_node(
        nid: str,
        x0: int,
        kind: str,
        src: str,
        tgt: str,
        *,
        keep_original: bool = False,
        visual_role: str = "",
    ) -> TextNode:
        clean_z0 = np.full((H, 90, 3), 240, dtype=np.uint8)
        stroke = np.full((H, 90), 255, dtype=np.uint8)
        return TextNode(
            id=nid,
            bbox=[x0 + 10, 20, 70, 80],
            bubble_kind=kind,
            visual_role=visual_role,
            source_text=src,
            target_text=tgt,
            keep_original=keep_original,
            style=StyleSpec(orientation="horizontal", source_font_size_px=22.0),
            patches=PatchLayers(
                roi=[x0, 0, 90, H],
                clean_z0_png_b64=encode_png_b64(clean_z0),
                stroke_alpha_png_b64=encode_png_b64(stroke),
            ),
        )

    nodes_zh = [
        _make_node("keep_flag", 0, "speech_oval", "こんにちは", "你好", keep_original=True),
        _make_node("ch13_var", 100, "floating_sfx", "第13話", "第13话"),
        _make_node("final_hdr", 200, "speech_oval", "最終回", "最终回", visual_role="header"),
        _make_node("fullwidth_num", 300, "diegetic_surface", "第１３話", "第13话"),
        _make_node("real_trans", 400, "floating_sfx", "手紙", "信"),
    ]
    resp_zh = typeset_and_render_page(
        RenderRequest(
            raw_image_png_b64=raw_b64,
            dom=PageDOM(width=W, height=H, nodes=nodes_zh),
            target_lang="zh-CN",
        )
    )
    comp_zh = decode_image_b64(resp_zh.composite_png_b64, mode="RGB")
    assert resp_zh.dom.metrics.unmasked_linf == 0
    # First 4 nodes must remain bit-exact untouched (L_inf == 0)!
    for x0 in (0, 100, 200, 300):
        assert np.array_equal(comp_zh[:, x0 : x0 + 90], raw[:, x0 : x0 + 90])
    # 5th node (`手紙` -> `信`) MUST have rendered!
    assert not np.array_equal(comp_zh[:, 400:490], raw[:, 400:490])

    # For English target (`en-US`), `第13話` -> `Chapter 13` MUST render!
    node_en = _make_node("en_ch13", 100, "floating_sfx", "第13話", "Chapter 13")
    resp_en = typeset_and_render_page(
        RenderRequest(
            raw_image_png_b64=raw_b64,
            dom=PageDOM(width=W, height=H, nodes=[node_en]),
            target_lang="en-US",
        )
    )
    comp_en = decode_image_b64(resp_en.composite_png_b64, mode="RGB")
    assert not np.array_equal(comp_en[:, 100:190], raw[:, 100:190])
    assert resp_en.dom.metrics.unmasked_linf == 0


def test_vertical_double_prime_quotes_and_fullwidth_emphasis_tcy() -> None:
    sdf, pole = build_interior_sdf((420, 120), (0, 0), [])
    for text, mark in (("“不阻止”？？", "？？"), ("“快跑”！？", "！？")):
        layout, alpha = solve_sdf_knuth_plass_layout(
            target_text=text,
            ruby_pairs=[],
            sdf=sdf,
            pole_xy=pole,
            style=StyleSpec(orientation="vertical", source_font_size_px=30.0),
        )
        assert len(layout.lines) == 1
        line = layout.lines[0]
        assert "〝" in line and "〟" in line
        assert "“" not in line and "”" not in line

        g_open = next(g for g in layout.glyphs if g.char == "〝")
        g_close = next(g for g in layout.glyphs if g.char == "〟")
        g_mark = next(g for g in layout.glyphs if g.char == mark)
        # Compact vertical double-prime advance (no huge em gap)
        assert g_open.h < layout.font_size * 0.78
        assert g_close.h < layout.font_size * 0.78
        # 2-char fullwidth emphasis sits in a SINGLE vertical slot (TCY side-by-side)
        assert g_mark.h == pytest.approx(layout.font_size)
        y0 = max(0, int(np.floor(g_mark.y)))
        y1 = min(alpha.shape[0], int(np.ceil(g_mark.y + g_mark.h)))
        mark_slice = alpha[y0:y1, :] > 0.25
        # Side-by-side TCY ink must span horizontally across separated mark components
        n_cc, _ = cv2.connectedComponents(mark_slice.astype(np.uint8), connectivity=8)
        assert n_cc >= 3, f"expected >=2 ink components for side-by-side TCY {mark}, got {n_cc - 1}"
        ys_m, xs_m = np.nonzero(mark_slice)
        assert xs_m.size > 0
        ink_w = float(xs_m.max() - xs_m.min() + 1)
        ink_h = float(ys_m.max() - ys_m.min() + 1)
        assert ink_h <= layout.font_size * 0.95
        assert ink_w >= 0.45 * layout.font_size, f"expected horizontal TCY pair for {mark}, got ink_w={ink_w:.1f}"

    # Horizontal layout keeps horizontal curly quotes intact
    sdf_h, pole_h = build_interior_sdf((90, 320), (0, 0), [])
    lay_h, _ = solve_sdf_knuth_plass_layout(
        target_text="“不阻止”？？",
        ruby_pairs=[],
        sdf=sdf_h,
        pole_xy=pole_h,
        style=StyleSpec(orientation="horizontal", source_font_size_px=26.0),
    )
    assert "".join(lay_h.lines) == "“不阻止”？？"
