import cv2
import numpy as np
import pytest

from prism_t_engine.deep_fusion import composite_node_layers
from prism_t_engine.restoration import restore_clean_plate_roi, fisher_g_survival
from prism_t_engine.schemas import StyleSpec
from prism_t_engine.learned import complete_light_ink_marks, dark_texture_radius, learned_clean_plate, learned_clean_plate_full_context, light_ink_on_dark_substrate, light_ink_outline_domain, missing_text_polygons, recover_closed_light_outlines, text_line_polygons
from prism_t_engine.models import model_path
from prism_t_engine.paper_lettering import (
    _colour_ink, _dense_paper_fringe, _paper_ink, paper_source_rows, recover_scanned_balloon, recover_scanned_caption,
    balanced_caption_ribbons, recover_numbered_footer, split_scanned_caption_panels,
)


def test_scanned_balloon_finds_dark_lettering_without_erasing_colored_paper():
    for scale in (1, 2):
        page = np.full((104*scale, 184*scale, 3), [37, 46, 51], dtype=np.uint8)
        paper = np.zeros(page.shape[:2], np.uint8)
        cv2.ellipse(paper, (88*scale, 51*scale), (53*scale, 32*scale), 0, 0, 360, 1, -1)
        page[paper > 0] = [216, 220, 176]
        letter = np.zeros_like(paper)
        tracks = []
        for y in (39, 55):
            for x in (57, 73, 89, 105):
                letter[y*scale:(y+9)*scale, x*scale:(x+3)*scale] = 1
            tracks.append([50*scale, (y-3)*scale, 80*scale, 14*scale])
        page[letter > 0] = [47, 58, 56]
        x, y, w, h = [v*scale for v in (42, 29, 96, 44)]
        _, alpha = recover_scanned_balloon(page, [x, y, w, h], tracks)
        np.testing.assert_array_equal(alpha, letter[y:y+h, x:x+w])
        # A bright strip that touches the context boundary is still open art.
        page[20*scale:85*scale] = [216, 220, 176]
        page[letter > 0] = [47, 58, 56]
        assert recover_scanned_balloon(page, [x, y, w, h], tracks) is None


def test_scanned_caption_keeps_panel_rules_and_large_embedded_mark():
    for scale in (1, 2):
        page = np.full((91*scale, 160*scale, 3), [160, 110, 95], dtype=np.uint8)
        page[30*scale:64*scale] = [247, 248, 233]
        # The panel rules are inside the candidate box, including their
        # border next to the printed paper.
        rules = np.zeros(page.shape[:2], np.uint8)
        rules[29*scale:31*scale] = 1
        rules[63*scale:65*scale] = 1
        page[rules > 0] = [43, 51, 47]
        legend = np.zeros_like(rules)
        cv2.ellipse(legend, (20*scale, 47*scale), (7*scale, 12*scale), 0, 0, 360, 1, scale)
        page[legend > 0] = [70, 71, 63]
        ink = np.zeros_like(rules)
        for y in (35, 50):
            for x in range(36, 144, 8):
                ink[y*scale:(y+9)*scale, x*scale:(x+3)*scale] = 1
        page[ink > 0] = [75, 75, 68]
        x, y, w, h = [value*scale for value in (5, 27, 145, 40)]
        tracks = [[30*scale, yy*scale, 115*scale, 12*scale] for yy in (34, 49)]
        recovered, (left, top, substrate), protected_ordinal = recover_scanned_caption(page, [x, y, w, h], tracks)
        assert not protected_ordinal
        np.testing.assert_array_equal(recovered, ink[y:y+h, x:x+w])
        assert left == x
        assert not np.any(rules[top:top+len(substrate), x:x+w] & substrate)
        assert not np.any(legend[top:top+len(substrate), x:x+w] & substrate)
        page[30*scale:64*scale] = [160, 110, 95]
        page[ink > 0] = [75, 75, 68]
        assert recover_scanned_caption(page, [x, y, w, h], tracks) is None


