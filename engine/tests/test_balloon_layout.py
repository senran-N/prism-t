from __future__ import annotations

import cv2
import numpy as np
import pytest

from prism_t_engine import layout_dag, pipeline as pl
from prism_t_engine.balloons import dialogue_split, split_region
from prism_t_engine.codec import decode_image_b64, encode_png_b64
from prism_t_engine.schemas import AnalyzeRequest, PageDOM, RenderRequest, RubyPair, StyleSpec, TextNode
from prism_t_engine.typesetter_sdf import (
    _paragraph_cut, _tokenize_with_ruby, build_interior_sdf, solve_sdf_knuth_plass_layout,
)


def quad(x, y, w, h):
    return [[x, y], [x+w, y], [x+w, y+h], [x, y+h]]


def joined():
    lines = [[115, 30, 48, 18], [112, 52, 60, 18], [35, 115, 56, 18]]
    ink = np.zeros((140, 170), np.uint8)
    for x, y, w, h in lines:
        cv2.putText(ink, "TEST", (x-19, y+h-22), cv2.FONT_HERSHEY_SIMPLEX, .55, 1, 1)
    region = dict(bbox=[20, 20, 170, 140], polygon=quad(20, 20, 170, 140), column_boxes=lines,
                  line_polygons=[quad(*b) for b in lines], ink_mask_roi=ink, source_text="one two three",
                  line_texts=["one", "two", "three"], orientation="horizontal", spine_points=[], ruby_pairs=[])
    bubble = [quad(10, 10, 190, 160), "speech_oval", [40, 170], [0, 1]]
    return region, bubble


@pytest.mark.parametrize("scale", [1, 3])
def test_track_gap_and_notch_are_scale_independent(scale):
    mask = np.ones((180 * scale, 220 * scale), np.uint8)
    def split(boxes, vertical=True):
        return dialogue_split((np.array(boxes)*scale).tolist(), vertical, mask)
    assert split([[125, 18, 21, 92], [44, 72, 20, 80]]).groups(True) == ((0,), (1,))
    assert split([[125, 18, 21, 92], [98, 20, 21, 113]]) is None
    assert split([[50, 26, 83, 14], [84, 42, 30, 14], [40, 58, 112, 14]], False) is None
    side_by_side = [[24, 70, 80, 18], [102, 70, 75, 18]]
    assert split(side_by_side, False) is None
    mask[:40*scale, 96*scale:111*scale] = 0
    assert split(side_by_side, False).groups(False) == ((0,), (1,))


def test_one_detection_splits_ocr_ink_and_tail_without_duplication():
    region, bubble = joined()
    region["source_readings"] = [{"line_index": 2, "text": "three"}]
    (a, upper), (b, lower) = split_region(region, bubble)
    assert (a["source_text"], b["source_text"]) == ("one two", "three")
    assert a["source_readings"] == [] and b["source_readings"][0]["line_index"] == 0
    assert upper[2:] == [None, None] and lower[2:] == bubble[2:]
    assert max(y for x, y in upper[0]) < min(y for x, y in lower[0])
    merged = np.zeros_like(region["ink_mask_roi"])
    for part in (a, b):
        x, y, w, h = part["bbox"]
        merged[y-20:y-20+h, x-20:x-20+w] += part["ink_mask_roi"]
    np.testing.assert_array_equal(merged, region["ink_mask_roi"])
    region["line_texts"][1] = ""
    assert split_region(region, bubble) is None
    assert split_region(region, bubble, lambda box, v: ("reread", .2))[0][0]["source_text"] == "one reread"
    region["ruby_pairs"] = [RubyPair(base="one", ruby="1", char_end=3)]
    assert split_region(region, bubble) is None
    region.update(ruby_pairs=[], bbox=[20, 130, 170, 140])
    assert split_region(region, bubble) is None


def test_joined_turn_stays_together_in_panel(monkeypatch):
    monkeypatch.setattr(layout_dag, "extract_panel_boxes", lambda *a, **kw: [(0, 0, 250, 190)])
    nodes = [dict(id=i, bbox=b, bubble_kind="speech_oval", _dialogue_axis=1, _dialogue_group=0 if i != 1 else None)
             for i, b in enumerate([[115, 30, 48, 18], [17, 72, 60, 18], [65, 115, 56, 18]])]
    result = layout_dag.build_narrative_dag_and_ground_speakers(
        np.full((190, 250, 3), 255, np.uint8), nodes, profile="manga_rtl", is_spread=False, gutter_x=0,
    )
    ids = [m["id"] for m in result]
    assert ids.index(2) == ids.index(0) + 1


