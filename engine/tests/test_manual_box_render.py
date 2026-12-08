from __future__ import annotations

import numpy as np

from prism_t_engine.codec import decode_image_b64, encode_png_b64
from prism_t_engine.pipeline import typeset_and_render_page
from prism_t_engine.schemas import PageDOM, PatchLayers, RenderRequest, StyleSpec, TextNode


def test_drag_closed_bubble_moves_ink_and_keeps_source_evidence_in_place() -> None:
    raw = np.full((96, 240, 3), 255, np.uint8)
    raw[34:38, 23:30] = 12
    source = [16, 24, 64, 48]
    clean = np.full((64, 80, 3), 255, np.uint8)
    alpha = np.zeros((64, 80), np.uint8)
    alpha[18:22, 15:22] = 255
    node = TextNode(
        id="dialogue", bbox=source, target_text="AB",
        bubble_polygon=[[16, 24], [80, 24], [80, 72], [16, 72]],
        style=StyleSpec(orientation="horizontal"),
        patches=PatchLayers(roi=[8, 16, 80, 64], clean_z0_png_b64=encode_png_b64(clean),
                            stroke_alpha_png_b64=encode_png_b64(alpha),
                            source_observed_ink_png_b64=encode_png_b64(alpha),
                            shading_map_png_b64=encode_png_b64(np.full_like(clean, 220))),
    )
    request = RenderRequest(raw_image_png_b64=encode_png_b64(raw),
                            dom=PageDOM(width=240, height=96, nodes=[node]))
    first = typeset_and_render_page(request)
    request.dom = first.dom
    request.dom.nodes[0].bbox = [176, 28, 44, 32]
    moved = typeset_and_render_page(request)
    result = decode_image_b64(moved.composite_png_b64, mode="RGB")
    pixels = (result != 255).any(axis=2)
    assert pixels[28:60, 176:220].any()
    assert not pixels[:, :176].any()
    assert not pixels[:, 220:].any()
    patches = moved.dom.nodes[0].patches
    rx, ry, rw, rh = patches.roi
    for field in (patches.stroke_alpha_png_b64, patches.source_observed_ink_png_b64):
        mask = decode_image_b64(field, mode="L")
        assert mask.shape == (rh, rw)
        ys, xs = np.where(mask > 0)
        assert (xs.min() + rx, ys.min() + ry, xs.max() + rx, ys.max() + ry) == (23, 34, 29, 37)
    shade = decode_image_b64(patches.shading_map_png_b64, mode="RGB")
    assert shade[34 - ry, 23 - rx, 0] == 220
    assert shade[28 - ry, 176 - rx, 0] == 255
    request.dom = moved.dom
    request.dom.nodes[0].bbox = source
    restored = typeset_and_render_page(request)
    np.testing.assert_array_equal(decode_image_b64(restored.composite_png_b64), decode_image_b64(first.composite_png_b64))


def test_manual_box_add_move_and_delete_preserve_linf_zero() -> None:
    rng = np.random.default_rng(7)
    raw = rng.integers(200, 245, size=(140, 160, 3), dtype=np.uint8)
    # Draw dark fake text strokes inside [20, 20, 50, 40]
    raw[30:48, 30:60] = 25
    raw_b64 = encode_png_b64(raw)

    # 1. User manually draws a brand-new box with empty patches
    manual_node = TextNode(
        id="manual_1",
        reading_order=0,
        bbox=[20, 20, 50, 40],
        source_text="",
        target_text="手动框",
        bubble_kind="speech_oval",
        restoration_path="lama_masked",
        style=StyleSpec(orientation="horizontal", font_category="gothic"),
    )
    dom = PageDOM(width=160, height=140, format_profile="manga_rtl", nodes=[manual_node])
    resp = typeset_and_render_page(
        RenderRequest(raw_image_png_b64=raw_b64, dom=dom, target_lang="zh-CN")
    )
    assert resp.dom.metrics.unmasked_linf == 0
    assert resp.dom.metrics.bit_exact_unmasked_ratio == 1.0
    assert resp.dom.nodes[0].patches.clean_z0_png_b64 != ""
    assert resp.dom.nodes[0].patches.roi[2] >= 50

    # 2. User drags/resizes that box to a new position outside old ROI
    moved_dom = resp.dom.model_copy(deep=True)
    moved_dom.nodes[0].bbox = [90, 70, 55, 45]
    moved_dom.nodes[0].bubble_polygon = []
    moved_resp = typeset_and_render_page(
        RenderRequest(raw_image_png_b64=raw_b64, dom=moved_dom, target_lang="zh-CN")
    )
    assert moved_resp.dom.metrics.unmasked_linf == 0
    assert moved_resp.dom.metrics.bit_exact_unmasked_ratio == 1.0
    nx0, ny0, nw, nh = moved_resp.dom.nodes[0].patches.roi
    assert nx0 <= 20 and ny0 <= 20 and (nx0 + nw) >= 145 and (ny0 + nh) >= 115

    # 3. User deletes the node -> composite must match raw bit-for-bit
    del_dom = moved_resp.dom.model_copy(deep=True)
    del_dom.nodes = []
    del_resp = typeset_and_render_page(
        RenderRequest(raw_image_png_b64=raw_b64, dom=del_dom, target_lang="zh-CN")
    )
    comp = decode_image_b64(del_resp.composite_png_b64, mode="RGB")
    assert int(np.max(np.abs(comp.astype(np.int16) - raw.astype(np.int16)))) == 0