def test_single_panel_caption_keeps_leading_ordinal_and_recovers_a_clipped_trailing_letter():
    for scale in (1, 2):
        page = np.full((76*scale, 180*scale, 3), [160, 110, 95], np.uint8)
        page[20*scale:57*scale] = [247, 248, 233]
        for y in (23, 40):
            for x in range(36, 144, 8):
                page[y*scale:(y+10)*scale, x*scale:(x+3)*scale] = 70
        ordinal = np.s_[23*scale:51*scale, 16*scale:25*scale]
        trailing = np.s_[23*scale:51*scale, 150*scale:156*scale]
        page[ordinal] = 50
        page[trailing] = 50
        tracks = [[30*scale, y*scale, 114*scale, 13*scale] for y in (22, 39)]
        # A detector clipped at the divider can still graze the leading digit.
        tracks.append([0, 39*scale, 18*scale, 13*scale])
        old, _, _ = recover_scanned_caption(page, [0, 17*scale, page.shape[1], 43*scale], tracks)
        new, _, protected_ordinal = recover_scanned_caption(page, [0, 17*scale, page.shape[1], 43*scale], tracks, single_panel=True)
        assert protected_ordinal
        assert not old[6*scale:34*scale, 150*scale:156*scale].any()
        assert new[6*scale:34*scale, 150*scale:156*scale].all()
        assert not new[:, 16*scale:25*scale].any()
        # The lower row can also have a single detector that covers the digit.
        tracks[-1] = [0, 39*scale, 144*scale, 13*scale]
        new, _, protected_ordinal = recover_scanned_caption(page, [0, 17*scale, page.shape[1], 43*scale], tracks, single_panel=True)
        assert protected_ordinal
        assert not new[:, 16*scale:25*scale].any()
        assert new[6*scale:34*scale, 150*scale:156*scale].all()


def test_balanced_caption_ribbons_use_shared_height_without_touching_panel_notches():
    for scale in (1, 2):
        domain = np.zeros((48*scale, 203*scale), bool)
        domain[8*scale:41*scale, 18*scale:194*scale] = True
        domain[8*scale:16*scale, 110*scale:120*scale] = False
        domain[34*scale:41*scale, 10*scale:38*scale] = False
        source = [[20*scale, 9*scale, 80*scale, 6*scale], [36*scale, 22*scale, 143*scale, 14*scale]]
        rows = balanced_caption_ribbons(domain, source)
        assert len(rows) == 2 and rows[0][3] == rows[1][3] >= 9*scale
        assert rows[0][1] + rows[0][3] <= rows[1][1]
        for x, y, w, h in rows:
            assert domain[y:y+h, x:x+w].all()


def test_numbered_page_separates_leading_ordinal_from_panel_rule_and_caption():
    for scale in (1, 2):
        page = np.full((80*scale, 180*scale, 3), [160, 110, 95], np.uint8)
        page[20*scale:60*scale] = [247, 248, 233]
        page[:, :3*scale] = 45
        body = np.zeros(page.shape[:2], bool)
        for y in (27, 43):
            for x in range(35, 150, 8):
                body[y*scale:(y+10)*scale, x*scale:(x+3)*scale] = True
        page[body] = 71
        panel_number = np.zeros(page.shape[:2], np.uint8)
        cv2.ellipse(panel_number, (17*scale, 40*scale), (8*scale, 14*scale), 0, 0, 360, 1, scale)
        page[panel_number > 0] = 65
        box = [0, 18*scale, page.shape[1], 44*scale]
        tracks = [[0, y*scale, 152*scale, 12*scale] for y in (26, 42)]
        ink, (x, top, domain), protected = recover_scanned_caption(page, box, tracks, numbered_page=True)
        assert protected
        np.testing.assert_array_equal(ink, body[box[1]:box[1]+box[3]])
        assert not np.any(domain & (panel_number[top:top+len(domain), x:] > 0))
        page[panel_number > 0] = [247, 248, 233]
        _, _, protected = recover_scanned_caption(page, box, tracks, numbered_page=True)
        assert not protected


