import hashlib
from pathlib import Path

import numpy as np
import pytest
from PIL import ImageFont
from pydantic import ValidationError

from prism_t_engine import typesetter_sdf as ts
from prism_t_engine.pipeline import harmonize_dom_nodes_typography
from prism_t_engine.schemas import StyleSpec, TextNode


def test_imported_font_is_used_and_missing_glyphs_are_reported(tmp_path, monkeypatch):
    monkeypatch.setenv('PRISM_T_DATA_DIR', str(tmp_path))
    face = ImageFont.truetype('arial.ttf' if Path('C:/Windows/Fonts/arial.ttf').exists() else 'DejaVuSans.ttf', 20)
    data = Path(face.path).read_bytes()
    ident = hashlib.sha256(data).hexdigest()
    path = tmp_path / 'fonts' / (ident + '.font')
    path.parent.mkdir()
    path.write_bytes(data)
    style = StyleSpec(font_id=ident, orientation='horizontal', size_override_px=24, manual_style=True)
    assert ts.load_font(style.font_key, 20, required_text='Prism').path == str(path)
    sdf, pole = ts.build_interior_sdf((180, 340), (0, 0), [])
    layout, ink = ts.solve_sdf_knuth_plass_layout('Prism', [], sdf, pole, style)
    assert layout.font_size == 24 and np.any(ink)
    ts.estimate_char_budget_from_sdf(sdf, "Prism", 24, style)
    with pytest.raises(ValueError, match='缺少字形'):
        ts.solve_sdf_knuth_plass_layout('感', [], sdf, pole, style)
    with pytest.raises(ValidationError):
        StyleSpec(font_id='../other')
    with pytest.raises(ValueError, match='找不到'):
        ts.load_font('user:'+'0'*64, 20)


@pytest.mark.parametrize('vertical', [False, True])
def test_manual_alignment_tracking_and_leading_survive_reflow(vertical):
    sdf, pole = ts.build_interior_sdf((320, 320), (0, 0), [])
    style = StyleSpec(orientation='vertical' if vertical else 'horizontal', tracking_em=.25,
                      leading_em=1.8, size_override_px=24, manual_style=True, source_font_size_px=12)
    starts = []
    for align in ('start', 'center', 'end'):
        style.text_align = align
        plan, ink = ts.solve_sdf_knuth_plass_layout('你好\n世界', [], sdf, pole, style)
        assert plan.lines == ['你好', '世界'] and plan.font_size == 24
        assert plan.char_spacing == .25 and plan.line_spacing == pytest.approx(1.8)
        first, second, third = plan.glyphs[:3]
        along, cross = ('y', 'x') if vertical else ('x', 'y')
        assert getattr(second, along)-getattr(first, along) == pytest.approx(30, abs=1)
        assert abs(getattr(third, cross)-getattr(first, cross)) == pytest.approx(43.2, abs=2)
        starts.append(getattr(first, along))
        assert ink.any() and not ink[sdf <= 0].any()
    assert starts[0] < starts[1] < starts[2]
    assert style.source_font_size_px == 12
    node = TextNode(id='a',style=style)
    others = [TextNode(id=str(i), style=StyleSpec(orientation=style.orientation,source_font_size_px=16)) for i in range(4)]
    harmonize_dom_nodes_typography([node,*others])
    assert node.style.source_font_size_px == 12

def test_explicit_breaks_survive_extreme_shrink():
    sdf, pole = ts.build_interior_sdf((38, 64), (0, 0), [])
    style = StyleSpec(orientation='horizontal', size_override_px=100, manual_style=True)
    layout, ink = ts.solve_sdf_knuth_plass_layout('第一行\n第二行', [], sdf, pole, style)
    assert layout.lines == ['第一行', '第二行'] and ink.any()


def test_manual_ink_and_outline_are_independent_and_multiply_group_alpha():
    from prism_t_engine.deep_fusion import apply_exemplar_stroke_shader, composite_node_layers

    glyph = np.zeros((48, 64), np.float32)
    glyph[12:36, 16:48] = 1
    texture = np.full((8, 8, 3), 255, np.uint8)
    style = StyleSpec(manual_style=True, manual_ink=True, manual_outline=True,
                      fg_color_rgba=[17, 140, 221, 128], outline_color_rgba=[220, 45, 85, 64],
                      outline_width_px=4, blend_alpha=.5)
    z1 = apply_exemplar_stroke_shader(glyph, texture, style)
    assert z1[20, 20].tolist() == [17, 140, 221, 64]
    assert z1[20, 14].tolist() == [220, 45, 85, 32]
    style.outer_outline_width_px = 2
    style.outer_outline_color_rgba = [1, 2, 3, 255]
    style.outline_color_rgba[3] = 0
    no_rim = apply_exemplar_stroke_shader(glyph, texture, style)
    assert not no_rim[glyph == 0].any()
    assert np.array_equal(no_rim[20, 20], z1[20, 20])
    style.fg_color_rgba[3] = 0
    transparent = apply_exemplar_stroke_shader(glyph, texture, style)
    assert not transparent.any()
    raw = np.arange(48 * 64 * 3, dtype=np.uint8).reshape(48, 64, 3)
    assert np.array_equal(composite_node_layers(raw, raw, np.zeros_like(glyph), transparent,
                                                None, None, style, 'clean_interior'), raw)
    style.manual_ink = False
    style.fg_color_rgba[3] = 255
    assert apply_exemplar_stroke_shader(glyph, texture, style)[20, 20, 0] > 17


def test_manual_color_restyles_unchanged_sign_unless_original_is_locked():
    from prism_t_engine.pipeline import _is_unchanged_surface_text

    node = TextNode(id='sign', bubble_kind='floating_sfx', source_text='S', target_text='S')
    assert _is_unchanged_surface_text(node)
    node.style.manual_ink = True
    assert not _is_unchanged_surface_text(node)
    node.keep_original = True
    assert _is_unchanged_surface_text(node)
