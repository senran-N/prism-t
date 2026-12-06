from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import cv2
import numpy as np

from prism_t_engine.codec import encode_png_b64
from prism_t_engine.deep_fusion import (
    extract_stroke_style_and_halo,
    extract_z2_foreground_occluders,
    warp_diegetic_layer_perspective_or_spine,
)
from prism_t_engine.layout_dag import (
    build_narrative_dag_and_ground_speakers,
    ground_speaker_via_tail_ray,
)
from prism_t_engine.pipeline import _geodesic_voronoi_owners, typeset_and_render_page
from prism_t_engine.schemas import (
    PageDOM,
    PageMetrics,
    PatchLayers,
    RenderRequest,
    RubyPair,
    StyleSpec,
    TextNode,
)
from prism_t_engine.typesetter_sdf import solve_sdf_knuth_plass_layout


def _draw_textured_character(img: np.ndarray, cx: int, cy: int, base_rgb: tuple[int, int, int]) -> None:
    cv2.circle(img, (cx, cy), 34, base_rgb, -1)
    for dy in range(-24, 25, 6):
        c = tuple(max(0, min(255, int(v * 0.65))) for v in base_rgb)
        cv2.line(img, (cx - 26, cy + dy), (cx + 26, cy + dy), c, 2)


def test_speaker_embedding_grayscale_vs_chroma_and_aside_anchoring() -> None:
    gray_img = np.full((320, 240, 3), 255, dtype=np.uint8)
    cv2.rectangle(gray_img, (10, 10), (230, 310), (0, 0, 0), 3)
    _draw_textured_character(gray_img, 80, 190, (130, 130, 130))

    vec_gray, b64_gray = ground_speaker_via_tail_ray(
        gray_img,
        tail_tip=[130.0, 95.0],
        tail_dir=[-0.45, 0.89],
        panel_box=(10, 10, 220, 300),
    )
    assert vec_gray is not None and b64_gray
    assert vec_gray.shape == (64,)
    assert abs(float(np.linalg.norm(vec_gray)) - 1.0) < 1e-4
    # On purely grayscale pages, chroma-gated hue block [16:32] must be exactly zero.
    assert np.allclose(vec_gray[16:32], 0.0)

    color_img = np.full((320, 240, 3), 255, dtype=np.uint8)
    cv2.rectangle(color_img, (10, 10), (230, 310), (0, 0, 0), 3)
    _draw_textured_character(color_img, 80, 190, (220, 40, 80))

    vec_color, b64_color = ground_speaker_via_tail_ray(
        color_img,
        tail_tip=[130.0, 95.0],
        tail_dir=[-0.45, 0.89],
        panel_box=(10, 10, 220, 300),
    )
    assert vec_color is not None and b64_color
    assert float(np.linalg.norm(vec_color[16:32])) > 0.1

    # Aside node near top-right primary bubble should be ordered immediately after it,
    # before the bottom-left primary bubble in RTL reading order.
    nodes_meta = [
        {
            "id": "p_top_right",
            "bbox": [145, 25, 70, 50],
            "bubble_kind": "speech_oval",
            "enclosed_bubble": True,
            "avg_stroke_w": 3.0,
        },
        {
            "id": "p_bot_left",
            "bbox": [25, 220, 75, 55],
            "bubble_kind": "speech_oval",
            "enclosed_bubble": True,
            "avg_stroke_w": 3.0,
        },
        {
            "id": "aside_near_tr",
            "bbox": [112, 32, 24, 22],
            "bubble_kind": "floating_sfx",
            "enclosed_bubble": False,
            "avg_stroke_w": 1.8,
        },
    ]
    ordered = build_narrative_dag_and_ground_speakers(gray_img, nodes_meta, profile="manga_rtl")
    by_id = {n["id"]: n for n in ordered}
    assert by_id["aside_near_tr"]["track"] == "aside"
    assert by_id["p_top_right"]["reading_order"] < by_id["aside_near_tr"]["reading_order"] < by_id["p_bot_left"]["reading_order"]