def test_scanned_caption_render_keeps_all_ink_on_the_measured_paper():
    from prism_t_engine.codec import decode_image_b64, encode_png_b64
    from prism_t_engine.pipeline import _ensure_node_patches_for_render, _render_node_ink
    from prism_t_engine.schemas import PatchLayers, TextNode

    domain = np.zeros((76, 210), np.uint8)
    domain[15:55, 12:192] = 255
    domain[15:55, 12:45] = 0  # printed panel number
    domain[15:22, 166:192] = 0  # protruding frame line
    stroke = np.zeros_like(domain)
    stroke[22:31, 50:181] = 255
    stroke[39:50, 50:182] = 255
    plate = np.full((*domain.shape, 3), 252, np.uint8)
    plate[domain == 0] = [65, 45, 32]
    node = TextNode(
        id="caption", bbox=[10, 12, 190, 45], bubble_kind="floating_sfx",
        source_lines=[[14, 15, 192, 22], [14, 33, 192, 24]],
        target_text="这里有两行旁白。请保留右侧的画格边线。",
        style=StyleSpec(orientation="horizontal", source_font_size_px=19, outline_width_px=1.0),
        patches=PatchLayers(roi=[0, 0, 210, 76], lettering_domain_png_b64=encode_png_b64(domain)),
    )
    z1 = _render_node_ink(node, plate, stroke)
    assert "".join(node.layout.lines) == node.target_text
    assert len(node.layout.lines) == 2
    assert np.any(z1[:, :, 3]) and not np.any(z1[domain == 0])
    node.patches.clean_z0_png_b64 = encode_png_b64(plate)
    node.patches.stroke_alpha_png_b64 = encode_png_b64(stroke)
    node.bbox[2] += 40
    raw = np.pad(plate, ((0, 0), (0, 60), (0, 0)), constant_values=25)
    _ensure_node_patches_for_render(raw, node)
    enlarged = decode_image_b64(node.patches.lettering_domain_png_b64, mode="L")
    np.testing.assert_array_equal(enlarged[:, :210], domain)
    assert not enlarged[:, 210:].any()


def test_vertical_effect_render_respects_the_measured_lettering_domain():
    from prism_t_engine.pipeline import _render_node_ink, encode_png_b64
    from prism_t_engine.schemas import PatchLayers, TextNode

    shape = (140, 110)
    domain = np.zeros(shape, np.uint8)
    domain[24:126, 30:78] = 255
    plate = np.full((*shape, 3), 249, np.uint8)
    stroke = np.zeros(shape, np.uint8)
    stroke[26:122, 38:45] = 255
    node = TextNode(
        id="effect", bbox=[15, 9, 80, 126], bubble_kind="floating_sfx",
        source_lines=[[38, 26, 8, 35], [42, 65, 7, 55]], target_text="啪啪",
        style=StyleSpec(orientation="vertical", source_font_size_px=60),
        patches=PatchLayers(roi=[0, 0, 110, 140], lettering_domain_png_b64=encode_png_b64(domain)),
    )
    z1 = _render_node_ink(node, plate, stroke)
    assert node.layout.lines == [node.target_text]
    assert node.layout.glyphs[0].y < node.layout.glyphs[1].y
    assert z1[:, :, 3].any() and not z1[domain == 0, 3].any()
    ys, xs = np.nonzero((z1[:, :, 3] > 0) & (stroke == 0))
    paper_edge = (ys[-1], xs[-1])
    plate[paper_edge] = 18
    node.patches.rendered_z1_png_b64 = ""
    protected = _render_node_ink(node, plate, stroke)
    assert protected[paper_edge][3] == 0
    assert node.layout.lines == [node.target_text]


def test_scanned_caption_splits_only_at_a_gutter_continuing_into_the_panel_above():
    for scale in (1, 2):
        page = np.full((140*scale, 420*scale, 3), [122, 101, 88], dtype=np.uint8)
        page[61*scale:96*scale, :] = [251, 250, 248]
        for y in (64, 80):
            for x in (*range(26, 199, 10), *range(225, 386, 10)):
                page[y*scale:(y+10)*scale, x*scale:(x+3)*scale] = [35, 41, 37]
        x, y, w, h = [v*scale for v in (20, 60, 375, 38)]
        region = {"orientation": "horizontal", "bbox": [x,y,w,h],
                  "column_boxes": [[x, line*scale, w, 15*scale] for line in (62, 78)]}
        assert split_scanned_caption_panels(page, region) == [region]

        page[18*scale:61*scale, 208*scale:211*scale] = [255, 255, 255]
        a, b = split_scanned_caption_panels(page, region)
        assert a["bbox"][0] + a["bbox"][2] == 208*scale
        assert b["bbox"][0] == 211*scale
        assert a["caption_group"] == b["caption_group"]
        assert len(a["column_boxes"]) == len(b["column_boxes"]) == 2
        assert a["ink_mask_roi"].any() and b["ink_mask_roi"].any()


def test_paper_rows_keep_lettering_tracks_separate_from_scan_specks():
    for scale in (1, 3):
        ink = np.zeros((82*scale, 100*scale), dtype=bool)
        for y, width in [(8, 77), (26, 86), (44, 80), (62, 59)]:
            ink[y*scale:(y+10)*scale, 4*scale:width*scale] = True
        ink[53*scale:56*scale, 84*scale:87*scale] = True
        ink[23*scale:24*scale, 10*scale:11*scale] = True
        rows = paper_source_rows(ink, (40, 100), scale, 14*scale)
        assert len(rows) == 4
        assert all(rows[i][1] + rows[i][3] <= rows[i+1][1] for i in range(len(rows)-1))
        assert rows[2][0] + rows[2][2] == 40 + 87*scale
        assert paper_source_rows(ink[:22*scale], (40, 100), scale, 14*scale) == []