def test_analyze_exclude_and_restore_protect_ornaments_and_other_dialogue(monkeypatch):
    reg, bubble = joined()
    monkeypatch.setattr(layout_dag, "extract_panel_boxes", lambda *a, **kw: [(0, 0, 220, 190)])
    raw = np.full((190, 220, 3), 255, np.uint8)
    raw[20:160, 20:190][reg["ink_mask_roi"] > 0] = 0
    cv2.rectangle(raw, (10, 10), (200, 170), (0, 0, 0), 2)
    cv2.circle(raw, (40, 50), 8, (0, 0, 0), -1)
    monkeypatch.setattr(pl, "analyze_bubble_contour_and_tail", lambda *a, **kw: bubble)
    req = AnalyzeRequest(image_png_b64=encode_png_b64(raw), format_profile="comic_ltr", recognize_text=True)
    dom, state = pl._compute_layout_state(req, [reg])
    assert [n.source_text for n in dom.nodes] == ["one two", "three"]
    assert dom.nodes[0].bbox[0] > 95
    result = pl._restore_from_state(state, exclude_node_ids=[dom.nodes[1].id])
    assert len(result.dom.nodes) == 1
    clean = decode_image_b64(result.clean_preview_png_b64)
    assert clean[30:70, 112:173].mean() > raw[30:70, 112:173].mean()
    np.testing.assert_array_equal(clean[90:], raw[90:])
    np.testing.assert_array_equal(clean[:, :90], raw[:, :90])
    np.testing.assert_array_equal(clean[:15], raw[:15])
    assert result.dom.metrics.unmasked_linf == 0


def test_reflow_uses_complete_utterances_and_explicit_breaks():
    def cut(text, segments=None, ruby=None):
        return _paragraph_cut(text, _tokenize_with_ruby(text, ruby or []), segments, .5)
    assert cut("甲……乙……") == 3
    assert cut("Wait!\nKeep going.") == 6
    assert cut("甲乙丙丁", ["甲乙", "丙丁"]) == 2
    assert cut("甲乙丙丁", ["甲乙", "丙丁"], [RubyPair(base="乙丙", ruby="ABC", char_start=1, char_end=3)]) is None
    assert cut("甲乙丙丁", ["无关", "文本"]) is None
    assert cut("example", ["ex", "ample"]) is None


@pytest.mark.parametrize("vertical", [False, True])
def test_reflow_keeps_both_text_origins_and_ink_inside_the_bubble(vertical):
    sdf, pole = build_interior_sdf((200, 220), (0, 0), quad(10, 10, 190, 165))
    lines = [[144, 25, 20, 65], [44, 91, 20, 65]] if vertical else joined()[0]["column_boxes"]
    layout, alpha = solve_sdf_knuth_plass_layout(
        "第一句\n第二句", [], sdf, pole, StyleSpec(orientation="vertical" if vertical else "horizontal",
                                            source_font_size_px=18, font_weight=500), source_lines=lines,
    )
    assert "".join(layout.lines) == "第一句第二句"
    assert layout.font_size >= 16
    assert not alpha[sdf <= 0].any()
    first, second = layout.glyphs[0], layout.glyphs[3]
    assert first.x > 100 > second.x and first.y < 90 < second.y


@pytest.mark.parametrize("paper, pigment", [(247, 9), (10, 245)])
def test_label_restoration_does_not_erase_backing_or_screen(monkeypatch, paper, pigment):
    raw = np.repeat(((np.indices((90, 170)).sum(axis=0) % 2)*60+100).astype(np.uint8)[..., None], 3, axis=2)
    raw[30:60, 20:150] = paper
    cv2.putText(raw, "INK", (52, 53), cv2.FONT_HERSHEY_SIMPLEX, .8, (pigment,)*3, 2)
    box = [20, 30, 130, 30]
    reg = dict(bbox=box, polygon=quad(*box), column_boxes=[box], ink_mask_roi=np.ones((30, 130), np.uint8),
               source_text="INK", orientation="horizontal", spine_points=[], ruby_pairs=[])
    monkeypatch.setattr(pl, "analyze_bubble_contour_and_tail", lambda *a, **kw: [quad(20, 30, 129, 29), "speech_oval", None, None])
    req = AnalyzeRequest(image_png_b64=encode_png_b64(raw), format_profile="comic_ltr", recognize_text=True)
    _, state = pl._compute_layout_state(req, [reg])
    result = pl._restore_from_state(state)
    clean = decode_image_b64(result.clean_preview_png_b64)
    expected = raw.copy()
    expected[30:60, 20:150] = paper
    # Anti-aliased samples within paper noise remain untouched.
    unchanged = (raw == expected).all(axis=2)
    np.testing.assert_array_equal(clean[unchanged], raw[unchanged])
    assert np.max(np.abs(clean.astype(int) - expected)) <= 2
    node = result.dom.nodes[0]
    assert node.style.fg_color_rgba[:3] == [pigment]*3
    mask = decode_image_b64(node.patches.stroke_alpha_png_b64, mode="L")
    assert np.count_nonzero(raw[:, :, 0] == pigment) <= np.count_nonzero(mask) <= np.count_nonzero(~unchanged)