def test_panel_dialogue_uses_distinct_balloon_bodies_for_staggered_text():
    page = np.full((160, 240, 3), 255, dtype=np.uint8)
    right = {"id": "offer", "bbox": [170, 64, 16, 30], "bubble_kind": "speech_oval",
             "bubble_polygon": [[158, 20], [200, 20], [200, 109], [158, 109]]}
    left = {"id": "reply", "bbox": [60, 18, 15, 26], "bubble_kind": "speech_oval",
            "bubble_polygon": [[42, 10], [86, 10], [86, 52], [42, 52]]}

    def order(right_balloon, profile="manga_rtl"):
        nodes = build_narrative_dag_and_ground_speakers(page, [dict(left), dict(right_balloon)], profile)
        return [n["id"] for n in nodes]

    assert order(right) == ["offer", "reply"]
    assert order(right, "comic_ltr") == ["reply", "offer"]
    assert order(dict(right, bubble_polygon=[])) == ["reply", "offer"]
    shared = [[40, 5], [205, 5], [205, 110], [40, 110]]
    assert order(dict(right, bubble_polygon=shared)) == ["reply", "offer"]
    # A tail reaching the top of the panel away from the words cannot
    # promote the lower balloon into the upper dialogue row.
    tail = [[155, 64], [212, 10], [196, 64], [196, 110], [155, 110]]
    assert order(dict(right, bubble_polygon=tail)) == ["reply", "offer"]


def test_geodesic_voronoi_conjoined_u_shaped_bubbles() -> None:
    mask = np.zeros((100, 120), dtype=bool)
    # Left lobe extends rightwards near y=20..40 up to x=68; right lobe starts at x=75.
    # Ink wall separates them at x=69..74, and they only join at the bottom U-bridge y=72..90.
    mask[15:90, 15:42] = True
    mask[18:42, 42:69] = True
    mask[15:90, 75:108] = True
    mask[72:90, 40:80] = True

    peaks = [(25.0, 28.0, 18.0), (95.0, 28.0, 18.0)]
    owners = _geodesic_voronoi_owners(mask, peaks)
    # Point (x=64, y=28) is Euclidean-closer to (95, 28) than (25, 28) only if crossing the wall,
    # wait: let's check both (64, 28): dist to (25, 28)=39, dist to (95, 28)=31!
    # Geodesic path through U-channel takes >110px to peak 1, so it MUST belong to peak 0!
    assert owners[28, 64] == 0
    assert owners[28, 95] == 1