def test_numbered_footer_separates_detached_art_credit_and_last_single_line():
    for scale in (1, 2):
        page = np.full((146*scale, 460*scale, 3), 251, np.uint8)
        for left in (10, 158, 306):
            page[10*scale:100*scale, left*scale:(left+139)*scale] = [85, 100, 121]
            page[10*scale:100*scale, left*scale:(left+2)*scale] = 35
            page[98*scale:100*scale, left*scale:(left+139)*scale] = 35
            page[103*scale:126*scale, (left+1)*scale:(left+9)*scale] = 42
            page[103*scale:126*scale, (left+11)*scale:(left+17)*scale] = 42
            for y in (104, 117) if left < 306 else (104,):
                for x in range(left+22, left+134, 9):
                    page[y*scale:(y+8)*scale, x*scale:(x+3)*scale] = 31
        page[79*scale:86*scale, 181*scale:203*scale] = 24
        box = [25*scale, 75*scale, 417*scale, 56*scale]
        tracks = [(180, 76, 26, 13), (27, 102, 410, 12), (27, 115, 265, 12)]
        lines = [[v*scale for v in track] for track in tracks]
        quads = [[[x, y], [x+w, y], [x+w, y+h], [x, y+h]] for x, y, w, h in lines]
        region = {"bbox": box, "orientation": "horizontal", "column_boxes": lines,
                  "line_polygons": quads, "detector_polygons": quads,
                  "ink_mask_roi": (page[75*scale:131*scale, 25*scale:442*scale, 0] < 31).astype(np.uint8)}
        credit, *parts = recover_numbered_footer(page, [region])
        assert credit["bbox"] == lines[0] and not credit.get("caption_group")
        assert len(parts) == 3
        assert [len(p["column_boxes"]) for p in parts] == [2, 2, 1]
        assert len({p["caption_group"] for p in parts}) == 1
        for part, panel_left in zip(parts, (10, 158, 306)):
            left, top, _, _ = part["bbox"]
            assert left >= (panel_left+17)*scale and top >= 100*scale
            assert part["ink_mask_roi"].any()

        page[:100*scale] = 94
        assert recover_numbered_footer(page, [region]) == [region]


def test_footer_row_projection_recovers_a_short_second_line():
    ink = np.zeros((45, 150), dtype=np.uint8)
    ink[3:14, 3:144] = 1
    ink[20:32, 4:48] = 1
    assert paper_source_rows(ink, (0, 0), 1, 15, stabilize_density=True) == [
        [3, 3, 141, 11], [4, 20, 44, 12],
    ]


def test_dense_paper_fringe_preserves_the_contour_and_detached_mark():
    rgb = np.full((80, 100, 3), [251, 253, 226], dtype=np.uint8)
    ink = np.zeros(rgb.shape[:2], dtype=bool)
    ink[15:28, 28:34] = True
    ink[42:56, 43:49] = True
    rgb[ink] = [50, 51, 41]
    rgb[15:28, 34] = [204, 211, 190]
    rgb[42:56, 49] = [204, 211, 190]
    rgb[46:50, 54] = [96, 100, 90]
    substrate = np.ones_like(ink)
    substrate[42:56, 49] = False
    rows = [[12, 12, 70, 18], [12, 38, 70, 22]]
    result = _dense_paper_fringe(rgb, ink, substrate, rows, (0, 0), 2.0)
    assert np.all(result[ink])
    assert np.all(result[15:28, 34])
    assert not np.any(result[42:56, 49])
    assert not np.any(result[46:50, 54])


def test_textured_light_ink_requires_both_detector_support_and_dark_surroundings():
    for scale in (1, 2):
        gray = np.full((90*scale, 140*scale), 20, dtype=np.uint8)
        glyph = np.zeros(gray.shape, dtype=bool)
        glyph[25*scale:65*scale, 35*scale:49*scale] = True
        gray[glyph] = 180
        gray[20*scale:70*scale, 75*scale:110*scale] = 240
        evidence = np.zeros_like(glyph)
        evidence[25*scale:65*scale, 35*scale:44*scale] = True
        evidence[35*scale:65*scale, 85*scale:94*scale] = True
        np.testing.assert_array_equal(light_ink_on_dark_substrate(gray, evidence), glyph)
        # A flat page has no dark texture to filter before an alternate inference.
        assert dark_texture_radius(np.full_like(gray, 20), 128) == 0