def test_manual_box_preserves_crossing_line_and_caches_exact_raster():
    raw = np.full((110, 210, 3), 249, np.uint8)
    raw[:, 36:38] = 0
    raw[44:63, 96:100] = 0
    node = TextNode(id="manual", bbox=[20, 20, 145, 67], target_text="新字",
                    style=StyleSpec(orientation="horizontal", font_weight=640, source_font_size_px=24))
    req = RenderRequest(raw_image_png_b64=encode_png_b64(raw), dom=PageDOM(width=210, height=110, nodes=[node]))
    result = pl.typeset_and_render_page(req)
    n = result.dom.nodes[0]
    assert n.style.font_weight == 640
    mask = decode_image_b64(n.patches.stroke_alpha_png_b64, mode="L")
    assert np.count_nonzero(mask) == 19*4
    assert result.dom.metrics.unmasked_linf == 0
    np.testing.assert_array_equal(decode_image_b64(result.composite_png_b64)[:, 36:38], raw[:, 36:38])
    req.dom = result.dom
    assert pl.typeset_and_render_page(req).composite_png_b64 == result.composite_png_b64
    empty, _, _ = pl._manual_ink(raw, (120, 20, 30, 30))
    assert not empty.any()

@pytest.mark.parametrize("scale", [1, 2])
def test_empty_manual_selections_leave_screen_gradient_and_noise_intact(scale):
    y, x = np.indices((96, 160))
    for samples in (np.where((x % 6 < 2) & (y % 6 < 2), 30, 245), x + 40,
                    np.random.default_rng(1).integers(0, 256, x.shape)):
        rgb = np.repeat(samples[:, :, None].astype(np.uint8), 3, axis=2)
        rgb = np.repeat(np.repeat(rgb, scale, axis=0), scale, axis=1)
        ink, _, _ = pl._manual_ink(rgb, (12*scale, 12*scale, 136*scale, 72*scale))
        assert not ink.any()


def test_tight_two_row_label_keeps_the_phrase_break_and_source_pitch():
    polygon = [[14, 14], [70, 14], [70, 31], [62, 31], [62, 51], [23, 51], [23, 31], [14, 31]]
    sdf, pole = build_interior_sdf((65, 85), (0, 0), polygon)
    plan, ink = solve_sdf_knuth_plass_layout(
        "你认识他们？", [], sdf, pole, StyleSpec(orientation="horizontal", source_font_size_px=18),
        source_lines=[[11, 11, 63, 24], [19, 32, 48, 22]], target_segments=["你认识", "他们？"],
    )
    assert plan.lines == ["你认识", "他们？"]
    assert plan.font_size >= 12
    assert plan.font_size * plan.line_spacing == pytest.approx(20)
    assert not ink[sdf <= 0].any()

def test_page_direction_changes_sibling_order_and_invalidates_cached_render():
    raw = np.full((160, 220, 3), 255, np.uint8)
    mask = np.zeros(raw.shape[:2], np.uint8)
    polygon = [[5, 5], [85, 5], [104, 45], [121, 5], [210, 5], [210, 150], [5, 150]]
    node = TextNode(id="both", bbox=[24, 70, 153, 18], target_text="甲。乙。", bubble_polygon=polygon,
                    source_lines=[[24, 70, 80, 18], [102, 70, 75, 18]],
                    style=StyleSpec(orientation="horizontal", source_font_size_px=18))
    node.patches.roi = [0, 0, 220, 160]
    node.patches.clean_z0_png_b64 = encode_png_b64(raw)
    node.patches.stroke_alpha_png_b64 = encode_png_b64(mask)
    req = RenderRequest(raw_image_png_b64=encode_png_b64(raw), dom=PageDOM(width=220, height=160, nodes=[node]))
    right = pl.typeset_and_render_page(req)
    assert right.dom.nodes[0].layout.glyphs[0].x > 104
    req.dom = right.dom
    req.dom.format_profile = "comic_ltr"
    left = pl.typeset_and_render_page(req)
    assert left.dom.nodes[0].layout.glyphs[0].x < 104
    req.dom.nodes[0].target_text = "甲乙丙丁"
    req.dom.nodes[0].target_segments = ["甲乙", "丙丁"]
    single = pl.typeset_and_render_page(req).dom.nodes[0].layout.glyphs
    assert abs(single[0].x - single[2].x) < 60