def test_2d_harmonic_exemplar_and_multiline_curved_spine_tps() -> None:
    from prism_t_engine.deep_fusion import apply_exemplar_stroke_shader

    roi_rgb = np.full((80, 80, 3), 245, dtype=np.uint8)
    stroke_alpha = np.zeros((80, 80), dtype=np.float32)
    stroke_alpha[12:68, 22:58] = 1.0
    for y in range(12, 68):
        t = (y - 12) / 55.0
        r = int(round(200 * (1.0 - t) + 40 * t))
        b = int(round(40 * (1.0 - t) + 200 * t))
        roi_rgb[y, 22:58] = (r, 40, b)

    spec, fusion_mode, exemplar = extract_stroke_style_and_halo(
        roi_rgb=roi_rgb,
        stroke_alpha=stroke_alpha,
        stroke_w=6.0,
        stroke_mod=0.1,
        orientation="vertical",
        bubble_kind="floating_sfx",
    )
    assert fusion_mode in ("clean_interior", "exemplar_stroke", "alpha_blended", "diegetic_planar", "occluded_z2")
    assert exemplar.shape == (32, 32, 3)
    # 2D Dirichlet harmonic extension must stay monotonically ordered top-to-bottom without 1D row wrap
    row_means = exemplar.mean(axis=1)
    assert row_means[0, 0] > row_means[16, 0] > row_means[-1, 0]
    assert row_means[0, 2] < row_means[16, 2] < row_means[-1, 2]
    assert float(np.max(exemplar.std(axis=1))) < 1.5

    # Tight-crop shader resize maps exemplar top/bottom onto the actual glyph ink bbox
    glyph_alpha = np.zeros((96, 96), dtype=np.float32)
    glyph_alpha[20:76, 32:64] = 1.0
    shader_rgba = apply_exemplar_stroke_shader(glyph_alpha, exemplar, spec)
    top_ink = shader_rgba[24:32, 38:58, :3].astype(np.float32).mean(axis=(0, 1))
    bot_ink = shader_rgba[64:72, 38:58, :3].astype(np.float32).mean(axis=(0, 1))
    assert top_ink[0] > bot_ink[0] and bot_ink[2] > top_ink[2]

    # Multi-line tight-crop curved spine warp on 2 horizontal text bands
    flat_rgba = np.zeros((100, 140, 4), dtype=np.uint8)
    cv2.putText(flat_rgba, "TOP", (28, 42), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (15, 15, 15, 255), 2, cv2.LINE_AA)
    cv2.putText(flat_rgba, "BOT", (28, 70), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (15, 15, 15, 255), 2, cv2.LINE_AA)
    xs = np.linspace(20.0, 120.0, 7)
    ys = 55.0 - 14.0 * np.sin(np.pi * (xs - 20.0) / 100.0)
    spine = np.column_stack([xs, ys])
    warped = warp_diegetic_layer_perspective_or_spine(
        flat_rgba=flat_rgba,
        roi_shape=(100, 140),
        spine_local=spine,
        vertical=False,
    )
    assert warped.shape == (100, 140, 4)
    assert int(np.count_nonzero(warped[:, :, 3] > 0)) > 60


def test_heterogeneous_z2_soft_feather_extension_and_bit_exact_preservation() -> None:
    H, W = 120, 120
    raw_rgb = np.full((H, W, 3), 248, dtype=np.uint8)
    # Dark text stroke box inside x=[25..95], y=[45..65]
    stroke_alpha = np.zeros((H, W), dtype=np.float32)
    cv2.putText(raw_rgb, "ABC", (28, 63), cv2.FONT_HERSHEY_SIMPLEX, 0.75, (15, 15, 15), 2, cv2.LINE_AA)
    gray_tmp = cv2.cvtColor(raw_rgb, cv2.COLOR_RGB2GRAY)
    stroke_alpha = np.clip((220.0 - gray_tmp.astype(np.float32)) / 200.0, 0.0, 1.0)

    # Heterogeneous anti-aliased slanted foreground ribbon crossing over text and unmasked region
    cv2.line(raw_rgb, (76, 12), (44, 108), (165, 32, 48), thickness=7, lineType=cv2.LINE_AA)
    cv2.line(raw_rgb, (78, 12), (46, 108), (130, 20, 32), thickness=3, lineType=cv2.LINE_AA)

    z2_u8, _ = extract_z2_foreground_occluders(raw_rgb, stroke_alpha, enclosed_bubble=True)
    assert z2_u8.shape == (H, W)
    # Should extract foreground ribbon crossing text, including soft anti-aliased edge (0 < v < 255)
    assert int(np.count_nonzero(z2_u8 == 255)) > 15
    assert int(np.count_nonzero((z2_u8 > 0) & (z2_u8 < 255))) > 0

    clean_z0 = np.full((H, W, 3), 248, dtype=np.uint8)
    stroke_u8 = (stroke_alpha * 255.0).astype(np.uint8)
    dom = PageDOM(
        schema_version=1,
        width=W,
        height=H,
        format_profile="manga_rtl",
        nodes=[
            TextNode(
                id="n_z2",
                reading_order=0,
                track="primary",
                bbox=[15, 10, 90, 96],
                source_text="ABC",
                target_text="测试超长文本排版覆盖前景带",
                bubble_kind="speech_oval",
                enclosed_bubble=True,
                fusion_mode="occluded_z2",
                style=StyleSpec(
                    orientation="vertical",
                    font_category="gothic",
                    source_font_size_px=18.0,
                    fg_color_rgba=[15, 15, 15, 255],
                    blend_alpha=1.0,
                ),
                patches=PatchLayers(
                    roi=[0, 0, W, H],
                    clean_z0_png_b64=encode_png_b64(clean_z0),
                    stroke_alpha_png_b64=encode_png_b64(stroke_u8),
                    z2_occluder_mask_png_b64=encode_png_b64(z2_u8),
                ),
            )
        ],
        metrics=PageMetrics(),
    )
    resp = typeset_and_render_page(
        RenderRequest(
            raw_image_png_b64=encode_png_b64(raw_rgb),
            dom=dom,
            target_lang="zh-CN",
        )
    )
    assert resp.dom.metrics.unmasked_linf == 0
    assert resp.dom.metrics.bit_exact_unmasked_ratio == 1.0