def test_dark_outline_ends_at_the_measured_substrate():
    from scipy.ndimage import distance_transform_edt

    for scale in (1, 2):
        ink = np.zeros((76*scale, 90*scale), dtype=bool)
        ink[20*scale:56*scale, 25*scale:49*scale] = True
        distance = distance_transform_edt(~ink)
        outline = (distance > 0) & (distance <= 3*scale)
        rgb = np.full((*ink.shape, 3), 70, dtype=np.uint8)
        rgb[ink] = 215
        rgb[outline] = 5
        recovered, has_outline = light_ink_outline_domain(rgb, ink)
        assert has_outline
        np.testing.assert_array_equal(recovered, ink | outline)
        rgb[outline] = 70
        domain, has_outline = light_ink_outline_domain(rgb, ink)
        assert not has_outline
        assert np.array_equal(domain, distance <= np.sqrt(2.0))


@pytest.mark.parametrize("period", [3, 6])
def test_closed_light_outline_requires_repeated_dark_centers_within_track(period):
    yy, xx = np.indices((180, 110))
    halftone = np.rint(115 + 45*np.cos(2*np.pi*(yy+xx)/period) + 45*np.cos(2*np.pi*(yy-xx)/period)).astype(np.uint8)
    track = (xx >= 32) & (xx < 72)
    letters = [(52, 32), (52, 72), (52, 112)]
    gray = halftone.copy()
    for center in letters + [(91, 72)]:
        cv2.circle(gray, center, 12, 255, -1, cv2.LINE_AA)
        cv2.circle(gray, center, 8, 10, -1, cv2.LINE_AA)
    cv2.circle(gray, (51, 149), 9, 255, -1, cv2.LINE_AA)

    outlines = recover_closed_light_outlines(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB), track)
    assert outlines is not None
    support, fill, rim, rim_width = outlines
    assert all(support[y, x] and support[y, x + 10] for x, y in letters)
    assert max(fill) < min(rim) and rim_width > 0
    assert not support[149, 51]
    assert not np.any(support & ~track)
    assert recover_closed_light_outlines(cv2.cvtColor(halftone, cv2.COLOR_GRAY2RGB), track) is None


def test_outlined_continuation_recovers_dark_stroke_when_white_rim_merges():
    yy, xx = np.indices((220, 110))
    gray = np.rint(115 + 45*np.cos(2*np.pi*(yy+xx)/6) + 45*np.cos(2*np.pi*(yy-xx)/6)).astype(np.uint8)
    track = (xx >= 32) & (xx < 72) & (yy > 10) & (yy < 130)
    continuation = (xx >= 32) & (xx < 72) & (yy > 10) & (yy < 200)
    for center in [(52, 32), (52, 72), (52, 112), (91, 72)]:
        cv2.circle(gray, center, 12, 255, -1, cv2.LINE_AA)
        cv2.circle(gray, center, 8, 10, -1, cv2.LINE_AA)
    cv2.rectangle(gray, (46, 138), (80, 171), 255, -1)
    cv2.line(gray, (53, 144), (53, 163), 10, 3, cv2.LINE_AA)
    cv2.circle(gray, (52, 182), 6, 255, -1, cv2.LINE_AA)
    cv2.circle(gray, (52, 182), 3, 10, -1, cv2.LINE_AA)

    outlines = recover_closed_light_outlines(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB), track, continuation)
    assert outlines is not None
    ink = outlines[0]
    assert ink[150, 53] and ink[182, 52]
    assert not ink[150, 69] and not ink[72, 91]


def test_outlined_column_geometry_keeps_unattached_marks_out_of_crop():
    from prism_t_engine.pipeline import _expand_outlined_column_geometry

    ink = np.zeros((210, 100), bool)
    ink[31:151, 40:47] = True
    ink[185:190, 40:47] = True
    boxes = [[33, 34, 18, 45], [43, 194, 3, 16]]
    assert _expand_outlined_column_geometry(boxes, ink, (0, 0)) == [[33, 31, 18, 120], [43, 194, 3, 16]]
    assert boxes == [[33, 34, 18, 45], [43, 194, 3, 16]]


def test_outlined_exclamation_requires_a_unique_aligned_dot_under_every_stem():
    from prism_t_engine.learned import recover_outlined_exclamations

    gray = np.full((125, 165), 75, np.uint8)
    boxes = []
    for x in (45, 65, 85):
        cv2.line(gray, (x, 22), (x, 57), 255, 15)
        cv2.circle(gray, (x, 70), 7, 255, -1)
        cv2.line(gray, (x, 22), (x, 57), 0, 5)
        cv2.circle(gray, (x, 70), 3, 0, -1)
        boxes.append([x - 4, 17, 9, 46])
    result = recover_outlined_exclamations(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB), boxes)
    assert result is not None
    ink, expanded = result
    assert len(expanded) == 3 and all(y + h > 73 for _, y, _, h in expanded)
    assert all(ink[70, x] for x in (45, 65, 85))
    assert not ink[70, 55]
    gray[65:76, 79:92] = 255
    assert recover_outlined_exclamations(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB), boxes) is None


@pytest.mark.parametrize("scale", [1, 2])
def test_narrow_white_bubble_recovers_only_enclosed_text_on_a_screened_panel(scale):
    from prism_t_engine.segmentation import recover_narrow_light_bubble

    yy, xx = np.indices((226 * scale, 230 * scale))
    screened = np.where(((xx // scale + yy // scale) % 4) < 2, 117, 220).astype(np.uint8)
    gray = screened.copy()
    center = (94 * scale, 111 * scale)
    cv2.ellipse(gray, center, (25 * scale, 83 * scale), 0, 0, 360, 24, -1)
    cv2.ellipse(gray, center, (22 * scale, 81 * scale), 0, 0, 360, 250, -1)
    letters = np.zeros_like(gray)
    for row in (69, 98, 129, 155):
        cv2.line(letters, (86 * scale, row * scale), (101 * scale, (row + 2) * scale), 255, 3 * scale, cv2.LINE_AA)
        cv2.line(letters, (89 * scale, (row + 2) * scale), (99 * scale, (row + 8) * scale), 255, 3 * scale, cv2.LINE_AA)
    gray[letters > 0] = np.rint(250 * (1 - letters[letters > 0] / 255)).astype(np.uint8)
    box = [v * scale for v in (70, 43, 48, 134)]
    result = recover_narrow_light_bubble(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB), box)
    assert result is not None
    _, (x, y, mask) = result
    h, w = mask.shape
    reference = letters[y:y+h, x:x+w]
    assert np.all(mask[reference >= 250])
    assert not np.any(mask & (reference == 0))
    screened[letters > 0] = gray[letters > 0]
    assert recover_narrow_light_bubble(cv2.cvtColor(screened, cv2.COLOR_GRAY2RGB), box) is None


def test_light_marks_extend_only_along_the_observed_pitch_and_pigment():
    for scale in (1, 2):
        raw = np.full((80*scale, 130*scale), 26, dtype=np.uint8)
        seeds = np.zeros_like(raw)
        for x, y in [(42, 35), (62, 37)]:
            cv2.circle(seeds, (x*scale, y*scale), 5*scale, 1, thickness=-1)
        raw[seeds > 0] = 169
        last = np.zeros_like(raw)
        cv2.circle(last, (82*scale, 39*scale), 4*scale, 1, thickness=-1)
        raw[last > 0] = 169
        cv2.circle(raw, (22*scale, 33*scale), 4*scale, 220, thickness=-1)
        cv2.circle(raw, (82*scale, 54*scale), 4*scale, 169, thickness=-1)
        track = np.array([[36, 28], [62, 30], [62, 45], [36, 43]], np.float32) * scale
        mark_groups = []
        completed, lines = complete_light_ink_marks(raw, seeds > 0, [track], mark_groups)
        np.testing.assert_array_equal(completed, (seeds | last) > 0)
        assert cv2.pointPolygonTest(lines[0], (82.*scale, 39.*scale), False) >= 0
        assert len(mark_groups) == 1 and len(mark_groups[0]) == 3


def test_trailing_light_marks_require_a_separate_owned_preceding_track():
    from prism_t_engine.pipeline import _trailing_light_mark_count

    dots = np.array([[54, 36], [64, 36], [74, 37]], np.float32)
    preceding = [[4, 16], [48, 16], [48, 39], [4, 39]]
    trailing = [[51, 32], [77, 32], [77, 42], [51, 42]]
    assert _trailing_light_mark_count([preceding, trailing], [dots]) == 3
    assert _trailing_light_mark_count([trailing], [dots]) == 0
    assert _trailing_light_mark_count([preceding, trailing], [dots + [0, 18]]) == 0


def test_printed_outline_is_recovered_without_claiming_frame_or_glyph_counter():
    for scale in (1, 2):
        gray = np.full((72 * scale, 160 * scale), 20, dtype=np.uint8)
        paper = np.array([[10, 8], [150, 8], [150, 64], [10, 64]], dtype=np.int32) * scale
        cv2.fillConvexPoly(gray, paper, 235)
        expected = np.zeros_like(gray)
        cv2.rectangle(expected, (40 * scale, 23 * scale), (122 * scale, 47 * scale), 1, 2 * scale)
        gray[expected > 0] = 140
        line = np.float32([[36, 20], [127, 20], [127, 50], [36, 50]]) * scale
        evidence = _paper_ink(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB), paper, line, float(scale))
        assert evidence is not None
        mask, substrate = evidence
        np.testing.assert_array_equal(mask, expected > 0)
        assert not np.any(mask & ~substrate)


def test_coloured_lettering_completes_truncated_title_and_keeps_paper_frame():
    for scale in (1, 2):
        rgb = np.full((60 * scale, 224 * scale, 3), (24, 51, 84), dtype=np.uint8)
        frame = np.array([[16, 7], [205, 7], [205, 52], [16, 52]], dtype=np.int32) * scale
        cv2.fillConvexPoly(rgb, frame, (148, 67, 37))
        inner = np.array([[19, 10], [202, 10], [202, 49], [19, 49]], dtype=np.int32) * scale
        cv2.fillConvexPoly(rgb, inner, (251, 231, 193))
        expected = np.zeros(rgb.shape[:2], dtype=np.uint8)
        cv2.rectangle(expected, (29*scale, 18*scale), (58*scale, 39*scale), 1, -1)
        cv2.rectangle(expected, (93*scale, 18*scale), (128*scale, 39*scale), 1, -1)
        cv2.rectangle(expected, (151*scale, 18*scale), (182*scale, 39*scale), 1, -1)
        rgb[expected > 0] = (155, 60, 30)
        cv2.rectangle(expected, (75*scale, 23*scale), (82*scale, 35*scale), 1, -1)
        cv2.rectangle(rgb, (75*scale, 23*scale), (82*scale, 35*scale), (38, 87, 121), -1)
        lab = cv2.cvtColor(rgb.astype(np.float32) / 255, cv2.COLOR_RGB2LAB)
        line = slice(49 * scale, 190 * scale)
        observed = np.zeros_like(expected, dtype=bool)
        observed[:, line] = expected[:, line] > 0
        evidence = _colour_ink(lab, line, observed, float(scale))
        assert evidence is not None
        mask, substrate = evidence
        np.testing.assert_array_equal(mask, expected > 0)
        assert not np.any(mask & ~substrate)


def test_real_restoration_cannot_expand_alpha_support():
    raw = np.full((31,31,3),240,np.uint8)
    raw[14:17,14:17] = 230
    raw[15,15] = 0
    alpha = np.zeros((31,31),np.float32)
    alpha[15,15] = 1
    clean, _, _, _ = restore_clean_plate_roi(raw,alpha)
    layer = np.zeros((31,31,4),np.uint8)
    out = composite_node_layers(raw,clean,alpha,layer,None,None,StyleSpec(),"clean_interior")
    assert np.array_equal(out[alpha == 0],raw[alpha == 0])
    assert out[15,15,0] > raw[15,15,0]


def test_fisher_tail_matches_exact_small_cases_and_multiple_testing():
    assert fisher_g_survival(.75,2) == pytest.approx(.5)
    assert fisher_g_survival(.5,3) == pytest.approx(.75)
    assert fisher_g_survival(.75,3) == pytest.approx(.1875)
    assert fisher_g_survival(.1,10) == 1
    assert fisher_g_survival(.2,1000) < fisher_g_survival(.2,100)


def test_single_connected_effect_is_a_text_candidate():
    probability = np.zeros((80,120),np.float32)
    probability[15:65,35:80] = .9
    polygons = missing_text_polygons(probability,[])
    assert len(polygons) == 1
    assert polygons[0][:,0].min() <= 35 and polygons[0][:,0].max() >= 79


def test_line_head_recovers_complete_glyphs_from_shrunken_db_contour():
    glyphs = np.zeros((80,160),np.float32)
    glyphs[25:48,20:45] = .95
    glyphs[25:48,55:80] = .95
    lines = np.zeros_like(glyphs)
    lines[30:44,22:78] = .95
    polygons = text_line_polygons(glyphs,lines,np.full_like(lines,.5))
    assert len(polygons) == 1
    assert polygons[0][:,1].min() <= 25 and polygons[0][:,1].max() >= 47


@pytest.mark.skipif(not model_path("lama").is_file(),reason="pretrained LaMa asset not installed")
def test_learned_inpainting_native_shape_and_strict_protection():
    yy,xx=np.mgrid[:96,:80]
    raw=np.stack([xx*2,yy*2,xx+yy],axis=-1).astype(np.uint8)
    mask=np.zeros((96,80),bool)
    mask[30:62,34:45]=True
    damaged=raw.copy();damaged[mask]=[255,0,255]
    out=learned_clean_plate(damaged,mask)
    changed_hidden=damaged.copy()
    changed_hidden[mask]=[0,255,0]
    alternate=learned_clean_plate(changed_hidden,mask)
    assert out.shape == raw.shape
    # Hidden source values must have no path into the prediction, including
    # reflection padding beyond this small native-resolution ROI.
    assert np.array_equal(out[mask],alternate[mask])
    assert np.array_equal(out[~mask],damaged[~mask])
    assert np.mean(np.abs(out[mask].astype(float)-raw[mask])) < np.mean(np.abs(damaged[mask].astype(float)-raw[mask]))


@pytest.mark.skipif(not model_path("lama").is_file(), reason="pretrained LaMa asset not installed")
def test_learned_clean_plate_full_context_uses_real_neighbors_and_preserves_unmasked():
    yy, xx = np.mgrid[:560, :560]
    raw = np.stack(
        [
            np.clip(40 + xx // 3, 0, 255),
            np.clip(70 + yy // 3, 0, 255),
            np.clip(110 + (xx + yy) // 6, 0, 255),
        ],
        axis=-1,
    ).astype(np.uint8)
    mask = np.zeros((560, 560), dtype=bool)
    mask[240:320, 260:280] = True
    damaged = raw.copy()
    damaged[mask] = [255, 0, 255]
    altered = raw.copy()
    altered[mask] = [0, 255, 0]

    roi = (240, 220, 60, 120)  # (x, y, w, h)
    rx0, ry0, rw, rh = roi
    roi_mask = mask[ry0 : ry0 + rh, rx0 : rx0 + rw]

    out_a = learned_clean_plate_full_context(damaged, mask, roi=roi)
    out_b = learned_clean_plate_full_context(altered, mask, roi=roi)
    assert out_a.shape == (rh, rw, 3)
    assert out_a.dtype == np.uint8
    np.testing.assert_array_equal(out_a[roi_mask], out_b[roi_mask])
    np.testing.assert_array_equal(out_a[~roi_mask], damaged[ry0 : ry0 + rh, rx0 : rx0 + rw][~roi_mask])
    assert np.mean(np.abs(out_a[roi_mask].astype(float) - raw[ry0 : ry0 + rh, rx0 : rx0 + rw][roi_mask])) < 20.0


def test_lama_cuda_oom_falls_back_to_cpu_cleanly(monkeypatch):
    import weakref
    from prism_t_engine import learned, models

    scratch_refs = []

    class ScratchBuffer:
        pass

    class FailingCudaNet:
        def __call__(self, img_t, mask_t):
            buf = ScratchBuffer()
            scratch_refs.append(weakref.ref(buf))
            raise RuntimeError("CUDA out of memory")

    class FakeCpuNet:
        def __call__(self, img_t, mask_t):
            # Failed forward's exception frame and scratch objects must already be freed!
            assert all(ref() is None for ref in scratch_refs)
            return img_t * 0.0 + 0.5

    monkeypatch.setattr(learned, "lama_model", lambda: (FailingCudaNet(), "cuda"))
    monkeypatch.setattr(models, "_lama_model_for_device", lambda dev: (FakeCpuNet(), "cpu"))
    monkeypatch.setattr(learned, "_LAMA_FP16_SAFE", False)

    raw = np.full((64, 64, 3), 200, dtype=np.uint8)
    mask = np.zeros((64, 64), dtype=bool)
    mask[20:40, 20:40] = True
    out = learned_clean_plate(raw, mask)
    assert len(scratch_refs) == 1
    np.testing.assert_array_equal(out[~mask], raw[~mask])
    assert np.all(out[mask] == 128)