def test_multithreaded_sdf_layout_determinism() -> None:
    mask = np.zeros((140, 120), dtype=bool)
    cv2.ellipse(mask.view(np.uint8), (60, 70), (48, 58), 0.0, 0, 360, 1, -1)
    sdf = cv2.distanceTransform(mask.astype(np.uint8), cv2.DIST_L2, 5).astype(np.float32)
    style = StyleSpec(orientation="vertical", font_category="gothic", source_font_size_px=20.0)
    pairs = [RubyPair(base="测试", ruby="ce")]

    def _run(_: int):
        layout, alpha = solve_sdf_knuth_plass_layout(
            target_text="这是一段并发测试排版稳定性与字距的一致性文本。",
            ruby_pairs=pairs,
            sdf=sdf,
            pole_xy=(60.0, 70.0),
            style=style,
            enclosed_bubble=True,
        )
        return layout.lines, round(layout.font_size, 3), alpha

    with ThreadPoolExecutor(max_workers=6) as pool:
        results = list(pool.map(_run, range(18)))

    lines0, fs0, alpha0 = results[0]
    assert len(lines0) >= 1 and fs0 > 0
    for lines_i, fs_i, alpha_i in results[1:]:
        assert lines_i == lines0
        assert fs_i == fs0
        assert np.array_equal(alpha_i, alpha0)


def test_rapidocr_narrow_line_crop_no_upscale_explosion_and_seam_false_positive_rejection() -> None:
    from prism_t_engine.ocr_tps import _get_rapidocr, recognize_region_crop
    from prism_t_engine.preprocess import detect_seam_split_need

    ocr = _get_rapidocr()
    assert ocr is not None
    assert ocr.text_det.limit_type == "max"
    assert "CPUExecutionProvider" in ocr.text_det.infer.session.get_providers()
    assert "CUDAExecutionProvider" not in ocr.text_det.infer.session.get_providers()

    # Narrow 24x280 vertical crop must run cleanly without 20x+ Conv upscaling or OOM
    narrow = np.full((280, 24, 3), 248, dtype=np.uint8)
    cv2.rectangle(narrow, (6, 20), (18, 250), (20, 20, 20), -1)
    _, ent = recognize_region_crop(narrow, vertical=True, prefer_japanese=False)
    assert 0.0 <= ent <= 1.0

    # Unrelated full-bleed manga pages (flat margin on one edge, or uncorrelated patterns on both)
    rng = np.random.default_rng(7)
    page_a = np.full((200, 160, 3), 250, dtype=np.uint8)
    page_b = np.full((200, 160, 3), 250, dtype=np.uint8)
    # Page A ends with dark striped bleed; Page B starts with flat white margin -> must NOT stitch
    for x in range(0, 160, 12):
        page_a[150:, x : x + 6] = (20, 20, 20)
    assert detect_seam_split_need(page_a, page_b) is False

    # Page B starts with unrelated shifted pattern -> low/negative cross-seam correlation -> must NOT stitch
    for x in range(6, 160, 12):
        page_b[:50, x : x + 6] = (20, 20, 20)
    page_a[:150] = rng.integers(230, 255, size=(150, 160, 3), dtype=np.uint8)
    page_b[50:] = rng.integers(230, 255, size=(150, 160, 3), dtype=np.uint8)
    assert detect_seam_split_need(page_a, page_b) is False


def test_is_color_page_ignores_tiny_jpeg_chroma_specks_and_detects_real_color() -> None:
    from prism_t_engine.preprocess import is_color_page

    # Pure B&W manga page with tiny 0.15% [6, 0, 0] JPEG chroma specks in a corner logo
    bw = np.full((400, 300, 3), 255, dtype=np.uint8)
    cv2.rectangle(bw, (20, 20), (280, 380), (0, 0, 0), 3)
    bw[360:378, 20:30] = (6, 0, 0)  # 180 / 120000 = 0.15%
    assert is_color_page(bw) is False

    # Genuine color accent (>0.5% area, high CIE Lab chroma) must classify as color
    colored = bw.copy()
    colored[100:180, 100:160] = (210, 45, 55)  # 4800 / 120000 = 4%
    assert is_color_page(colored) is True


def test_bubble_contour_zero_noise_corner_bleed_conjoined_and_speedline_comb() -> None:
    from prism_t_engine.segmentation import analyze_bubble_contour_and_tail

    # 1. Clean digital zero-noise speech bubble with crisp 2px outline
    canvas = np.full((260, 260, 3), 200, dtype=np.uint8)
    cv2.ellipse(canvas, (130, 130), (70, 90), 0.0, 0, 360, (255, 255, 255), -1)
    cv2.ellipse(canvas, (130, 130), (70, 90), 0.0, 0, 360, (0, 0, 0), 3)
    cv2.rectangle(canvas, (112, 85), (148, 175), (12, 12, 12), -1)
    ink = np.ones((90, 36), dtype=np.uint8)
    poly, kind, _, _ = analyze_bubble_contour_and_tail(canvas, [112, 85, 36, 90], ink)
    assert poly and kind in ("speech_oval", "narration_box")

    # 2. Corner-bleed bubble touching 2 adjacent page edges (top + right)
    bleed = np.full((240, 240, 3), 180, dtype=np.uint8)
    cv2.ellipse(bleed, (210, 30), (95, 110), 0.0, 0, 360, (255, 255, 255), -1)
    cv2.ellipse(bleed, (210, 30), (95, 110), 0.0, 0, 360, (0, 0, 0), 3)
    cv2.rectangle(bleed, (165, 12), (225, 100), (10, 10, 10), -1)
    ink_b = np.ones((88, 60), dtype=np.uint8)
    poly_b, kind_b, _, _ = analyze_bubble_contour_and_tail(bleed, [165, 12, 60, 88], ink_b)
    assert poly_b and kind_b in ("speech_oval", "narration_box")

    # 3. Conjoined figure-8 double-lobe bubble with sibling_text_boxes
    fig8 = np.full((340, 260, 3), 170, dtype=np.uint8)
    cv2.ellipse(fig8, (130, 95), (65, 65), 0.0, 0, 360, (255, 255, 255), -1)
    cv2.ellipse(fig8, (130, 225), (65, 75), 0.0, 0, 360, (255, 255, 255), -1)
    cv2.ellipse(fig8, (130, 95), (65, 65), 0.0, 0, 360, (0, 0, 0), 3)
    cv2.ellipse(fig8, (130, 225), (65, 75), 0.0, 0, 360, (0, 0, 0), 3)
    # Open the waist between the two lobes
    cv2.rectangle(fig8, (110, 145), (150, 175), (255, 255, 255), -1)
    b1 = [105, 60, 50, 70]
    b2 = [108, 185, 44, 85]
    cv2.rectangle(fig8, (b1[0], b1[1]), (b1[0] + b1[2], b1[1] + b1[3]), (10, 10, 10), -1)
    cv2.rectangle(fig8, (b2[0], b2[1]), (b2[0] + b2[2], b2[1] + b2[3]), (10, 10, 10), -1)
    p1, k1, _, _ = analyze_bubble_contour_and_tail(fig8, b1, np.ones((b1[3], b1[2]), dtype=np.uint8), sibling_text_boxes=[b1, b2])
    p2, k2, _, _ = analyze_bubble_contour_and_tail(fig8, b2, np.ones((b2[3], b2[2]), dtype=np.uint8), sibling_text_boxes=[b1, b2])
    assert p1 and k1 != "floating_sfx"
    assert p2 and k2 != "floating_sfx"

    # 4. Comb of vertical speedline channels around floating SFX must NOT pass as shout_spiky
    comb = np.full((260, 260, 3), 255, dtype=np.uint8)
    for x in range(10, 250, 8):
        cv2.line(comb, (x, 10), (x, 205), (0, 0, 0), 3)
    cv2.line(comb, (10, 10), (250, 10), (0, 0, 0), 3)
    cv2.line(comb, (10, 240), (250, 240), (0, 0, 0), 3)
    cv2.rectangle(comb, (70, 165), (190, 225), (255, 255, 255), -1)
    cv2.putText(comb, "SFX", (82, 212), cv2.FONT_HERSHEY_SIMPLEX, 1.4, (0, 0, 0), 4)
    sfx_ink = (cv2.cvtColor(comb[170:220, 75:185], cv2.COLOR_RGB2GRAY) < 80).astype(np.uint8)
    p_comb, k_comb, _, _ = analyze_bubble_contour_and_tail(comb, [75, 170, 110, 50], sfx_ink)
    assert k_comb == "floating_sfx" and not p_comb


def test_fuse_text_line_geometry_and_vertical_column_ordering() -> None:
    from prism_t_engine.ocr_tps import _order_text_boxes_1d, fuse_text_line_geometry

    # Two distinct vertical tracks + one perpendicular horizontal cross-cutting box
    v1 = np.array([[100, 40], [122, 40], [122, 200], [100, 200]], dtype=np.float32)
    v2 = np.array([[68, 40], [90, 40], [90, 200], [68, 200]], dtype=np.float32)
    h_cross = np.array([[64, 90], [126, 90], [126, 116], [64, 116]], dtype=np.float32)
    fused = fuse_text_line_geometry([v1, v2], [h_cross], probability=None)
    assert len(fused) == 2
    for poly in fused:
        _, _, pw, ph = cv2.boundingRect(np.rint(poly).astype(np.int32))
        assert ph > pw

    # Side-by-side vertical columns with 100% Y-overlap and slight X proximity must stay RTL
    # (right column first, left column second) rather than merging into one top-to-bottom column.
    col_right = (640.0, 110.0, 672.0, 260.0, "right_col", 0.9)
    col_left = (612.0, 108.0, 646.0, 220.0, "left_col", 0.9)
    ordered = _order_text_boxes_1d([col_left, col_right], vertical=True)
    assert [t for t, _ in ordered] == ["right_col", "left_col"]


def test_stroke_style_rejects_jpeg_ringed_gray_fake_black_outline() -> None:
    roi = np.full((110, 110, 3), 255, dtype=np.uint8)
    # Thick pure-black T-glyph (horizontal bar 14px, vertical stem 18px) with sparse [38, 38, 38]
    # JPEG-ringing interior patches inside the thinner bar (med_depth slightly higher than thin edges,
    # while pure black reaches strictly deeper in the thicker stem -> q90_depth(38) <= q90_depth(0)).
    cv2.rectangle(roi, (14, 18), (96, 32), (0, 0, 0), -1)
    cv2.rectangle(roi, (44, 18), (68, 94), (0, 0, 0), -1)
    # Thin pure-black wing strokes lower black median depth while thick stem keeps black q90 high
    cv2.rectangle(roi, (14, 48), (40, 52), (0, 0, 0), -1)
    cv2.rectangle(roi, (72, 48), (96, 52), (0, 0, 0), -1)
    roi[22:28, 22:38] = (38, 38, 38)
    roi[22:28, 72:88] = (38, 38, 38)
    # Anti-aliased 1px border
    roi[17, 14:96] = (180, 180, 180)
    roi[33, 14:96] = (180, 180, 180)
    stroke_alpha = (cv2.cvtColor(roi, cv2.COLOR_RGB2GRAY) < 220).astype(np.float32)

    spec, _, _ = extract_stroke_style_and_halo(
        roi_rgb=roi,
        stroke_alpha=stroke_alpha,
        stroke_w=12.0,
        stroke_mod=0.1,
        orientation="vertical",
        bubble_kind="speech_oval",
        pigment_support=stroke_alpha > 0,
        substrate_support=stroke_alpha == 0,
    )
    assert max(spec.fg_color_rgba[:3]) <= 15
    assert spec.outline_width_px == 0.0


def test_ensure_node_patches_for_render_dark_panel_polarity_and_no_unpack_crash() -> None:
    from prism_t_engine.pipeline import _ensure_node_patches_for_render

    raw_rgb = np.full((120, 120, 3), 14, dtype=np.uint8)
    cv2.putText(raw_rgb, "HI", (38, 70), cv2.FONT_HERSHEY_SIMPLEX, 0.9, (250, 250, 250), 2, cv2.LINE_AA)
    node = TextNode(
        id="manual_dark",
        reading_order=0,
        track="primary",
        bbox=[30, 38, 56, 42],
        source_text="違う…",
        target_text="不对…",
        bubble_kind="speech_oval",
        enclosed_bubble=True,
        style=StyleSpec(orientation="vertical", fg_color_rgba=[12, 12, 14, 255]),
        patches=PatchLayers(roi=[30, 38, 56, 42]),
    )
    _ensure_node_patches_for_render(raw_rgb, node)
    assert node.patches.clean_z0_png_b64 != ""
    assert node.patches.stroke_alpha_png_b64 != ""
    assert min(node.style.fg_color_rgba[:3]) >= 200


def test_node_ids_follow_reading_order() -> None:
    from prism_t_engine.codec import encode_png_b64
    from prism_t_engine.pipeline import _compute_layout_state
    from prism_t_engine.schemas import AnalyzeRequest

    raw_rgb = np.full((300, 240, 3), 255, dtype=np.uint8)
    # Draw two distinct speech bubbles: bottom-left (supplied first) and top-right (supplied second)
    cv2.ellipse(raw_rgb, (70, 230), (45, 35), 0, 0, 360, (0, 0, 0), 2)
    cv2.ellipse(raw_rgb, (170, 70), (45, 35), 0, 0, 360, (0, 0, 0), 2)
    cv2.putText(raw_rgb, "B", (60, 238), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (0, 0, 0), 2)
    cv2.putText(raw_rgb, "A", (160, 78), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (0, 0, 0), 2)

    pre_regions = [
        {
            "bbox": [45, 210, 50, 40],
            "polygon": [[45, 210], [95, 210], [95, 250], [45, 250]],
            "orientation": "vertical",
            "source_text": "後句",
            "ocr_entropy": 0.0,
            "spine_points": [],
            "ruby_pairs": [],
        },
        {
            "bbox": [145, 50, 50, 40],
            "polygon": [[145, 50], [195, 50], [195, 90], [145, 90]],
            "orientation": "vertical",
            "source_text": "前句",
            "ocr_entropy": 0.0,
            "spine_points": [],
            "ruby_pairs": [],
        },
    ]
    req = AnalyzeRequest(image_png_b64=encode_png_b64(raw_rgb), format_profile="manga_rtl", recognize_text=True)
    layout_dom, _ = _compute_layout_state(req, pre_detected_regions=pre_regions)
    assert [(n.id, n.reading_order, n.source_text) for n in layout_dom.nodes] == [
        ("node_001", 0, "前句"),
        ("node_002", 1, "後句"),
    ]
