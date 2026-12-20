from __future__ import annotations

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
import logging
import hashlib
import os
from pathlib import Path
import time
import unicodedata
import uuid
import cv2
import numpy as np
from scipy import sparse
from scipy.ndimage import distance_transform_edt
from scipy.sparse.csgraph import dijkstra as csgraph_dijkstra
from scipy.special import ndtri
from scipy.stats import chi2

from .balloons import split_region
from .codec import decode_image_b64, encode_png_b64
from .learned import (
    comic_text_evidence,
    learned_clean_plate_full_context,
    light_ink_on_dark_substrate,
    light_ink_outline_domain,
    recover_closed_light_outlines,
    recover_outlined_exclamations,
    refine_text_alpha,
    supplement_textured_light_ink,
)
from .deep_fusion import (
    _extract_stroke_style_and_core,
    apply_exemplar_stroke_shader,
    composite_node_layers,
    compute_coarea_stroke_width,
    compute_diegetic_homography,
    decompose_intrinsic_surface_shading,
    extract_stroke_style_and_halo,
    extract_z2_foreground_occluders,
    measure_stroke_v_over_h,
    unmix_optical_alpha_layer,
    warp_diegetic_layer_perspective_or_spine,
)
from .layout_dag import build_narrative_dag_and_ground_speakers
from . import ocr_tps as _ocr_tps
from .ocr_tps import _detached_source_bands, detect_and_recognize_page_regions, recognize_region_crop
from .screen_lettering import exclude_screen_dots
from .source_evidence import (collect_outline_fragment_readings, collect_page_source_readings, collect_source_readings,
                              complete_horizontal_word, horizontal_word_polygon, rectify_source_line)
from .preprocess import (
    detect_format_profile,
    detect_spread_gutter,
    estimate_noise_sigma,
    estimate_substrate_noise,
    fast_edt,
    substrate_squared_distance,
    estimate_paper_tint,
    otsu_threshold_and_eta,
)
from .restoration import (
    align_cross_edition_clean_plate,
    reconstruction_unknown,
    detached_light_paper_samples,
    finish_path3_clean_plate_roi,
    recover_flat_substrate_ink,
    separate_paper_ink,
    recover_screened_sign,
    repair_observed_paper_residue,
    restore_clean_plate_roi,
    restore_light_lettering_on_gradient,
    try_fast_clean_plate_roi,
    unmix_stroke_boundary,
)
from .layout_cache import LayoutCache
from .schemas import (
    AnalyzeRequest,
    AnalyzeResponse,
    DetectLayoutResponse,
    PageDOM,
    PageMetrics,
    PatchLayers,
    RenderRequest,
    RenderResponse,
    RestoreRequest,
    StyleSpec,
    TextNode,
    UncertaintySpec,
)
from .segmentation import (
    _fit_1d_gmm_bic,
    analyze_bubble_contour_and_tail,
    build_stroke_trimap_and_alpha,
    estimate_source_font_scale,
    recover_frame_adjacent_outline_ink,
    recover_narrow_light_bubble,
    recover_undetected_narrow_bubbles,
    separate_kanji_ruby_components,
    trace_enclosure_frame_rules,
)
from .typesetter_sdf import (
    build_interior_sdf,
    conserve_optical_ink_mass,
    estimate_char_budget_from_sdf,
    load_font,
    solve_font_weight_for_stroke_width,
    solve_sdf_knuth_plass_layout,
)

# Invalidate persisted raster results whenever any rendering implementation
# changes. Cache data stays in PageDOM; the operator has no business state.
_RENDER_IMPLEMENTATION = hashlib.sha256(b"".join(
    Path(__file__).with_name(name).read_bytes()
    for name in ("pipeline.py", "typesetter_sdf.py", "balloons.py", "paper_lettering.py", "deep_fusion.py", "codec.py", "schemas.py")
)).digest()

log = logging.getLogger("uvicorn.error")

layout_cache = LayoutCache(max_entries=24, max_bytes=512 * 1024 * 1024)


def _count_expected_tracks(column_boxes: list[list[int]], vertical: bool) -> int:
    """Count distinct substantial text tracks (columns/rows), ignoring tiny side punctuation boxes."""
    if not column_boxes:
        return 0
    substantial: list[tuple[float, float, float]] = []
    for box in column_boxes:
        if len(box) < 4:
            continue
        x, y, w, h = float(box[0]), float(box[1]), float(box[2]), float(box[3])
        if w <= 0.0 or h <= 0.0:
            continue
        cross_start, cross_len, along_len = (x, w, h) if vertical else (y, h, w)
        if along_len >= 1.5 * cross_len:
            substantial.append((cross_start, cross_start + cross_len, cross_len))
    if not substantial:
        return 1
    max_cross = max(item[2] for item in substantial)
    filtered = sorted(
        (s, e, c) for s, e, c in substantial if c >= 0.45 * max_cross
    )
    if not filtered:
        return 1
    merged: list[list[float]] = [[filtered[0][0], filtered[0][1]]]
    for s, e, _ in filtered[1:]:
        ms, me = merged[-1]
        overlap = min(e, me) - max(s, ms)
        if overlap > 0.5 * min(e - s, me - ms):
            merged[-1] = [min(ms, s), max(me, e)]
        else:
            merged.append([s, e])
    return len(merged)


def _weighted_quantile(values: list[float], weights: list[float], q: float) -> float:
    arr_v = np.asarray(values, dtype=np.float64)
    arr_w = np.maximum(np.asarray(weights, dtype=np.float64), 1e-6)
    order = np.argsort(arr_v)
    arr_v = arr_v[order]
    arr_w = arr_w[order]
    cdf = np.cumsum(arr_w)
    cdf = (cdf - 0.5 * arr_w) / max(float(cdf[-1]), 1e-6)
    return float(np.interp(float(np.clip(q, 0.0, 1.0)), cdf, arr_v))


def _measure_font_size_from_core(
    core_mask: np.ndarray,
    reg: dict,
    rx0: int,
    ry0: int,
    font_category: str,
    source_text: str,
    fallback_fs: float,
) -> float:
    """
    Re-measure physical source em-square directly from crisp fill-only `core_mask`
    (zero white outline bloat, zero slant AABB inflation, zero inter-column bridging).
    """
    if core_mask is None or int(np.count_nonzero(core_mask)) < 12:
        return float(fallback_fs)
    vertical = reg.get("orientation") == "vertical"
    column_boxes = reg.get("column_boxes") or []
    line_polys = reg.get("line_polygons") or []

    # Build local polygons in ROI coords; synthetic regions without detected tracks fall back
    # to direct projection scale measurement on the fill-only core mask.
    raw_polys: list[np.ndarray] = []
    if line_polys:
        for p in line_polys:
            arr = np.asarray(p, dtype=np.float32)
            if arr.ndim == 2 and arr.shape[0] >= 4 and arr.shape[1] == 2:
                raw_polys.append(arr - np.array([float(rx0), float(ry0)], dtype=np.float32))
    elif column_boxes:
        for b in column_boxes:
            if len(b) >= 4 and b[2] > 0 and b[3] > 0:
                lx, ly, lw, lh = float(b[0] - rx0), float(b[1] - ry0), float(b[2]), float(b[3])
                raw_polys.append(
                    np.array([[lx, ly], [lx + lw, ly], [lx + lw, ly + lh], [lx, ly + lh]], dtype=np.float32)
                )

    if not raw_polys:
        tx, ty, tw, th = reg["bbox"]
        rh, rw = core_mask.shape[:2]
        bx0, by0 = max(0, tx - rx0), max(0, ty - ry0)
        bx1, by1 = min(rw, bx0 + tw), min(rh, by0 + th)
        sub_core = core_mask[by0:by1, bx0:bx1].astype(np.uint8)
        if int(np.count_nonzero(sub_core)) >= 8:
            base_c, _ = separate_kanji_ruby_components(sub_core, vertical=vertical)
            return float(estimate_source_font_scale(base_c, vertical=vertical, source_text=source_text))
        return float(fallback_fs)

    ref_axis = np.array([0.0, 1.0], dtype=np.float64) if vertical else np.array([1.0, 0.0], dtype=np.float64)
    poly_meta: list[tuple[np.ndarray, float, float, float]] = []
    for poly in raw_polys:
        box_pts = cv2.boxPoints(cv2.minAreaRect(poly)).astype(np.float64)
        edges = np.roll(box_pts, -1, axis=0) - box_pts
        lengths = np.linalg.norm(edges, axis=1)
        units = edges / np.maximum(lengths[:, None], 1e-6)
        best_i = int(np.argmax(np.abs(units @ ref_axis)))
        u = units[best_i]
        if float(u @ ref_axis) < 0.0:
            u = -u
        v = np.array([u[1], -u[0]]) if vertical else np.array([-u[1], u[0]])
        along_len = float(np.ptp(box_pts @ u))
        cross_len = float(np.ptp(box_pts @ v))
        cross_center = float(np.mean(box_pts @ v))
        if along_len >= 2.0 and cross_len >= 2.0:
            poly_meta.append((poly, along_len, cross_len, cross_center))

    if not poly_meta:
        return float(fallback_fs)

    # Filter out small side-punctuation / emphasis boxes when substantial tracks exist
    substantial = [item for item in poly_meta if item[1] >= 1.4 * item[2]]
    if substantial:
        max_cross = max(item[2] for item in substantial)
        kept_tracks = [item for item in substantial if item[2] >= 0.45 * max_cross]
    else:
        max_cross = max(item[2] for item in poly_meta)
        kept_tracks = [item for item in poly_meta if item[2] >= 0.45 * max_cross]
    if not kept_tracks:
        kept_tracks = poly_meta

    core_u8_pad = np.pad((core_mask > 0).astype(np.uint8) * 255, 2, mode="constant", constant_values=0)
    glyph_crosses: list[float] = []
    glyph_weights: list[float] = []
    track_spans: list[float] = []
    track_centers: list[float] = []

    for poly, _, _, cross_center in kept_tracks:
        rect = rectify_source_line(core_u8_pad, poly + 2.0, vertical=vertical)
        rect_ink = (rect >= 128).astype(np.uint8)
        if int(np.count_nonzero(rect_ink)) < 6:
            continue
        base_t, _ = separate_kanji_ruby_components(rect_ink, vertical=vertical)
        if int(np.count_nonzero(base_t)) < 6:
            base_t = rect_ink

        cross_proj = np.nonzero(np.sum(base_t, axis=0 if vertical else 1) > 0)[0]
        if cross_proj.size == 0:
            continue
        track_span = float(cross_proj.max() - cross_proj.min() + 1)
        if track_span < 4.0:
            continue
        track_spans.append(track_span)
        track_centers.append(cross_center)

        # Split along the reading axis into individual glyph intervals (bridging tiny intra-radical gaps)
        along_has = (np.sum(base_t, axis=1 if vertical else 0) > 0).astype(np.uint8)
        gap_k = max(1, int(round(0.08 * track_span)))
        if gap_k >= 2:
            along_bridged = (
                cv2.morphologyEx(
                    along_has.reshape(1, -1),
                    cv2.MORPH_CLOSE,
                    np.ones((1, 2 * gap_k + 1), np.uint8),
                ).ravel()
                > 0
            )
        else:
            along_bridged = along_has > 0

        padded_a = np.concatenate([[False], along_bridged, [False]])
        a_starts = np.nonzero(padded_a[1:] & ~padded_a[:-1])[0]
        a_ends = np.nonzero(~padded_a[1:] & padded_a[:-1])[0]

        min_dim = max(3.0, 0.35 * track_span)
        local_samples: list[tuple[float, float]] = []
        for s_i, e_i in zip(a_starts, a_ends):
            iv_along = float(e_i - s_i)
            if iv_along < 3.0:
                continue
            slice_ink = base_t[s_i:e_i, :] if vertical else base_t[:, s_i:e_i]
            c_idx = np.nonzero(np.sum(slice_ink, axis=0 if vertical else 1) > 0)[0]
            if c_idx.size == 0:
                continue
            iv_cross = float(c_idx.max() - c_idx.min() + 1)
            if iv_along >= min_dim and iv_cross >= min_dim:
                local_samples.append((iv_cross, min(iv_along, 2.5 * track_span)))

        if local_samples:
            for iv_c, iv_w in local_samples:
                glyph_crosses.append(iv_c)
                glyph_weights.append(iv_w)
        else:
            glyph_crosses.append(track_span)
            glyph_weights.append(track_span)

    if not glyph_crosses:
        return float(fallback_fs)

    has_cjk = vertical or any(
        "\u3000" <= c <= "\u9fff" or "\u3040" <= c <= "\u30ff" for c in (source_text or "")
    )
    q_lvl = 0.75 if has_cjk else 0.85
    ink_extent = _weighted_quantile(glyph_crosses, glyph_weights, q_lvl)
    if (not has_cjk) and track_spans:
        # Latin lowercase words have shorter x-height than line cap-height; preserve cap extent
        ink_extent = max(ink_extent, 0.85 * float(np.median(track_spans)))

    ref_ch = "田" if has_cjk else "H"
    probe_sz = max(12, int(round(max(ink_extent, 12.0))))
    metric_font = load_font(font_category, probe_sz, needs_cjk=has_cjk, required_text=ref_ch)
    mbb = metric_font.getmask(ref_ch).getbbox()
    if mbb is not None:
        ref_ink = float((mbb[2] - mbb[0]) if vertical else (mbb[3] - mbb[1]))
    else:
        bb = metric_font.getbbox(ref_ch)
        ref_ink = float((bb[2] - bb[0]) if vertical else (bb[3] - bb[1]))
    em_est = ink_extent * float(metric_font.size) / max(1.0, ref_ink)

    # Combine with track-to-track pitch when >= 2 clean parallel tracks sit at normal line spacing
    if len(track_centers) >= 2:
        sorted_c = sorted(track_centers)
        merged_c = [sorted_c[0]]
        for c_val in sorted_c[1:]:
            if abs(c_val - merged_c[-1]) < 0.55 * ink_extent:
                merged_c[-1] = 0.5 * (merged_c[-1] + c_val)
            else:
                merged_c.append(c_val)
        if len(merged_c) >= 2:
            pitch_div = 1.22 if vertical else 1.25
            valid_pitch_ems = []
            for p_val in np.diff(merged_c):
                if p_val > 0.0:
                    p_em = float(p_val) / pitch_div
                    if 0.75 * em_est <= p_em <= 1.30 * em_est:
                        valid_pitch_ems.append(p_em)
            if valid_pitch_ems:
                em_est = 0.70 * em_est + 0.30 * float(np.median(valid_pitch_ems))

    max_cap = max(9.0, float(max(core_mask.shape[:2])))
    return float(np.clip(em_est, 9.0, max_cap))


def _estimate_node_font_size(
    reg: dict,
    source_ink: np.ndarray,
    tx: int,
    ty: int,
    tw: int,
    th: int,
    rx0: int,
    ry0: int,
    rw: int,
    rh: int,
    src_fs_init: float,
    font_category: str = "gothic",
) -> float:
    bx_rel0 = max(0, tx - rx0)
    by_rel0 = max(0, ty - ry0)
    bx_rel1 = min(rw, bx_rel0 + tw)
    by_rel1 = min(rh, by_rel0 + th)
    active_ink = source_ink[by_rel0:by_rel1, bx_rel0:bx_rel1].astype(np.uint8)
    column_boxes = reg.get("column_boxes") or []
    col_scale_px = float(reg.get("col_scale_px") or 0.0)
    vertical = reg["orientation"] == "vertical"
    source_text = reg["source_text"]
    expected_tracks = _count_expected_tracks(column_boxes, vertical)
    if vertical and len(column_boxes) >= 2:
        # A dot or short mark beside a single main column can form another
        # projection track. Measure the main column alone when every other
        # box fits inside one glyph cell of that column.
        main = max(column_boxes, key=lambda box: box[3])
        x, y, w, h = main
        if h > 2 * w and all(max(box[2:]) < w for box in column_boxes if box is not main):
            main_ink = source_ink[max(0, y-ry0):min(rh, y+h-ry0), max(0, x-rx0):min(rw, x+w-rx0)]
            if np.count_nonzero(main_ink) >= 6:
                active_ink = main_ink.astype(np.uint8)
                col_scale_px = float(w)
                source_text = ""
                expected_tracks = 1
        widths = [w for _, _, w, h in column_boxes if h > 2 * w]
        # Dot and emphasis fragments should not set the em size of two
        # independently observed full lettering columns.
        if 2 <= len(widths) < len(column_boxes) and col_scale_px < min(widths):
            col_scale_px = float(np.median(widths))
    if np.count_nonzero(active_ink) >= 6:
        base_m, _ = separate_kanji_ruby_components(active_ink, vertical=vertical)
        est_fs = estimate_source_font_scale(
            base_m, vertical=vertical, source_text=source_text, expected_tracks=expected_tracks
        )
        if col_scale_px > 6.0 and column_boxes:
            col_em = col_scale_px * 0.80
            if est_fs > 1.55 * col_em or est_fs < 0.45 * col_em:
                est_fs = col_em
            else:
                est_fs = 0.65 * est_fs + 0.35 * col_em
        out_fs = float(est_fs)
    else:
        out_fs = float(col_scale_px * 0.80) if col_scale_px > 6.0 else float(src_fs_init)

    if reg["orientation"] == "horizontal" and reg.get("line_polygons"):
        line_heights = []
        for quad in reg["line_polygons"]:
            edges = np.roll(np.array(quad, float), -1, axis=0) - quad
            lengths = np.linalg.norm(edges, axis=1)
            along = int(np.argmax(np.abs(edges[:, 0]) / np.maximum(lengths, np.finfo(float).eps)))
            width, height = lengths[along], lengths[(along + 1) % 4]
            if width > height:
                line_heights.append(height)
        if line_heights:
            reference = "田" if any("\u3000" <= c <= "\u9fff" for c in reg["source_text"]) else "H"
            metric = load_font(font_category, float(np.median(line_heights)), required_text=reference)
            cap = metric.getbbox(reference, anchor="ls")
            cap_h = max(1.0, float(cap[3] - cap[1]))
            out_fs = float(np.median(line_heights)) * metric.size / cap_h
    return out_fs


def _measured_vertical_column(ix: int, iy: int, ink: np.ndarray) -> dict:
    bx, by, w, h = cv2.boundingRect(ink.astype(np.uint8))
    x, y = ix + bx, iy + by
    box = [x, y, w, h]
    quad = [[x, y], [x+w, y], [x+w, y+h], [x, y+h]]
    return {
        "bbox": box, "polygon": quad, "ink_mask_roi": ink[by:by+h, bx:bx+w],
        "column_boxes": [box], "line_polygons": [quad], "col_scale_px": float(w),
        "narrow_bubble_ink": True,
    }


def _outlined_source_bands(rgb: np.ndarray, ink: np.ndarray, x: int, y: int) -> list[list[int]]:
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    cutoff, contrast = otsu_threshold_and_eta(gray[ink])
    bands = _detached_source_bands(ink & (gray <= cutoff), x, y) if contrast > 0 else []
    if len(bands) >= 3:
        left, top, width, height = bands[-2]
        right, bottom, last_width, last_height = bands[-1]
        overlap = min(left+width, right+last_width) - max(left, right)
        gap = bottom - (top + height)
        previous_width = bands[-3][2]
        if (2 * max(width, last_width) < previous_width
                and overlap > min(width, last_width) / 2
                and gap <= min(height, last_height)):
            start = min(left, right)
            bands[-2:] = [[start, top, max(left+width, right+last_width)-start, bottom+last_height-top]]
    return bands


def _expand_outlined_column_geometry(
    boxes: list[list[int]], ink: np.ndarray, origin: tuple[int, int],
) -> list[list[int]]:
    rx, ry = origin
    widths = [w for _, _, w, h in boxes if h > 2 * w]
    if not widths:
        return []
    main_width = np.median(widths)
    core_indices = [i for i, (_, _, w, h) in enumerate(boxes) if w >= main_width and h > 2 * w]
    # A very narrow punctuation-only candidate is useful as an anchor, but
    # extending it independently can give the same printed marks two owners.
    out_boxes = [box.copy() for box in boxes]
    ys, xs = np.nonzero(ink)
    xs += rx
    ys += ry
    for i in core_indices:
        x, y, w, h = boxes[i]
        covered = ys[(xs >= x) & (xs < x + w)]
        if not covered.size:
            continue
        rows = np.unique(covered)
        groups = np.split(rows, np.flatnonzero(np.diff(rows) > np.sqrt(w)) + 1)
        anchored = [g for g in groups if g[0] < y + h and g[-1] >= y]
        if anchored:
            top, bottom = min(y, int(anchored[0][0])), max(y + h, int(anchored[-1][-1]) + 1)
            if y - top > np.sqrt(2) or bottom - y - h > np.sqrt(2):
                out_boxes[i] = [x, top, w, bottom - top]
    return out_boxes if out_boxes != boxes else []


def _geodesic_voronoi_owners(
    union_mask: np.ndarray, peaks: list[tuple[float, float, float]]
) -> np.ndarray:
    """Partition a conjoined multi-lobe bubble interior via normalized interior geodesic distance."""
    uh, uw = union_mask.shape[:2]
    k_cnt = len(peaks)
    if k_cnt <= 1:
        return np.zeros((uh, uw), dtype=np.int32)

    mask_bool = union_mask > 0
    max_dim = max(uh, uw)
    if max_dim > 160:
        scale = 160.0 / float(max_dim)
        sh = max(8, int(round(uh * scale)))
        sw = max(8, int(round(uw * scale)))
        sub_mask = cv2.resize(mask_bool.astype(np.float32), (sw, sh), interpolation=cv2.INTER_AREA) > 0.05
    else:
        scale = 1.0
        sh, sw = uh, uw
        sub_mask = mask_bool

    if not np.any(sub_mask):
        return np.zeros((uh, uw), dtype=np.int32)

    _, nn_sub = distance_transform_edt(~sub_mask, return_indices=True)
    seed_coords: list[tuple[int, int]] = []
    for px, py, _ in peaks:
        sx = int(np.clip(round(px * scale), 0, sw - 1))
        sy = int(np.clip(round(py * scale), 0, sh - 1))
        if not sub_mask[sy, sx]:
            sy, sx = int(nn_sub[0, sy, sx]), int(nn_sub[1, sy, sx])
        seed_coords.append((sx, sy))

    ys, xs = np.nonzero(sub_mask)
    n_act = int(ys.size)
    idx_map = np.full((sh, sw), -1, dtype=np.int32)
    idx_map[ys, xs] = np.arange(n_act, dtype=np.int32)

    rows_l: list[np.ndarray] = []
    cols_l: list[np.ndarray] = []
    vals_l: list[np.ndarray] = []
    step_inv = 1.0 / max(scale, 1e-6)
    diag_w = float(np.sqrt(2.0)) * step_inv

    for dy, dx, w_edge in ((0, 1, step_inv), (1, 0, step_inv), (1, 1, diag_w), (1, -1, diag_w)):
        y_a0, y_a1 = max(0, -dy), sh - max(0, dy)
        x_a0, x_a1 = max(0, -dx), sw - max(0, dx)
        if y_a1 <= y_a0 or x_a1 <= x_a0:
            continue
        u = idx_map[y_a0:y_a1, x_a0:x_a1]
        v = idx_map[y_a0 + dy : y_a1 + dy, x_a0 + dx : x_a1 + dx]
        valid = (u >= 0) & (v >= 0)
        if np.any(valid):
            rows_l.append(u[valid])
            cols_l.append(v[valid])
            vals_l.append(np.full(int(np.count_nonzero(valid)), w_edge, dtype=np.float64))

    seed_nodes = [int(idx_map[sy, sx]) for sx, sy in seed_coords]
    if rows_l:
        graph = sparse.csr_matrix(
            (np.concatenate(vals_l), (np.concatenate(rows_l), np.concatenate(cols_l))),
            shape=(n_act, n_act),
        )
        geo_dists = csgraph_dijkstra(graph, directed=False, indices=seed_nodes)
        if geo_dists.ndim == 1:
            geo_dists = geo_dists[None, :]
    else:
        geo_dists = np.full((k_cnt, n_act), np.inf, dtype=np.float64)

    xs_full = xs.astype(np.float64) * step_inv
    ys_full = ys.astype(np.float64) * step_inv
    norm_dists = np.empty((k_cnt, n_act), dtype=np.float64)
    for k_idx, (px, py, pr) in enumerate(peaks):
        denom = max(float(pr), 1.0)
        d_k = geo_dists[k_idx].copy()
        unreach = ~np.isfinite(d_k)
        if np.any(unreach):
            d_k[unreach] = float(uh + uw) * 4.0 + np.hypot(xs_full[unreach] - px, ys_full[unreach] - py)
        norm_dists[k_idx] = d_k / denom

    sub_owner_flat = np.argmin(norm_dists, axis=0).astype(np.int32)
    sub_owner = np.zeros((sh, sw), dtype=np.int32)
    sub_owner[ys, xs] = sub_owner_flat
    if not np.all(sub_mask):
        sub_owner = sub_owner[nn_sub[0], nn_sub[1]]
    if (sh, sw) == (uh, uw):
        return sub_owner
    return cv2.resize(sub_owner.astype(np.int32), (uw, uh), interpolation=cv2.INTER_NEAREST)


def _tag_low_confidence_candidates(items: list[dict], text_probability: np.ndarray | None) -> None:
    """Flag floating regions that are statistical outliers in peak probability or ink support."""
    if len(items) < 2:
        return
    probs = [float(m["_peak_prob"]) for m in items if m.get("_peak_prob") is not None]
    inks = [int(m["_ink_pixels"]) for m in items if int(m.get("_ink_pixels", 0)) > 0]
    font_sizes = [
        float(m["style"].source_font_size_px)
        for m in items
        if m.get("style") is not None and float(m["style"].source_font_size_px) > 0.0
    ]

    page_cut = float(otsu_threshold_and_eta(text_probability)[0]) if text_probability is not None else None
    med_p = float(np.median(probs)) if probs else None
    prob_fence = None
    if len(probs) >= 3:
        q1_p, q3_p = np.quantile(probs, [0.25, 0.75])
        prob_fence = max(0.0, float(q1_p - 1.5 * (q3_p - q1_p)))

    med_ink = float(np.median(inks)) if len(inks) >= 2 else None
    med_fs = float(np.median(font_sizes)) if font_sizes else 0.0

    for m in items:
        if m.get("bubble_kind") not in ("floating_sfx", "diegetic_surface"):
            continue
        peak_p = m.get("_peak_prob")
        ink_px = int(m.get("_ink_pixels", 0))
        char_cnt = int(m.get("_char_count", 0))
        ocr_ent = float(m["uncertainty"].ocr_entropy)

        low_prob = False
        if peak_p is not None and med_p is not None and len(probs) >= 3:
            fence = min(0.65 * med_p, prob_fence) if prob_fence is not None else 0.65 * med_p
            low_prob = bool(peak_p < fence or (page_cut is not None and peak_p <= page_cut))

        tiny_ink = False
        if med_ink is not None and ink_px < 0.15 * med_ink and (char_cnt <= 1 or ocr_ent > 0.35):
            tiny_ink = True
        elif med_fs > 0.0 and ink_px < 0.20 * (med_fs ** 2) and char_cnt <= 1:
            tiny_ink = True

        if low_prob or tiny_ink:
            m["_low_confidence_candidate"] = True
            if "low_confidence_candidate" not in m["uncertainty"].reasons:
                m["uncertainty"].reasons.append("low_confidence_candidate")


def _trailing_light_mark_count(polygons: list, mark_groups: list[np.ndarray]) -> int:
    """Associate a detached group with the later horizontal track of a region."""
    if len(polygons) < 2 or not mark_groups:
        return 0
    quads = [cv2.convexHull(np.asarray(poly, np.float32)) for poly in polygons]
    for group in mark_groups:
        if any(
            all(cv2.pointPolygonTest(quad, tuple(map(float, center)), False) >= 0 for center in group)
            and any(other[:, 0, 0].max() < group[:, 0].mean() for other in quads if other is not quad)
            for quad in quads
        ):
            return len(group)
    return 0


_PAGE_PREP_POOL = ThreadPoolExecutor(max_workers=3, thread_name_prefix="prism-page-prep")
_NODE_POOL = ThreadPoolExecutor(
    max_workers=max(2, min(6, (os.cpu_count() or 4) // 2)),
    thread_name_prefix="prism-nodes",
)


def _balloon_ink_support(ink: np.ndarray, reg: dict, origin: tuple[int, int]) -> np.ndarray:
    """Bound recovery by the actual text tracks and their measured fringe.

    Neither an enclosed white surface nor a rectangular detection is proof
    that every dark fleck on that surface belongs to the lettering.
    """
    support = np.zeros(ink.shape, np.uint8)
    ox, oy = origin
    quads = reg.get("line_polygons") or []
    if quads:
        for quad in quads:
            cv2.fillPoly(support, [np.rint(np.asarray(quad) - [ox, oy]).astype(np.int32)], 1)
    elif reg.get("column_boxes"):
        for x, y, w, h in reg["column_boxes"]:
            cv2.rectangle(support, (x-ox, y-oy), (x-ox+w-1, y-oy+h-1), 1, -1)
    else:
        support[:] = ink > 0
    observed = ink > 0
    if not observed.any():
        return support > 0
    # Estimate fringe reach only from the source, before any expansion.
    radii = fast_edt(observed)[observed]
    q1, q3 = np.quantile(radii, [.25, .75])
    reach = q3 + 1.5 * (q3 - q1)
    return fast_edt(~(observed | (support > 0))) <= reach


def _compute_layout_state(
    req: AnalyzeRequest, pre_detected_regions: list[dict] | None = None
) -> tuple[PageDOM, dict]:
    t0 = time.perf_counter()
    raw_page = decode_image_b64(req.image_png_b64, mode=None)
    raw_rgb = np.ascontiguousarray(raw_page[:, :, :3])
    H, W = raw_rgb.shape[:2]

    light_ink = None
    light_mark_groups: list[np.ndarray] = []
    if pre_detected_regions is None:
        def _prep_meta():
            prof, col = detect_format_profile(raw_rgb, req.format_profile)
            tint = estimate_paper_tint(raw_rgb)
            if req.is_spread or req.gutter_x is not None:
                spr = req.is_spread
                gx = req.gutter_x if req.gutter_x is not None else W // 2
            else:
                spr, gx = detect_spread_gutter(raw_rgb)
            return prof, col, tint, spr, gx

        def _prep_independent():
            ocr_inst = _ocr_tps._get_rapidocr()
            if ocr_inst is None:
                return None
            ind, _ = _ocr_tps._rapid_detect(ocr_inst, cv2.cvtColor(raw_rgb, cv2.COLOR_RGB2BGR))
            return list(ind) if ind is not None else []

        fut_meta = _PAGE_PREP_POOL.submit(_prep_meta)
        fut_ind = _PAGE_PREP_POOL.submit(_prep_independent)
        text_probability, detected_lines, detected_blocks = comic_text_evidence(raw_rgb)
        profile, is_color, paper_tint, is_spread, gutter_x = fut_meta.result()
        default_vertical = profile == "manga_rtl"
        log.info("analyze %dx%d: profile=%s; loading text segmentation", W, H, profile)
        if text_probability is not None and not is_color and not req.recognize_text:
            text_probability, detected_lines, light_ink = supplement_textured_light_ink(
                raw_rgb, text_probability, detected_lines, light_mark_groups,
            )
        precomputed_independent = fut_ind.result()
        log.info("analyze: segmentation ready after %.2fs; recognizing text", time.perf_counter() - t0)
        regions = detect_and_recognize_page_regions(
            raw_rgb,
            default_vertical=default_vertical,
            text_probability=text_probability,
            recognize_text=req.recognize_text,
            detected_lines=detected_lines,
            detected_blocks=detected_blocks,
            use_paper_lettering=(is_color and not req.recognize_text and profile == "comic_ltr"),
            separate_display_rows=(profile == "webtoon_vertical"),
            precomputed_independent=precomputed_independent,
        )
    else:
        profile, is_color = detect_format_profile(raw_rgb, req.format_profile)
        paper_tint = estimate_paper_tint(raw_rgb)
        if req.is_spread or req.gutter_x is not None:
            is_spread = req.is_spread
            gutter_x = req.gutter_x if req.gutter_x is not None else W // 2
        else:
            is_spread, gutter_x = detect_spread_gutter(raw_rgb)
        default_vertical = profile == "manga_rtl"
        log.info("analyze %dx%d: profile=%s; loading text segmentation", W, H, profile)
        text_probability, detected_lines, detected_blocks = None, None, None
        log.info("analyze: segmentation ready after %.2fs; recognizing text", time.perf_counter() - t0)
        regions = list(pre_detected_regions)
    log.info("analyze: OCR returned %d regions after %.2fs", len(regions), time.perf_counter() - t0)
    vert_geom_span = sum(float(r["bbox"][3]) for r in regions if r["orientation"] == "vertical")
    horiz_geom_span = sum(float(r["bbox"][2]) for r in regions if r["orientation"] != "vertical")
    if req.format_profile == "auto" and regions:
        vertical_chars = sum(len(r["source_text"]) for r in regions if r["orientation"] == "vertical")
        horizontal_chars = sum(len(r["source_text"]) for r in regions if r["orientation"] != "vertical")
        has_kana = any("\u3040" <= ch <= "\u30ff" for r in regions for ch in r["source_text"])
        if profile != "webtoon_vertical" and has_kana and vertical_chars > horizontal_chars:
            profile = "manga_rtl"
            default_vertical = True

    # Pre-extract enclosing speech bubble contours and partition conjoined figure-8 multi-lobe bubbles via Voronoi!
    all_region_bboxes = [r["bbox"] for r in regions]
    ordinal_groups = Counter(r["caption_group"] for r in regions if r.get("caption_group") and r.get("protected_caption_ordinal"))
    numbered_caption_page = any(count >= 3 for count in ordinal_groups.values())

    def _raw_bubble_for(reg: dict):
        if reg.get("paper_substrate") is not None or reg.get("detached_ink_measured"):
            return None
        return analyze_bubble_contour_and_tail(
            raw_rgb,
            reg["bbox"],
            reg.get("ink_mask_roi"),
            sibling_text_boxes=all_region_bboxes,
        )

    if len(regions) <= 1:
        raw_bubbles = [_raw_bubble_for(r) for r in regions]
    else:
        raw_bubbles = list(_NODE_POOL.map(_raw_bubble_for, regions))

    bubble_infos: list[list] = []
    for region_index, reg in enumerate(regions):
        rb = raw_bubbles[region_index]
        if rb is None:
            bubble_infos.append([[], "floating_sfx", None, None])
            continue
        b_poly, b_kind, t_tip, t_dir = rb
        lines = reg.get("line_polygons") or []
        if (
            not is_color
            and b_kind in ("speech_oval", "floating_sfx")
            and reg["orientation"] == "horizontal"
            and len(lines) == 1
            and len(lines[0]) == 4
        ):
            screened_sign = recover_screened_sign(raw_rgb, lines[0])
            if screened_sign is not None:
                sign_poly, (sx, sy, surface, sign_ink) = screened_sign
                ax, ay, aw, ah = cv2.boundingRect(sign_ink.astype(np.uint8))
                bx, by = sx + ax, sy + ay
                region = dict(reg, bbox=[bx, by, aw, ah],
                              polygon=[[bx, by], [bx+aw, by], [bx+aw, by+ah], [bx, by+ah]],
                              ink_mask_roi=sign_ink[ay:ay+ah, ax:ax+aw],
                              screened_sign=(sx, sy, surface))
                regions[region_index] = region
                bubble_infos.append([sign_poly, "diegetic_surface", None, None])
                continue
        if b_poly and reg.get("ink_mask_roi") is not None:
            x, y, w, h = reg["bbox"]
            local_bubble = np.zeros((h, w), np.uint8)
            cv2.fillPoly(local_bubble, [np.rint(np.array(b_poly) - [x, y]).astype(np.int32)], 1)
            observed = reg["ink_mask_roi"] > 0
            if observed.any() and np.count_nonzero(observed & (local_bubble > 0)) < np.count_nonzero(observed) / 2:
                b_poly, b_kind, t_tip, t_dir = [], "floating_sfx", None, None
        if b_poly and text_probability is not None:
            xs, ys = np.array(b_poly).T
            x0, y0 = max(0, int(np.floor(xs.min()))), max(0, int(np.floor(ys.min())))
            x1, y1 = min(W, int(np.ceil(xs.max())) + 1), min(H, int(np.ceil(ys.max())) + 1)
            mask = np.zeros((y1 - y0, x1 - x0), np.uint8)
            cv2.fillPoly(mask, [np.rint(np.array(b_poly) - [x0, y0]).astype(np.int32)], 1)
            mask = cv2.erode(mask, np.ones((3, 3), np.uint8)) > 0
            probability = text_probability[y0:y1, x0:x1]
            cut, _ = otsu_threshold_and_eta(probability)
            observed_text = probability > cut
            radius = fast_edt(observed_text)
            radius = float(np.median(radius[observed_text])) if observed_text.any() else 0
            background = mask & (fast_edt(~observed_text) > radius)
            if background.any():
                lab = cv2.cvtColor(raw_rgb[y0:y1, x0:x1].astype(np.float32) / 255, cv2.COLOR_RGB2LAB)
                samples = lab[background]
                rgb_crop = raw_rgb[y0:y1, x0:x1]
                rgb_sigma = np.array([max(estimate_noise_sigma(rgb_crop[:, :, k]), 1 / np.sqrt(12)) for k in range(3)])
                center = np.median(rgb_crop[background], axis=0).astype(np.float32)
                probes = np.clip(np.vstack((center + np.eye(3), center - np.eye(3))), 0, 255).astype(np.float32)
                probe_lab = cv2.cvtColor((probes / 255).reshape(1, 6, 3), cv2.COLOR_RGB2LAB)[0]
                jacobian = (probe_lab[:3] - probe_lab[3:]).T / 2
                propagated = np.sqrt(np.sum((jacobian * rgb_sigma) ** 2, axis=1))
                sigma = np.maximum(propagated, [estimate_noise_sigma(lab[:, :, k]) for k in range(3)])
                sigma = np.maximum(sigma, np.finfo(np.float32).eps)
                design = np.column_stack((np.ones(len(samples)), samples[:, 0] - np.median(samples[:, 0])))
                prediction = design @ np.linalg.lstsq(design, samples[:, 1:], rcond=None)[0]
                deviations = np.sum(((samples[:, 1:] - prediction) / sigma[1:]) ** 2, axis=1)
                if np.quantile(deviations, 0.75) > chi2.ppf(0.75, 2):
                    b_poly, b_kind, t_tip, t_dir = [], "floating_sfx", None, None
        boxes = reg.get("column_boxes") or []
        if b_poly and b_kind == "speech_oval" and not is_color and reg["orientation"] == "vertical":
            capsule = list(cv2.boundingRect(np.rint(b_poly).astype(np.int32)))
            recovered = recover_narrow_light_bubble(raw_rgb, capsule)
            observed = reg.get("ink_mask_roi")
            if recovered is not None and observed is not None and observed.any():
                contour, (ix, iy, ink) = recovered
                tx, ty, tw, th = reg["bbox"]
                bx, by, bw, bh = cv2.boundingRect(ink.astype(np.uint8))
                nx, ny = ix + bx, iy + by
                ax, ay = tx - ix, ty - iy
                if (0 <= ax and 0 <= ay and ax + tw <= ink.shape[1] and ay + th <= ink.shape[0]
                        and (ny < ty or ny + bh > ty + th)
                        and np.count_nonzero(ink[ay:ay+th, ax:ax+tw] & (observed > 0)) > np.count_nonzero(observed) / 2):
                    # Read the complete owned column when a connected paper
                    # capsule corroborates the ink beyond its detector tracks.
                    reg = dict(reg, **_measured_vertical_column(ix, iy, ink))
                    b_poly = contour
                    regions[region_index] = reg
        if not b_poly and not is_color and reg["orientation"] == "vertical" and len(boxes) == 1:
            recovered = recover_narrow_light_bubble(raw_rgb, boxes[0])
            if recovered is not None:
                b_poly, (ix, iy, ink) = recovered
                tx, ty, tw, th = reg["bbox"]
                clipped = np.zeros((th, tw), dtype=np.uint8)
                left, top = max(tx, ix), max(ty, iy)
                right, bottom = min(tx + tw, ix + ink.shape[1]), min(ty + th, iy + ink.shape[0])
                if left < right and top < bottom:
                    clipped[top-ty:bottom-ty, left-tx:right-tx] = ink[top-iy:bottom-iy, left-ix:right-ix]
                if clipped.any():
                    reg = dict(reg, ink_mask_roi=clipped, narrow_bubble_ink=True)
                    regions[region_index] = reg
                    b_kind = "speech_oval"
                else:
                    b_poly = []
        if not b_poly and is_color and profile == "comic_ltr" and reg["orientation"] == "horizontal":
            from .paper_lettering import paper_source_rows, recover_scanned_balloon, recover_scanned_caption, scan_detail_scale

            recovered_balloon = recover_scanned_balloon(raw_rgb, reg["bbox"], boxes)
            if recovered_balloon is not None:
                b_poly, measured_ink = recovered_balloon
                regions[region_index] = dict(reg, ink_mask_roi=measured_ink, scanned_balloon=True)
                b_kind = "speech_oval"
            else:
                recovered_caption = recover_scanned_caption(raw_rgb, reg["bbox"], boxes, numbered_page=numbered_caption_page)
                if recovered_caption is not None:
                    measured_ink, substrate, protected_ordinal = recovered_caption
                    reg = dict(
                        reg, ink_mask_roi=measured_ink, paper_substrate=substrate, scanned_caption=True,
                        protected_caption_ordinal=protected_ordinal,
                    )
                    if protected_ordinal:
                        x, y, w, h = reg["bbox"]
                        gray = cv2.cvtColor(raw_rgb[y:y+h, x:x+w], cv2.COLOR_RGB2GRAY)
                        rows = paper_source_rows(measured_ink, (x, y), scan_detail_scale(gray.astype(np.float32)), h)
                        if rows:
                            reg["column_boxes"] = rows
                            reg["line_polygons"] = [[[a,b], [a+c,b], [a+c,b+d], [a,b+d]] for a,b,c,d in rows]
                    regions[region_index] = reg
        bubble_infos.append([b_poly, b_kind, t_tip, t_dir])

    if default_vertical and not is_color and pre_detected_regions is None:
        for i, reg in enumerate(regions):
            if bubble_infos[i][1] != "floating_sfx" or reg["orientation"] != "horizontal" or reg.get("ruby_pairs"):
                continue
            word = horizontal_word_polygon(reg.get("line_polygons") or [])
            if word is None:
                continue
            measured = complete_horizontal_word(raw_rgb, word)
            if measured is None:
                continue
            polygon, box, ink = measured
            reg = dict(reg, bbox=box, polygon=polygon, column_boxes=[box], line_polygons=[polygon],
                       ink_mask_roi=ink, detached_ink_measured=True, spine_points=[])
            if req.recognize_text:
                text, entropy = recognize_region_crop(rectify_source_line(raw_rgb, polygon, False), vertical=False, prefer_japanese=True)
                if text:
                    reg.update(source_text=text, ocr_entropy=entropy)
            regions[i] = reg

    if default_vertical and not is_color and text_probability is not None and not req.recognize_text:
        owned = np.zeros((H, W), dtype=bool)
        for region in regions:
            x, y, w, h = region["bbox"]
            observed = region.get("ink_mask_roi")
            if observed is not None and observed.shape == (h, w):
                owned[y:y+h, x:x+w] |= observed > 0
        for poly, (ix, iy, ink) in recover_undetected_narrow_bubbles(raw_rgb, text_probability, owned):
            regions.append(dict(
                _measured_vertical_column(ix, iy, ink),
                orientation="vertical", source_text="", ocr_entropy=0.0,
                sparse_text_evidence=True, spine_points=[], ruby_pairs=[],
            ))
            bubble_infos.append([poly, "speech_oval", None, None])

    n_reg = len(regions)
    regions = [dict(r) for r in regions]
    merged_away: set[int] = set()
    enclosed_indices = [
        i
        for i in range(n_reg)
        if bubble_infos[i][0] and bubble_infos[i][1] not in ("floating_sfx", "diegetic_surface")
    ]
    if len(enclosed_indices) >= 2:
        poly_bboxes = []
        for i in range(n_reg):
            bp = bubble_infos[i][0]
            if bp:
                pxs = [p[0] for p in bp]
                pys = [p[1] for p in bp]
                poly_bboxes.append((min(pxs), min(pys), max(pxs), max(pys)))
            else:
                poly_bboxes.append((0.0, 0.0, 0.0, 0.0))

        b_parent = {i: i for i in enclosed_indices}

        def b_find(k: int) -> int:
            while b_parent[k] != k:
                b_parent[k] = b_parent[b_parent[k]]
                k = b_parent[k]
            return k

        for a_i in range(len(enclosed_indices)):
            ia = enclosed_indices[a_i]
            ax0, ay0, ax1, ay1 = poly_bboxes[ia]
            a_area = max(1.0, (ax1 - ax0) * (ay1 - ay0))
            for b_i in range(a_i + 1, len(enclosed_indices)):
                ib = enclosed_indices[b_i]
                bx0, by0, bx1, by1 = poly_bboxes[ib]
                b_area = max(1.0, (bx1 - bx0) * (by1 - by0))
                iw = max(0.0, min(ax1, bx1) - max(ax0, bx0))
                ih = max(0.0, min(ay1, by1) - max(ay0, by0))
                if (iw * ih) / min(a_area, b_area) <= 0.45:
                    continue
                gx0 = max(0, int(np.floor(min(ax0, bx0))))
                gy0 = max(0, int(np.floor(min(ay0, by0))))
                gx1 = min(W, int(np.ceil(max(ax1, bx1))) + 1)
                gy1 = min(H, int(np.ceil(max(ay1, by1))) + 1)
                if gx1 - gx0 < 4 or gy1 - gy0 < 4:
                    continue
                ma_m = np.zeros((gy1 - gy0, gx1 - gx0), dtype=np.uint8)
                mb_m = np.zeros((gy1 - gy0, gx1 - gx0), dtype=np.uint8)
                cv2.fillPoly(ma_m, [np.array([[p[0] - gx0, p[1] - gy0] for p in bubble_infos[ia][0]], dtype=np.int32)], 1)
                cv2.fillPoly(mb_m, [np.array([[p[0] - gx0, p[1] - gy0] for p in bubble_infos[ib][0]], dtype=np.int32)], 1)
                denom_m = min(int(np.count_nonzero(ma_m)), int(np.count_nonzero(mb_m)))
                if denom_m > 0 and (np.count_nonzero(ma_m & mb_m) / float(denom_m)) > 0.50:
                    ra, rb = b_find(ia), b_find(ib)
                    if ra != rb:
                        b_parent[rb] = ra

        shared_clusters: dict[int, list[int]] = {}
        for i in enclosed_indices:
            shared_clusters.setdefault(b_find(i), []).append(i)

        for members in shared_clusters.values():
            if len(members) < 2:
                continue
            ux0 = max(0, int(np.floor(min(poly_bboxes[m][0] for m in members))) - 2)
            uy0 = max(0, int(np.floor(min(poly_bboxes[m][1] for m in members))) - 2)
            ux1 = min(W, int(np.ceil(max(poly_bboxes[m][2] for m in members))) + 2)
            uy1 = min(H, int(np.ceil(max(poly_bboxes[m][3] for m in members))) + 2)
            uh, uw = uy1 - uy0, ux1 - ux0
            if uh < 8 or uw < 8:
                continue
            union_mask = np.zeros((uh, uw), dtype=np.uint8)
            for m in members:
                pts_m = np.array([[p[0] - ux0, p[1] - uy0] for p in bubble_infos[m][0]], dtype=np.int32)
                cv2.fillPoly(union_mask, [pts_m], 1)

            sdf_u = fast_edt(union_mask > 0)
            max_u = max(1.0, float(np.max(sdf_u)))
            sdf_s = cv2.GaussianBlur(
                sdf_u.astype(np.float32), (0, 0), max(1.2, 0.06 * max_u)
            ) * (union_mask > 0).astype(np.float32)

            lobe_peaks: dict[int, tuple[float, float, float]] = {}
            for m in members:
                mtx, mty, mtw, mth = regions[m]["bbox"]
                ry_a, ry_b = max(0, mty - uy0), min(uh, mty - uy0 + mth)
                rx_a, rx_b = max(0, mtx - ux0), min(uw, mtx - ux0 + mtw)
                sub_s = sdf_s[ry_a:ry_b, rx_a:rx_b]
                if sub_s.size > 0 and float(np.max(sub_s)) > 0.0:
                    flat_i = int(np.argmax(sub_s))
                    py_l, px_l = divmod(flat_i, sub_s.shape[1])
                    pk_x, pk_y = int(rx_a + px_l), int(ry_a + py_l)
                else:
                    pk_x = int(np.clip(round(mtx - ux0 + 0.5 * mtw), 0, uw - 1))
                    pk_y = int(np.clip(round(mty - uy0 + 0.5 * mth), 0, uh - 1))

                for _ in range(uh + uw):
                    cur_val = float(sdf_s[pk_y, pk_x])
                    y_lo, y_hi = max(0, pk_y - 1), min(uh, pk_y + 2)
                    x_lo, x_hi = max(0, pk_x - 1), min(uw, pk_x + 2)
                    patch_s = sdf_s[y_lo:y_hi, x_lo:x_hi]
                    best_f = int(np.argmax(patch_s))
                    dy_l, dx_l = divmod(best_f, patch_s.shape[1])
                    nx_l, ny_l = x_lo + dx_l, y_lo + dy_l
                    if float(sdf_s[ny_l, nx_l]) <= cur_val + 1e-6:
                        break
                    pk_x, pk_y = nx_l, ny_l
                pk_r = max(1.0, float(sdf_s[pk_y, pk_x]))
                lobe_peaks[m] = (float(pk_x), float(pk_y), pk_r)

            l_parent = {m: m for m in members}

            def l_find(k: int) -> int:
                while l_parent[k] != k:
                    l_parent[k] = l_parent[l_parent[k]]
                    k = l_parent[k]
                return k

            for i_a in range(len(members)):
                ma = members[i_a]
                pax, pay, ps_a = lobe_peaks[ma]
                for i_b in range(i_a + 1, len(members)):
                    mb = members[i_b]
                    pbx, pby, ps_b = lobe_peaks[mb]
                    peak_dist = float(np.hypot(pax - pbx, pay - pby))
                    ts = np.linspace(0.0, 1.0, 32)
                    xs_b = np.clip(np.rint(pax + ts * (pbx - pax)).astype(np.int32), 0, uw - 1)
                    ys_b = np.clip(np.rint(pay + ts * (pby - pay)).astype(np.int32), 0, uh - 1)
                    bridge_min = float(np.min(sdf_u[ys_b, xs_b]))
                    if peak_dist <= 0.42 * min(ps_a, ps_b) or (
                        bridge_min >= 0.85 * min(ps_a, ps_b) and bridge_min > 2.0
                    ):
                        ra, rb = l_find(ma), l_find(mb)
                        if ra != rb:
                            l_parent[rb] = ra

            lobe_groups: dict[int, list[int]] = {}
            for m in members:
                lobe_groups.setdefault(l_find(m), []).append(m)

            surviving_members: list[int] = []
            for grp in lobe_groups.values():
                rep = grp[0]
                surviving_members.append(rep)
                if len(grp) >= 2:
                    is_v = regions[rep]["orientation"] == "vertical"
                    grp_sorted = sorted(
                        grp,
                        key=lambda idx_m: (
                            -regions[idx_m]["bbox"][0] if is_v else regions[idx_m]["bbox"][1]
                        ),
                    )
                    gx0 = min(regions[idx_m]["bbox"][0] for idx_m in grp)
                    gy0 = min(regions[idx_m]["bbox"][1] for idx_m in grp)
                    gx1 = max(regions[idx_m]["bbox"][0] + regions[idx_m]["bbox"][2] for idx_m in grp)
                    gy1 = max(regions[idx_m]["bbox"][1] + regions[idx_m]["bbox"][3] for idx_m in grp)
                    gw, gh = gx1 - gx0, gy1 - gy0
                    comb_ink = np.zeros((gh, gw), dtype=np.uint8)
                    comb_pts = []
                    comb_rubies = []
                    comb_lines, comb_quads, comb_detectors, comb_texts = [], [], [], []
                    for idx_m in grp_sorted:
                        bx_m, by_m, bw_m, bh_m = regions[idx_m]["bbox"]
                        im_sub = regions[idx_m].get("ink_mask_roi")
                        if im_sub is not None and im_sub.shape == (bh_m, bw_m):
                            comb_ink[by_m - gy0 : by_m - gy0 + bh_m, bx_m - gx0 : bx_m - gx0 + bw_m] |= (
                                im_sub > 0
                            ).astype(np.uint8)
                        comb_pts.extend(regions[idx_m].get("polygon", []))
                        comb_rubies.extend(regions[idx_m].get("ruby_pairs", []))
                        tracks = regions[idx_m].get("column_boxes", [])
                        texts = regions[idx_m].get("line_texts") or regions[idx_m]["source_text"].splitlines()
                        comb_lines.extend(tracks)
                        comb_texts.extend(texts if len(texts) == len(tracks) else [""] * len(tracks))
                        comb_quads.extend(regions[idx_m].get("line_polygons", []))
                        comb_detectors.extend(regions[idx_m].get("detector_polygons", []))
                    sep = "" if is_v else " "
                    joined_txt = sep.join(regions[idx_m]["source_text"] for idx_m in grp_sorted if regions[idx_m]["source_text"])
                    if pre_detected_regions is None and req.recognize_text:
                        crop_m = raw_rgb[max(0, gy0 - 3) : min(H, gy1 + 3), max(0, gx0 - 3) : min(W, gx1 + 3)]
                        rec_t, rec_e = recognize_region_crop(crop_m, vertical=is_v, prefer_japanese=default_vertical)
                        if rec_t:
                            joined_txt = rec_t
                            regions[rep]["ocr_entropy"] = rec_e
                    regions[rep]["bbox"] = [gx0, gy0, gw, gh]
                    regions[rep]["ink_mask_roi"] = comb_ink
                    regions[rep]["source_text"] = joined_txt
                    regions[rep]["ruby_pairs"] = comb_rubies
                    regions[rep]["column_boxes"] = comb_lines
                    regions[rep]["line_texts"] = comb_texts
                    regions[rep]["line_polygons"] = comb_quads
                    regions[rep]["detector_polygons"] = comb_detectors
                    if len(comb_pts) >= 3:
                        hull_m = cv2.convexHull(np.array(comb_pts, dtype=np.float32))
                        regions[rep]["polygon"] = [[float(p[0][0]), float(p[0][1])] for p in hull_m]
                    for drop_m in grp[1:]:
                        merged_away.add(drop_m)

            if len(surviving_members) >= 2:
                peaks_list = [lobe_peaks[m] for m in surviving_members]
                owner = _geodesic_voronoi_owners(union_mask, peaks_list)
                for k_idx, m in enumerate(surviving_members):
                    cell = ((union_mask > 0) & (owner == k_idx)).astype(np.uint8)
                    cnts, _ = cv2.findContours(cell, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_NONE)
                    if cnts:
                        best_c = max(cnts, key=cv2.contourArea)
                        if cv2.contourArea(best_c) >= 64:
                            ap = cv2.approxPolyDP(best_c, 0.75, True)
                            bubble_infos[m][0] = [[float(p[0][0] + ux0), float(p[0][1] + uy0)] for p in ap]
                    mtx_m, mty_m, mtw_m, mth_m = regions[m]["bbox"]
                    im_m = regions[m].get("ink_mask_roi")
                    if im_m is not None and im_m.shape == (mth_m, mtw_m):
                        gx_a, gy_a = max(0, mtx_m - ux0), max(0, mty_m - uy0)
                        gx_b, gy_b = min(uw, mtx_m + mtw_m - ux0), min(uh, mty_m + mth_m - uy0)
                        if gx_b > gx_a and gy_b > gy_a:
                            lx_a, ly_a = gx_a - (mtx_m - ux0), gy_a - (mty_m - uy0)
                            lx_b, ly_b = lx_a + (gx_b - gx_a), ly_a + (gy_b - gy_a)
                            im_new = np.zeros_like(im_m)
                            im_new[ly_a:ly_b, lx_a:lx_b] = im_m[ly_a:ly_b, lx_a:lx_b]
                            if np.any(im_new):
                                regions[m]["ink_mask_roi"] = im_new

    # A detector may supply one block spanning both lobes, or the shared
    # contour pass may have grouped them at a common distance maximum.
    def _read_part(box, vertical, whole=False):
        x, y, w, h = box
        crop = raw_rgb[max(0, y):y+h, max(0, x):x+w]
        if not crop.size:
            return "", 1.0
        if not vertical and not whole:
            # The detector already located this row. Re-detecting it inside
            # a tight crop can return no boxes even for legible lettering.
            ocr = _ocr_tps._get_rapidocr()
            if getattr(ocr, "text_rec", None) is not None:
                with _ocr_tps._rapid_inference_lock:
                    rows, _ = ocr.text_rec([cv2.cvtColor(crop, cv2.COLOR_RGB2BGR)])
                if rows and rows[0][0].strip():
                    return rows[0][0].strip(), _ocr_tps._shannon_binary_entropy(rows[0][1])
        return recognize_region_crop(crop, vertical=vertical, prefer_japanese=default_vertical)

    for idx in range(n_reg):
        if idx in merged_away:
            continue
        parts = split_region(regions[idx], bubble_infos[idx],
                             _read_part if req.recognize_text and pre_detected_regions is None else None)
        if parts:
            (regions[idx], bubble_infos[idx]), (other, info) = parts
            regions[idx]["dialogue_group"] = other["dialogue_group"] = idx
            regions.append(other)
            bubble_infos.append(info)

    # Deduplicate tiny floating micro-fragments wholly enclosed inside an existing larger region
    # (e.g. a stray sub-character box spawned inside a multi-column vertical dialogue block)
    # and cross-axis duplicate boxes covering the exact same text block.
    if pre_detected_regions is None and len(regions) >= 2:
        for i_sub in range(len(regions)):
            if i_sub in merged_away:
                continue
            ax, ay, aw, ah = regions[i_sub]["bbox"]
            area_a = float(max(aw * ah, 1))
            ori_a = regions[i_sub].get("orientation", "vertical")
            enc_a = bubble_infos[i_sub][1] not in ("floating_sfx", "diegetic_surface")
            for j_sup in range(len(regions)):
                if j_sup == i_sub or j_sup in merged_away:
                    continue
                bx, by, bw_j, bh_j = regions[j_sup]["bbox"]
                area_b = float(max(bw_j * bh_j, 1))
                ix0, iy0 = max(ax, bx), max(ay, by)
                ix1, iy1 = min(ax + aw, bx + bw_j), min(ay + ah, by + bh_j)
                if ix1 <= ix0 or iy1 <= iy0:
                    continue
                inter = float((ix1 - ix0) * (iy1 - iy0))
                ori_b = regions[j_sup].get("orientation", "vertical")
                enc_b = bubble_infos[j_sup][1] not in ("floating_sfx", "diegetic_surface")

                is_micro_sub = (
                    (not enc_a)
                    and area_a < 0.25 * area_b
                    and (inter / area_a) >= 0.90
                )
                is_cross_axis_dup = (
                    ori_a != ori_b
                    # A nested kana-sized box covers the smaller region only.
                    # Discard a whole track only when both extents agree.
                    and (inter / max(area_a, area_b)) >= 0.70
                    and (
                        (enc_b and not enc_a)
                        or (enc_a == enc_b and (ori_b == ("vertical" if (default_vertical or vert_geom_span > horiz_geom_span) else "horizontal")))
                    )
                )
                if is_micro_sub or is_cross_axis_dup:
                    im_a = regions[i_sub].get("ink_mask_roi")
                    im_b = regions[j_sup].get("ink_mask_roi")
                    if im_a is not None and im_b is not None and im_a.shape == (ah, aw) and im_b.shape == (bh_j, bw_j):
                        im_b[iy0 - by : iy1 - by, ix0 - bx : ix1 - bx] |= (
                            im_a[iy0 - ay : iy1 - ay, ix0 - ax : ix1 - ax] > 0
                        ).astype(np.uint8)
                    merged_away.add(i_sub)
                    break

    stroke_owners = np.zeros((H, W), np.int32)
    for region_index, region in enumerate(regions):
        x, y, width, height = region["bbox"]
        ink = region.get("ink_mask_roi")
        if region_index not in merged_away and ink is not None:
            stroke_owners[y:y + height, x:x + width] += ink > 0

    def _prepare_node_layout(item: tuple[int, dict]) -> dict | None:
        idx, reg = item
        tx, ty, tw, th = reg["bbox"]
        bubble_poly, bubble_kind, tail_tip, tail_dir = bubble_infos[idx]
        is_vert_reg = reg["orientation"] == "vertical"
        ink_sub = reg.get("ink_mask_roi")
        if ink_sub is not None and ink_sub.shape == (th, tw) and np.any(ink_sub > 0):
            bm_pre, _ = separate_kanji_ruby_components((ink_sub > 0).astype(np.uint8), vertical=is_vert_reg)
            src_fs_init = estimate_source_font_scale(bm_pre, vertical=is_vert_reg, source_text=reg["source_text"])
        else:
            src_fs_init = float(min(tw, th))

        xs_all = [float(tx), float(tx + tw)]
        ys_all = [float(ty), float(ty + th)]
        if bubble_poly:
            for px, py in bubble_poly:
                xs_all.append(px)
                ys_all.append(py)
            pad_x = max(4, int(round(min(tw, th) * 0.12)))
            pad_y = pad_x
        else:
            pad_x = max(14, int(round(max(src_fs_init * 1.30, tw * 0.28))))
            pad_y = max(12, int(round(max(src_fs_init * 0.90, th * 0.28))))

        rx0 = max(0, int(np.floor(min(xs_all))) - pad_x)
        ry0 = max(0, int(np.floor(min(ys_all))) - pad_y)
        rx1 = min(W, int(np.ceil(max(xs_all))) + pad_x)
        ry1 = min(H, int(np.ceil(max(ys_all))) + pad_y)
        rw, rh = rx1 - rx0, ry1 - ry0
        if rw < 4 or rh < 4:
            return None

        roi_rgb = raw_rgb[ry0:ry1, rx0:rx1]
        coarse_roi = np.zeros((rh, rw), dtype=np.uint8)
        if ink_sub is not None and ink_sub.shape == (th, tw):
            coarse_roi[ty - ry0 : ty - ry0 + th, tx - rx0 : tx - rx0 + tw] = (ink_sub > 0).astype(np.uint8)
        else:
            roi_g0 = cv2.cvtColor(roi_rgb[ty - ry0 : ty - ry0 + th, tx - rx0 : tx - rx0 + tw], cv2.COLOR_RGB2GRAY).astype(np.float32)
            ink_threshold, _ = otsu_threshold_and_eta(roi_g0)
            df0 = np.mean(roi_g0 < ink_threshold) <= 0.55
            coarse_roi[ty - ry0 : ty - ry0 + th, tx - rx0 : tx - rx0 + tw] = (
                (roi_g0 < ink_threshold) if df0 else (roi_g0 > ink_threshold)
            ).astype(np.uint8)
        orig_ink_roi = coarse_roi.copy()

        recovery_support = None
        label_paper = None
        bmask_safe: np.ndarray | None = None
        bmask_sub: np.ndarray | None = None
        bmask_inner: np.ndarray | None = None
        frame_ink = None
        measured_outline = False
        measured_substrate = reg.get("paper_substrate", reg.get("screened_sign"))
        if measured_substrate is not None:
            sx, sy, substrate = measured_substrate
            sh, sw = substrate.shape
            px0, py0 = max(rx0, sx), max(ry0, sy)
            px1, py1 = min(rx1, sx+sw), min(ry1, sy+sh)
            bmask_sub = np.zeros((rh, rw), dtype=np.uint8)
            bmask_sub[py0-ry0:py1-ry0, px0-rx0:px1-rx0] = substrate[py0-sy:py1-sy, px0-sx:px1-sx]
        if bubble_poly and bubble_kind not in ("floating_sfx", "diegetic_surface"):
            bmask = np.zeros((rh, rw), dtype=np.uint8)
            bpts = np.array([[p[0] - rx0, p[1] - ry0] for p in bubble_poly], dtype=np.int32)
            cv2.fillPoly(bmask, [bpts], 1)
            bmask_inner = cv2.erode(bmask, np.ones((3, 3), np.uint8))
            bmask_sub = cv2.erode(bmask, np.ones((5, 5), np.uint8))
            if not np.any(bmask_sub):
                bmask_sub = bmask_inner
            wall_r = max(3, int(round(min(rw, rh) * 0.045)))
            ell_k = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * wall_r + 1, 2 * wall_r + 1))
            bmask_safe = cv2.erode(bmask, ell_k)
            if not np.any(bmask_safe):
                bmask_safe = bmask_sub
            if not is_color:
                rules = trace_enclosure_frame_rules(cv2.cvtColor(roi_rgb, cv2.COLOR_RGB2GRAY), bmask > 0)
                if np.any(rules & (coarse_roi > 0)):
                    frame_ink = rules
            # Tight text on a contrasting backing can be detected as one
            # solid ink island. Do not replace the paper with exterior art.
            interior = bmask > 0
            if interior.any() and np.mean(orig_ink_roi[interior] > 0) > .5 and not reg.get("scanned_balloon"):
                separated = separate_paper_ink(roi_rgb, interior)
                if separated is not None:
                    pigment, label_paper = separated
                    coarse_roi = pigment.astype(np.uint8)
                    orig_ink_roi = coarse_roi.copy()
            recovery_support = _balloon_ink_support(orig_ink_roi, reg, (rx0, ry0))
            if label_paper is not None:
                recovery_support = coarse_roi > 0
            elif np.any(bmask_safe) and not reg.get("scanned_balloon"):
                other_mask = np.zeros((rh, rw), dtype=np.uint8)
                for j_idx, j_reg in enumerate(regions):
                    if j_idx == idx or j_idx in merged_away:
                        continue
                    jx, jy, jw, jh = j_reg["bbox"]
                    jx0, jy0, jx1, jy1 = jx - rx0, jy - ry0, jx + jw - rx0, jy + jh - ry0
                    if jx1 <= 0 or jx0 >= rw or jy1 <= 0 or jy0 >= rh:
                        continue
                    j_ink = j_reg.get("ink_mask_roi")
                    if j_ink is not None and j_ink.shape == (jh, jw):
                        j_dil = cv2.dilate((j_ink > 0).astype(np.uint8), np.ones((7, 7), np.uint8))
                        sx0, sy0 = max(0, jx0), max(0, jy0)
                        sx1, sy1 = min(rw, jx1), min(rh, jy1)
                        if sx1 > sx0 and sy1 > sy0:
                            other_mask[sy0:sy1, sx0:sx1] |= j_dil[
                                sy0 - jy0 : sy1 - jy0, sx0 - jx0 : sx1 - jx0
                            ]
                    else:
                        ox0, oy0 = max(0, jx0 - 3), max(0, jy0 - 3)
                        ox1, oy1 = min(rw, jx1 + 3), min(rh, jy1 + 3)
                        if ox1 > ox0 and oy1 > oy0:
                            other_mask[oy0:oy1, ox0:ox1] = 1

                roi_gray = cv2.cvtColor(roi_rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)
                lobe_vals = roi_gray[bmask_safe > 0]
                t_lobe, eta_lobe = otsu_threshold_and_eta(lobe_vals)
                dark_fg = np.mean(lobe_vals < t_lobe) <= 0.50
                bg_part = (bmask_safe > 0) & ((roi_gray >= t_lobe) if dark_fg else (roi_gray <= t_lobe))
                sub_med = (
                    np.median(roi_rgb[bg_part].astype(np.float32), axis=0)
                    if np.any(bg_part)
                    else np.median(roi_rgb[bmask_safe > 0].astype(np.float32), axis=0)
                )
                channel_sigma = estimate_substrate_noise(roi_rgb, bg_part)
                background_samples = roi_rgb[bg_part] if bg_part.any() else np.empty((0, 3))
                is_uniform_sub = bool(
                    len(background_samples)
                    and np.quantile(substrate_squared_distance(background_samples, sub_med, channel_sigma), 0.75) <= chi2.ppf(0.75, 3)
                )

                lobe_ink = np.zeros((rh, rw), dtype=np.uint8)
                if is_uniform_sub:
                    lobe_dev = substrate_squared_distance(roi_rgb, sub_med, channel_sigma)
                    critical = chi2.isf(0.05 / max(1, np.count_nonzero(bmask_safe)), 3)
                    lobe_ink = (
                        (lobe_dev > critical) & (bmask_safe > 0) & (other_mask == 0)
                    ).astype(np.uint8)
                elif eta_lobe > 0:
                    lobe_ink = (
                        ((roi_gray < t_lobe) if dark_fg else (roi_gray > t_lobe))
                        & (bmask_safe > 0)
                        & (other_mask == 0)
                    ).astype(np.uint8)

                lobe_ink[~recovery_support] = 0
                if np.any(lobe_ink > 0):
                    iy, ix = np.nonzero(lobe_ink > 0)
                    if iy.size >= 12:
                        nx0, ny0 = int(ix.min()) + rx0, int(iy.min()) + ry0
                        nx1, ny1 = int(ix.max()) + 1 + rx0, int(iy.max()) + 1 + ry0
                        if pre_detected_regions is None and req.recognize_text and not reg.get("line_texts") and (
                            (tx - nx0) > 6 or (nx1 - (tx + tw)) > 6 or (ty - ny0) > 6 or (ny1 - (ty + th)) > 6
                        ):
                            sub_med_u8 = np.clip(np.rint(sub_med), 0, 255).astype(np.uint8)
                            clean_lobe_canvas = np.broadcast_to(sub_med_u8, roi_rgb.shape).copy()
                            allowed_lobe = (bmask_sub > 0) & (other_mask == 0)
                            clean_lobe_canvas[allowed_lobe] = roi_rgb[allowed_lobe]
                            lobe_crop = clean_lobe_canvas[
                                max(0, ny0 - ry0 - 3) : min(rh, ny1 - ry0 + 3),
                                max(0, nx0 - rx0 - 3) : min(rw, nx1 - rx0 + 3),
                            ]
                            full_txt, full_ent = recognize_region_crop(
                                lobe_crop,
                                vertical=(reg["orientation"] == "vertical"),
                                prefer_japanese=default_vertical,
                            )
                            if full_txt and (
                                len(full_txt) >= len(reg["source_text"])
                                or full_ent < float(reg.get("ocr_entropy", 1.0))
                            ):
                                reg = dict(reg)
                                reg["source_text"] = full_txt
                                reg["ocr_entropy"] = full_ent
                        old_x1, old_y1 = tx + tw, ty + th
                        tx, ty = min(tx, nx0), min(ty, ny0)
                        tw = max(old_x1, nx1) - tx
                        th = max(old_y1, ny1) - ty
                        reg = dict(reg)
                        reg["bbox"] = [tx, ty, tw, th]
                        coarse_roi = orig_ink_roi | lobe_ink

        if frame_ink is not None and text_probability is not None:
            silhouette = recover_frame_adjacent_outline_ink(
                cv2.cvtColor(roi_rgb, cv2.COLOR_RGB2GRAY),
                text_probability[ry0:ry1, rx0:rx1], bmask > 0, frame_ink,
            )
            if silhouette is not None:
                coarse_roi = silhouette.astype(np.uint8)
                orig_ink_roi = coarse_roi.copy()
                measured_outline = True
                column = _measured_vertical_column(rx0, ry0, silhouette)
                _, _, column_w, column_h = column["bbox"]
                if column_h > 2 * column_w:
                    is_vert_reg = True
                    reg = dict(reg, orientation="vertical", column_boxes=column["column_boxes"],
                               line_polygons=column["line_polygons"], col_scale_px=float(column_w))
        if frame_ink is not None:
            orig_ink_roi[frame_ink] = 0
            coarse_roi[frame_ink] = 0
        text_domain = coarse_roi.copy()
        if not measured_outline:
            for polygon in reg.get("line_polygons") or []:
                local = np.rint(np.asarray(polygon) - [rx0, ry0]).astype(np.int32)
                cv2.fillPoly(text_domain, [local], 1)
        if frame_ink is not None:
            text_domain[frame_ink] = 0

        outline = None
        source_review_lines = (
            _outlined_source_bands(roi_rgb, coarse_roi > 0, rx0, ry0)
            if measured_outline and is_vert_reg else []
        )
        outlined_exclamations = None
        if is_vert_reg and not is_color and bubble_kind == "floating_sfx" and measured_substrate is None:
            local_lines = [[x - rx0, y - ry0, w, h] for x, y, w, h in reg.get("column_boxes") or []]
            outlined_exclamations = recover_outlined_exclamations(roi_rgb, local_lines)
            if outlined_exclamations is not None:
                punctuation_ink, expanded_lines = outlined_exclamations
                coarse_roi |= punctuation_ink
                orig_ink_roi |= punctuation_ink
                source_review_lines = [[x + rx0, y + ry0, w, h] for x, y, w, h in expanded_lines]
        if (outlined_exclamations is None and is_vert_reg and not is_color and bubble_kind == "floating_sfx" and measured_substrate is None
                and np.count_nonzero(coarse_roi) < np.sqrt(np.count_nonzero(text_domain))):
            boxes = reg.get("column_boxes") or []
            widths = [w for _, _, w, h in boxes if h > 2 * w]
            if widths:
                reach = int(np.median(widths))
                track = cv2.dilate(text_domain, np.ones((2 * reach + 1, 1), np.uint8)) > 0
                main_width = int(np.median([w for w in widths if w >= reach]))
                extended = cv2.dilate(text_domain, np.ones((6 * main_width + 1, 1), np.uint8)) > 0
                foreign = stroke_owners[ry0:ry1, rx0:rx1] > orig_ink_roi
                outline = recover_closed_light_outlines(roi_rgb, track & ~foreign, extended & ~foreign)
                if outline is not None:
                    review_ink = outline[0].copy()
                    for other_idx, other in enumerate(regions):
                        if other_idx == idx or other_idx in merged_away:
                            continue
                        ox, oy, ow, oh = other["bbox"]
                        if ox < rx1 and oy < ry1 and ox + ow > rx0 and oy + oh > ry0:
                            review_ink[max(oy-ry0, 0):oy+oh-ry0, max(ox-rx0, 0):ox+ow-rx0] = False
                    source_review_lines = _expand_outlined_column_geometry(boxes, review_ink, (rx0, ry0))

        source_ink = coarse_roi > 0
        init_style = StyleSpec(orientation=reg["orientation"])
        init_style.source_font_size_px = _estimate_node_font_size(
            reg, source_ink, tx, ty, tw, th, rx0, ry0, rw, rh, src_fs_init, init_style.font_category
        )
        sdf_poly = bubble_poly if bubble_poly else [
            [float(tx), float(ty)],
            [float(tx + tw), float(ty)],
            [float(tx + tw), float(ty + th)],
            [float(tx), float(ty + th)],
        ]
        sdf_roi, _ = build_interior_sdf((rh, rw), (rx0, ry0), sdf_poly)
        b_min, b_max = estimate_char_budget_from_sdf(
            sdf_roi, reg["source_text"], source_font_size_px=init_style.source_font_size_px, style=init_style
        )

        peak_prob = None
        mean_ink_prob = None
        if text_probability is not None:
            tp_roi = text_probability[ry0:ry1, rx0:rx1]
            if np.any(text_domain > 0):
                peak_prob = float(np.max(tp_roi[text_domain > 0]))
            else:
                peak_prob = float(np.max(tp_roi))
            if np.any(coarse_roi > 0):
                mean_ink_prob = float(np.mean(tp_roi[coarse_roi > 0]))
            else:
                mean_ink_prob = 0.0

        ocr_ent = float(reg.get("ocr_entropy", 0.0))
        reasons: list[str] = []
        if ocr_ent > 0.45:
            reasons.append("high_ocr_entropy")
        if reg.get("ruby_pairs"):
            reasons.append("gikun_ruby_dual_semantics")
        if measured_outline:
            reasons.append("measured_hollow_ink")
        light_ink_roi = None
        trailing_mark_count = int(reg.get("source_trailing_mark_count", 0))
        if light_ink is not None:
            supported = light_ink[ry0:ry1, rx0:rx1] & (text_domain > 0)
            observed = orig_ink_roi > 0
            if np.count_nonzero(supported & observed) > np.count_nonzero(observed) / 2:
                light_ink_roi = supported
                if not is_vert_reg and bubble_kind == "floating_sfx":
                    trailing_mark_count = _trailing_light_mark_count(reg.get("line_polygons") or [], light_mark_groups)
        if reg.get("sparse_text_evidence"):
            reasons.append("sparse_text_evidence")
        elif light_ink_roi is not None:
            reasons.append("sparse_text_evidence")
        unc_score = float(np.clip(0.45 * ocr_ent, 0.0, 1.0))

        return {
            "id": f"node_{idx + 1:03d}",
            "bbox": reg["bbox"],
            "polygon": reg["polygon"],
            "bubble_polygon": bubble_poly,
            "tail_tip": tail_tip,
            "tail_dir": tail_dir,
            "spine_points": reg["spine_points"],
            "source_lines": reg.get("column_boxes") or [],
            "source_review_lines": source_review_lines,
            "source_quadrilaterals": reg.get("line_polygons") or [],
            "detector_quadrilaterals": reg.get("detector_polygons") or [],
            "source_readings": reg.get("source_readings", []) if pre_detected_regions is not None else [],
            "caption_group": reg.get("caption_group", ""),
            "protected_caption_ordinal": reg.get("protected_caption_ordinal", False),
            "source_trailing_mark_count": trailing_mark_count,
            "source_exclamation_count": len(source_review_lines) if outlined_exclamations is not None else 0,
            "bubble_kind": bubble_kind,
            "source_text": "!" * len(source_review_lines) if outlined_exclamations is not None else reg["source_text"],
            "recognition_pending": not req.recognize_text,
            "ruby_pairs": reg["ruby_pairs"],
            "char_budget_min": b_min,
            "char_budget_max": b_max,
            "style": init_style,
            "patches": PatchLayers(
                roi=[rx0, ry0, rw, rh],
                source_observed_ink_png_b64=encode_png_b64(coarse_roi * 255) if measured_outline else "",
            ),
            "uncertainty": UncertaintySpec(
                score=unc_score,
                ocr_entropy=ocr_ent,
                reasons=reasons,
                needs_review=bool(unc_score >= 0.38 or "sparse_text_evidence" in reasons),
            ),
            "_idx": idx,
            "_dialogue_group": reg.get("dialogue_group"),
            "_dialogue_axis": reg.get("dialogue_axis"),
            "_reg": reg,
            "_roi": (rx0, ry0, rw, rh),
            "_coarse_roi": coarse_roi,
            "_orig_ink_roi": orig_ink_roi,
            "_closed_outline": outline,
            "_outlined_exclamations": outlined_exclamations,
            "_light_ink_roi": light_ink_roi,
            "_bmask_safe": bmask_safe,
            "_bmask_sub": bmask_sub,
            "_bmask_inner": bmask_inner,
            "_frame_ink": frame_ink,
            "_recovery_support": recovery_support,
            "_label_paper": label_paper,
            "_measured_outline": measured_outline,
            "_text_domain": text_domain,
            "_src_fs_init": src_fs_init,
            "_sdf_roi": sdf_roi,
            "_peak_prob": peak_prob,
            "_mean_ink_prob": mean_ink_prob,
            "_ink_pixels": int(np.count_nonzero(coarse_roi)),
            "_bbox_area": float(tw * th),
            "_char_count": len([c for c in reg["source_text"].strip() if not c.isspace()]),
            "_low_confidence_candidate": False,
        }

    active_items = [(idx, reg) for idx, reg in enumerate(regions) if idx not in merged_away]
    if len(active_items) <= 1:
        stage1_meta = [res for res in (_prepare_node_layout(it) for it in active_items) if res is not None]
    else:
        stage1_meta = [res for res in _NODE_POOL.map(_prepare_node_layout, active_items) if res is not None]

    if pre_detected_regions is None and text_probability is not None and len(stage1_meta) >= 2:
        page_cut, _ = otsu_threshold_and_eta(text_probability)
        if page_cut > 0.0 and any((m.get("_peak_prob") or 0.0) > page_cut for m in stage1_meta):
            kept_stage1 = [
                m for m in stage1_meta
                if not (
                    m.get("bubble_kind") in ("floating_sfx", "diegetic_surface")
                    and m["_reg"].get("paper_substrate") is None
                    and not m["source_exclamation_count"]
                    and (m.get("_peak_prob") or 0.0) <= page_cut
                    and (m.get("_mean_ink_prob") or 0.0) < 0.15 * page_cut
                )
            ]
            if kept_stage1:
                stage1_meta = kept_stage1

    stroke_owners = np.zeros((H, W), np.int32)
    for m in stage1_meta:
        rx0_m, ry0_m, rw_m, rh_m = m["_roi"]
        stroke_owners[ry0_m : ry0_m + rh_m, rx0_m : rx0_m + rw_m] += m["_orig_ink_roi"] > 0

    skip_source_ocr = (not req.recognize_text) and (
        req.skip_source_ocr
        or os.environ.get("PRISM_T_SKIP_SOURCE_OCR", "").strip().lower() in ("1", "true", "yes", "on")
    )
    if pre_detected_regions is None and stage1_meta and not skip_source_ocr:
        auto_vertical_manga = (
            req.format_profile == "auto"
            and profile != "webtoon_vertical"
            and vert_geom_span > horiz_geom_span
        )
        has_ja_script = default_vertical or auto_vertical_manga or any(
            "\u3040" <= ch <= "\u30ff" for m in stage1_meta for ch in m["source_text"]
        )
        specs = [
            (m["source_quadrilaterals"], m["style"].orientation == "vertical", has_ja_script)
            for m in stage1_meta
        ]
        all_readings = collect_page_source_readings(raw_rgb, specs, format_profile=profile)
        for m, rds in zip(stage1_meta, all_readings):
            if m["_measured_outline"] and len(m["source_lines"]) == 1 and m["style"].orientation == "vertical":
                rx, ry, _, _ = m["_roi"]
                x, y, w, h = m["source_lines"][0]
                ink = m["_coarse_roi"][y-ry:y-ry+h, x-rx:x-rx+w] > 0
                isolated = np.where(ink[:, :, None], raw_rgb[y:y+h, x:x+w], 255).astype(np.uint8)
                quad = [[0, 0], [w, 0], [w, h], [0, h]]
                measured_readings = collect_source_readings(isolated, [quad], True, has_ja_script, profile)
                for reading in measured_readings:
                    reading["recognizer"] += "_isolated_ink"
                rds.extend(measured_readings)
                if len(m["source_review_lines"]) > 1:
                    m["source_review_readings"] = collect_outline_fragment_readings(
                        raw_rgb, m["_coarse_roi"], (rx, ry), m["source_review_lines"],
                    )
            m["source_readings"] = rds
        if req.format_profile == "auto" and profile != "webtoon_vertical" and profile != "manga_rtl":
            readings_have_kana = any(
                "\u3040" <= ch <= "\u30ff"
                for m in stage1_meta
                for rd in m.get("source_readings") or []
                for ch in str(rd.get("text", ""))
            )
            if readings_have_kana and vert_geom_span >= horiz_geom_span:
                profile = "manga_rtl"
                default_vertical = True

    _tag_low_confidence_candidates(stage1_meta, text_probability)

    stage1_meta = build_narrative_dag_and_ground_speakers(
        raw_rgb, stage1_meta, profile=profile, is_spread=is_spread, gutter_x=gutter_x
    )
    # Assign canonical IDs in reading_order so lexicographical ID order agrees
    # with visual reading order across all downstream serialization and schemas.
    for rank, m in enumerate(stage1_meta):
        m["id"] = f"node_{rank + 1:03d}"

    layout_nodes = [
        TextNode(**{k: v for k, v in m.items() if not k.startswith("_")})
        for m in stage1_meta
    ]
    layout_ms = (time.perf_counter() - t0) * 1000.0
    layout_dom = PageDOM(
        schema_version=1,
        width=W,
        height=H,
        format_profile=profile,
        is_color=is_color,
        paper_tint_rgb=paper_tint,
        seam_slices=req.seam_slices,
        is_spread=is_spread,
        gutter_x=gutter_x,
        nodes=layout_nodes,
        metrics=PageMetrics(
            total_nodes=len(layout_nodes),
            needs_review_nodes=sum(1 for n in layout_nodes if n.uncertainty.needs_review),
            analyze_ms=layout_ms,
        ),
    )

    cached_state = {
        "raw_rgb": raw_rgb,
        "raw_alpha": raw_page[:, :, 3].copy() if raw_page.shape[2] == 4 else None,
        "H": H,
        "W": W,
        "profile": profile,
        "is_color": is_color,
        "paper_tint": paper_tint,
        "seam_slices": req.seam_slices,
        "is_spread": is_spread,
        "gutter_x": gutter_x,
        "default_vertical": default_vertical,
        "recognize_text": req.recognize_text,
        "text_probability": text_probability,
        "stroke_owners": stroke_owners,
        "stage1_meta": stage1_meta,
    }
    return layout_dom, cached_state


def _restore_from_state(
    state: dict,
    reference_edition_png_b64: str | None = None,
    exclude_node_ids: list[str] | None = None,
) -> AnalyzeResponse:
    t0 = time.perf_counter()
    raw_rgb: np.ndarray = state["raw_rgb"]
    H: int = state["H"]
    W: int = state["W"]
    profile = state["profile"]
    is_color: bool = state["is_color"]
    paper_tint: list[int] = state["paper_tint"]
    seam_slices = state["seam_slices"]
    is_spread: bool = state["is_spread"]
    gutter_x: int | None = state["gutter_x"]
    text_probability: np.ndarray | None = state["text_probability"]
    stage1_meta: list[dict] = state["stage1_meta"]

    exclude_set = set(exclude_node_ids or [])
    excluded_ink: np.ndarray | None = None
    if exclude_set:
        kept_meta = [m for m in stage1_meta if m["id"] not in exclude_set]
        stroke_owners = np.zeros((H, W), np.int32)
        excluded_ink = np.zeros((H, W), dtype=bool)
        for m in stage1_meta:
            rx0, ry0, rw, rh = m["_roi"]
            ink = m["_orig_ink_roi"] > 0
            if m["id"] in exclude_set:
                excluded_ink[ry0 : ry0 + rh, rx0 : rx0 + rw] |= ink
            else:
                stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] += ink
        excluded_ink &= stroke_owners == 0
    else:
        kept_meta = stage1_meta
        stroke_owners = state["stroke_owners"]

    aligned_ref_full: np.ndarray | None = None
    ref_valid_mask: np.ndarray | None = None
    if reference_edition_png_b64:
        ref_rgb = decode_image_b64(reference_edition_png_b64, mode="RGB")
        ok_align, aligned_ref, valid_m = align_cross_edition_clean_plate(raw_rgb, ref_rgb)
        if ok_align:
            aligned_ref_full = aligned_ref
            ref_valid_mask = valid_m

    def _phase2a_prepare(m: dict) -> dict:
        reg = m["_reg"]
        tx, ty, tw, th = reg["bbox"]
        rx0, ry0, rw, rh = m["_roi"]
        roi_rgb = raw_rgb[ry0 : ry0 + rh, rx0 : rx0 + rw]
        coarse_roi = m["_coarse_roi"]
        orig_ink_roi = m["_orig_ink_roi"]
        bmask_safe = m["_bmask_safe"]
        bmask_sub = m["_bmask_sub"]
        text_domain = m["_text_domain"]
        bubble_kind = m["bubble_kind"]
        light_ink_roi = m.get("_light_ink_roi")

        if text_probability is not None:
            stroke_alpha = refine_text_alpha(
                roi_rgb, text_probability[ry0 : ry0 + rh, rx0 : rx0 + rw], text_domain, observed_ink=coarse_roi
            )
            distances = fast_edt(stroke_alpha > 0)
            radii = distances[distances > 0]
            stroke_w = float(2 * np.median(radii)) if radii.size else 1.0
            stroke_mod = float(np.median(np.abs(2 * radii - stroke_w)) / stroke_w) if radii.size else 0.0
        else:
            stroke_alpha, stroke_w, stroke_mod = build_stroke_trimap_and_alpha(roi_rgb, coarse_mask=coarse_roi)
        refined_stroke = stroke_alpha.copy()

        text_guard = np.zeros((rh, rw), dtype=np.uint8)
        col_boxes = reg.get("column_boxes") or []
        if bubble_kind == "floating_sfx" and len(col_boxes) >= 2:
            c_pad = max(3, int(round(max(stroke_w * 1.4, float(reg.get("col_scale_px", min(tw, th))) * 0.14))))
            for cb in col_boxes:
                cx0, cy0, cw_c, ch_c = cb
                gx0, gy0 = max(0, cx0 - rx0 - c_pad), max(0, cy0 - ry0 - c_pad)
                gx1, gy1 = min(rw, cx0 + cw_c - rx0 + c_pad), min(rh, cy0 + ch_c - ry0 + c_pad)
                if gx1 > gx0 and gy1 > gy0:
                    text_guard[gy0:gy1, gx0:gx1] = 1
        else:
            g_pad = max(5, int(round(max(stroke_w * 3.0, min(tw, th) * 0.16))))
            gx0, gy0 = max(0, tx - rx0 - g_pad), max(0, ty - ry0 - g_pad)
            gx1, gy1 = min(rw, tx - rx0 + tw + g_pad), min(rh, ty - ry0 + th + g_pad)
            text_guard[gy0:gy1, gx0:gx1] = 1
        if bmask_safe is not None and np.any(bmask_safe):
            orig_dil = cv2.dilate(coarse_roi, np.ones((5, 5), np.uint8))
            text_guard = (text_guard & bmask_safe) | orig_dil
        stroke_alpha = stroke_alpha * text_guard.astype(np.float32)
        light_ink_domain = None
        open_text = bubble_kind in ("floating_sfx", "diegetic_surface")
        on_paper = reg.get("paper_substrate") is not None
        on_screened_sign = reg.get("screened_sign") is not None
        flat_ink = None
        gradient = None
        closed_outlines = None
        outline_style = None
        if (open_text and not is_color and not on_paper and not on_screened_sign
                and reg["orientation"] == "vertical"
                and min(np.count_nonzero(coarse_roi), np.count_nonzero(stroke_alpha)) < np.sqrt(np.count_nonzero(text_domain))):
            widths = [w for _, _, w, h in col_boxes if h > 2 * w]
            if widths:
                reach = int(np.median(widths))
                track = cv2.dilate(text_domain, np.ones((2 * reach + 1, 1), np.uint8)) > 0
                main_width = int(np.median([w for w in widths if w >= reach]))
                continuation = cv2.dilate(text_domain, np.ones((6 * main_width + 1, 1), np.uint8)) > 0
                foreign = stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] > orig_ink_roi
                outline = m["_closed_outline"]
                if outline is None:
                    outline = recover_closed_light_outlines(roi_rgb, track & ~foreign, continuation & ~foreign)
                if outline is not None:
                    closed_outlines, fill, rim, rim_width = outline
                    closed_outlines = closed_outlines & ~foreign
                    outline_style = (float(main_width), fill, rim, rim_width)
                    stroke_alpha[closed_outlines] = 1
        if profile == "webtoon_vertical" and is_color and open_text and not on_paper:
            neighbors = np.zeros((rh, rw), dtype=np.uint8)
            for other in stage1_meta:
                if other is m:
                    continue
                ox, oy, ow, oh = other["bbox"]
                if ox >= rx0+rw or oy >= ry0+rh or ox+ow <= rx0 or oy+oh <= ry0:
                    continue
                for polygon in other["source_quadrilaterals"]:
                    vertices = np.rint(np.asarray(polygon) - [rx0, ry0]).astype(np.int32)
                    cv2.fillPoly(neighbors, [vertices], 1)
            recovered = recover_flat_substrate_ink(roi_rgb, text_domain > 0, coarse_roi > 0, neighbors > 0)
            if recovered is not None:
                flat_ink, bmask_sub = recovered
                stroke_alpha = flat_ink.astype(np.float32)
            elif bubble_kind == "floating_sfx" and reg["orientation"] == "horizontal" and aligned_ref_full is None:
                heights = [h for _, _, w, h in col_boxes if w > h]
                if heights and np.count_nonzero(text_domain.any(axis=1)) > 2 * np.median(heights):
                    gradient = restore_light_lettering_on_gradient(
                        roi_rgb, text_domain > 0, coarse_roi > 0, neighbors > 0, float(np.median(heights)),
                    )
                    if gradient is not None:
                        stroke_alpha = gradient[0].astype(np.float32)
        if on_paper or on_screened_sign or m["_label_paper"] is not None:
            stroke_alpha = coarse_roi.astype(np.float32)
        elif reg.get("scanned_balloon") or reg.get("detached_ink_measured") or m["_measured_outline"]:
            stroke_alpha = coarse_roi.astype(np.float32)
        elif reg.get("narrow_bubble_ink"):
            stroke_alpha[orig_ink_roi > 0] = 1
        elif m["_outlined_exclamations"] is not None:
            stroke_alpha[m["_outlined_exclamations"][0]] = 1
        elif light_ink_roi is not None and open_text and closed_outlines is None:
            # Speckled substrate can look like a broad halo. Use the observed
            # radial pigment band to bound the outline.
            light_ink_domain, has_outline = light_ink_outline_domain(roi_rgb, light_ink_roi)
            stroke_alpha[~light_ink_domain] = 0
            stroke_alpha[light_ink_domain if has_outline else light_ink_roi] = 1
        elif flat_ink is None and gradient is None and is_color and open_text and text_probability is not None:
            gray = cv2.cvtColor(roi_rgb, cv2.COLOR_RGB2GRAY)
            light_fill = light_ink_on_dark_substrate(gray, coarse_roi > 0)
            foreign = stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] > orig_ink_roi
            writable = (stroke_alpha == 0) & (text_guard > 0) & ~foreign
            if np.any(light_fill & writable):
                outline_domain, has_outline = light_ink_outline_domain(roi_rgb, light_fill)
                stroke_alpha[(outline_domain if has_outline else light_fill) & writable] = 1
        excluded_roi = None if excluded_ink is None else excluded_ink[ry0 : ry0 + rh, rx0 : rx0 + rw]
        frame_ink = m["_frame_ink"]
        if frame_ink is not None:
            excluded_roi = frame_ink if excluded_roi is None else excluded_roi | frame_ink
        if m["_recovery_support"] is not None and not m["_measured_outline"]:
            foreign = stroke_owners[ry0:ry0+rh, rx0:rx0+rw] > orig_ink_roi
            forbidden = ~m["_recovery_support"] | foreign
            excluded_roi = forbidden if excluded_roi is None else excluded_roi | forbidden
        if excluded_roi is not None:
            stroke_alpha[excluded_roi] = 0

        enclosed = not open_text or on_paper or on_screened_sign or flat_ink is not None
        occlusion_evidence = text_probability[ry0 : ry0 + rh, rx0 : rx0 + rw] if text_probability is not None else None
        if closed_outlines is not None and occlusion_evidence is not None:
            occlusion_evidence = np.where(closed_outlines, occlusion_evidence.max(), occlusion_evidence)
        if gradient is not None:
            z2_mask, occ_amb = gradient[2].astype(np.uint8) * 255, 0.0
        else:
            z2_mask, occ_amb = extract_z2_foreground_occluders(
                roi_rgb,
                stroke_alpha,
                enclosed_bubble=enclosed,
                substrate_mask=bmask_sub,
                text_probability=occlusion_evidence,
            )
        if frame_ink is not None:
            z2_mask[frame_ink] = 255

        if not enclosed and closed_outlines is None and gradient is None:
            is_semi, unmixed_B, cont_alpha, unmix_fg, med_alpha = unmix_optical_alpha_layer(
                roi_rgb, stroke_alpha, observed_ink=coarse_roi,
            )
        else:
            is_semi, unmixed_B, cont_alpha, unmix_fg, med_alpha = False, roi_rgb, stroke_alpha, [12, 12, 14], 1.0

        ref_crop = None
        if aligned_ref_full is not None and ref_valid_mask is not None:
            if np.all(ref_valid_mask[ry0 : ry0 + rh, rx0 : rx0 + rw]):
                ref_crop = aligned_ref_full[ry0 : ry0 + rh, rx0 : rx0 + rw]

        inpaint_unknown = None
        needs_lama = False
        fast_restored = None
        path3_state = None
        active_erasure = (stroke_alpha > 0) & (z2_mask == 0)
        if m["_label_paper"] is not None and ref_crop is None:
            inpaint_unknown = active_erasure
            clean = roi_rgb.copy()
            clean[active_erasure] = m["_label_paper"]
            fast_restored = (clean, "solid_fill", 0.0, clean)
        elif gradient is not None:
            inpaint_unknown = active_erasure
        elif not (is_semi and ref_crop is None):
            inpaint_unknown = reconstruction_unknown(
                active_erasure, coarse_roi,
                stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] > orig_ink_roi,
            )
            restoration_substrate = bmask_sub
            if not is_color and reg.get("detached_ink_measured"):
                paper = detached_light_paper_samples(roi_rgb, stroke_alpha > 0, inpaint_unknown)
                if paper is not None:
                    restoration_substrate = paper
            fast_restored, path3_state = try_fast_clean_plate_roi(
                roi_rgb,
                stroke_alpha,
                z2_occluder_mask=z2_mask,
                aligned_ref_roi=ref_crop,
                substrate_mask=restoration_substrate,
                context_exclusion=inpaint_unknown,
                screened_surface=on_screened_sign,
            )
            if fast_restored is None and path3_state is not None:
                if path3_state[4]:
                    needs_lama = True
                else:
                    fast_restored = finish_path3_clean_plate_roi(
                        roi_rgb, path3_state, precomputed_lama_roi=None,
                    )
                    path3_state = None

        ctx = {
            "m": m,
            "roi": (rx0, ry0, rw, rh),
            "roi_rgb": roi_rgb,
            "stroke_alpha": stroke_alpha,
            "refined_stroke": refined_stroke,
            "z2_mask": z2_mask,
            "occ_amb": occ_amb,
            "enclosed": enclosed,
            "bmask_sub": bmask_sub,
            "is_semi": is_semi,
            "unmixed_B": unmixed_B,
            "cont_alpha": cont_alpha,
            "unmix_fg": unmix_fg,
            "med_alpha": med_alpha,
            "ref_crop": ref_crop,
            "inpaint_unknown": inpaint_unknown,
            "needs_lama": needs_lama,
            "fast_restored": fast_restored,
            "path3_state": path3_state,
            "excluded_ink": excluded_roi,
            "light_ink_domain": light_ink_domain,
            "flat_ink": flat_ink,
            "gradient": gradient,
            "closed_outlines": closed_outlines,
            "outline_style": outline_style,
            "finished": None,
        }
        if not needs_lama:
            ctx["finished"] = _phase2c_finish(ctx, None)
        return ctx

    def _phase2c_finish(
        ctx: dict, lama_full_arg: np.ndarray | None
    ) -> tuple[dict, tuple[np.ndarray, np.ndarray, np.ndarray]]:
        m = ctx["m"]
        reg = m["_reg"]
        tx, ty, tw, th = reg["bbox"]
        rx0, ry0, rw, rh = ctx["roi"]
        roi_rgb = ctx["roi_rgb"]
        coarse_roi = m["_coarse_roi"]
        orig_ink_roi = m["_orig_ink_roi"]
        bmask_sub = ctx["bmask_sub"]
        text_domain = m["_text_domain"]
        stroke_alpha = ctx["stroke_alpha"]
        refined_stroke = ctx["refined_stroke"]
        z2_mask = ctx["z2_mask"]
        occ_amb = ctx["occ_amb"]
        enclosed = ctx["enclosed"]
        is_semi = ctx["is_semi"]
        unmixed_B = ctx["unmixed_B"]
        cont_alpha = ctx["cont_alpha"]
        unmix_fg = ctx["unmix_fg"]
        med_alpha = ctx["med_alpha"]
        ref_crop = ctx["ref_crop"]
        inpaint_unknown = ctx["inpaint_unknown"]
        on_screened_sign = reg.get("screened_sign") is not None

        if ctx["gradient"] is not None:
            _, gradient_clean, _, rest_res = ctx["gradient"]
            clean_z0 = roi_rgb.copy()
            eff_alpha = stroke_alpha
            gradient_support = eff_alpha > 0
            clean_z0[gradient_support] = gradient_clean[gradient_support]
            inpaint_unknown_out = gradient_support
            inferred_background = clean_z0
            boundary_opacity = np.zeros(stroke_alpha.shape, np.float32)
            rest_path = "light_lettering_gradient"
        elif is_semi and ref_crop is None:
            clean_z0 = unmixed_B
            rest_path = "inverse_alpha_unmix"
            predicted = (1.0 - cont_alpha[:, :, None]) * clean_z0.astype(np.float32) + cont_alpha[:, :, None] * np.asarray(unmix_fg, np.float32)
            optical_support = cont_alpha > 0
            rest_res = float(np.sqrt(np.mean((predicted[optical_support] - roi_rgb[optical_support].astype(np.float32)) ** 2)) / 255.0)
            eff_alpha = cont_alpha
            inpaint_unknown_out = stroke_alpha > 0
            inferred_background = unmixed_B
            boundary_opacity = np.zeros(stroke_alpha.shape, np.float32)
        else:
            inpaint_unknown_out = inpaint_unknown
            if ctx["fast_restored"] is not None:
                clean_z0, rest_path, rest_res, inferred_background = ctx["fast_restored"]
            else:
                pre_lama = lama_full_arg[ry0 : ry0 + rh, rx0 : rx0 + rw] if (lama_full_arg is not None and ctx["needs_lama"]) else None
                clean_z0, rest_path, rest_res, inferred_background = finish_path3_clean_plate_roi(
                    roi_rgb, ctx["path3_state"], precomputed_lama_roi=pre_lama,
                )
            eff_alpha = stroke_alpha
            foreign = stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] > orig_ink_roi
            protected = foreign | (z2_mask > 0)
            if ctx["light_ink_domain"] is not None:
                protected |= ~ctx["light_ink_domain"]
            if ctx["excluded_ink"] is not None:
                protected |= ctx["excluded_ink"]
            if enclosed and bmask_sub is not None:
                protected |= bmask_sub == 0
            if (reg.get("paper_substrate") is not None or reg.get("scanned_balloon") or m["_measured_outline"]
                    or reg.get("detached_ink_measured") or on_screened_sign):
                protected |= coarse_roi == 0
            clean_z0, eff_alpha, boundary_opacity = unmix_stroke_boundary(
                roi_rgb, clean_z0, eff_alpha, inferred_background, coarse_roi,
                inpaint_unknown_out, protected, rest_res,
            )

        assess_paper = enclosed and rest_path != "fft_halftone_lattice" and ctx["flat_ink"] is None and not on_screened_sign
        audit_substrate = bmask_sub if assess_paper else None
        clean_z0, eff_alpha, uncovered_ink, residual_ink, repaired_pixels = repair_observed_paper_residue(
            roi_rgb, clean_z0, eff_alpha, coarse_roi, audit_substrate, z2_mask, text_domain,
            context_exclusion=inpaint_unknown_out,
            preserve_ink=ctx["excluded_ink"],
        )

        source_ink = coarse_roi > 0
        if ctx["closed_outlines"] is not None:
            source_ink |= ctx["closed_outlines"] & (eff_alpha > 0)
        if ctx["gradient"] is not None:
            source_ink &= z2_mask == 0
        style_ink = source_ink
        if (not enclosed) and text_probability is not None:
            cand_style_ink = (eff_alpha > 0.1) & (z2_mask == 0)
            if int(np.count_nonzero(cand_style_ink)) >= 16 and np.any(~cand_style_ink):
                style_ink = cand_style_ink
        source_dist = fast_edt(source_ink)
        source_radii = source_dist[source_ink]
        source_width = float(2 * np.median(source_radii)) if source_radii.size else 0.0
        source_modulation = float(np.median(np.abs(2 * source_radii - source_width)) / source_width) if source_radii.size else 0.0
        foreign_owners = stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] > orig_ink_roi
        typography_substrate = (stroke_owners[ry0 : ry0 + rh, rx0 : rx0 + rw] == 0) & (text_domain == 0) & (z2_mask == 0)
        if enclosed and bmask_sub is not None:
            cand_sub = typography_substrate & (bmask_sub > 0)
            if np.any(cand_sub & (~style_ink)):
                typography_substrate = cand_sub
        if not np.any(typography_substrate & (~style_ink)):
            relaxed = (~style_ink) & (~foreign_owners) & (z2_mask == 0)
            if enclosed and bmask_sub is not None and np.any(relaxed & (bmask_sub > 0)):
                typography_substrate = relaxed & (bmask_sub > 0)
            elif np.any(relaxed):
                typography_substrate = relaxed
            else:
                typography_substrate = ~style_ink
        style_spec, fusion_mode, exemplar, core_mask = _extract_stroke_style_and_core(
            roi_rgb=roi_rgb,
            stroke_alpha=style_ink.astype(np.float32),
            stroke_w=source_width,
            stroke_mod=source_modulation,
            orientation=reg["orientation"],
            bubble_kind=m["bubble_kind"],
            pigment_support=style_ink,
            substrate_support=typography_substrate,
            est_em=float(m["style"].source_font_size_px),
        )
        if m["_label_paper"] is not None and source_radii.size:
            core = source_ink & (source_dist >= np.quantile(source_radii, .75))
            style_spec.fg_color_rgba = np.rint(np.median(roi_rgb[core], axis=0)).astype(int).tolist() + [255]
            style_spec.blend_mode = "normal"
            style_spec.outline_width_px = style_spec.outer_outline_width_px = 0.0
        if on_screened_sign and source_radii.size:
            # The source glyph interrupts the screen, so the screen is
            # substrate pigment and must not modulate the replacement ink.
            core = source_ink & (source_dist >= np.quantile(source_radii, 0.75))
            pigment = np.rint(np.median(roi_rgb[core], axis=0)).astype(int).tolist()
            style_spec.fg_color_rgba = pigment + [255]
            style_spec.font_category = "gothic"
            style_spec.blend_mode = "normal"
            style_spec.outline_width_px = 0
            style_spec.outer_outline_width_px = 0
        if is_semi and ref_crop is None:
            fusion_mode = "alpha_blended"
            style_spec.blend_alpha = med_alpha
            style_spec.fg_color_rgba = unmix_fg + [255]
        elif np.any(z2_mask > 0):
            fusion_mode = "occluded_z2"
        elif rest_path == "fft_halftone_lattice" and fusion_mode == "clean_interior":
            fusion_mode = "halftone_backed"
        elif rest_path == "structure_tensor_line" and fusion_mode == "clean_interior":
            fusion_mode = "speedline_backed"

        shading_b64 = ""
        if fusion_mode == "diegetic_planar" and not on_screened_sign:
            _, shading_u8 = decompose_intrinsic_surface_shading(clean_z0)
            shading_b64 = encode_png_b64(shading_u8)

        if ctx["outline_style"] is not None:
            em, fill, rim, rim_width = ctx["outline_style"]
            font = load_font(style_spec.font_category, em, required_text="田")
            glyph = font.getbbox("田", anchor="ls")
            style_spec.source_font_size_px = em * font.size / max(1, glyph[2] - glyph[0])
            style_spec.fg_color_rgba = fill + [255]
            style_spec.outline_color_rgba = rim + [255]
            style_spec.outline_width_px = rim_width
            style_spec.outer_outline_width_px = 0
            style_spec.blend_mode = "normal"
        elif np.count_nonzero(core_mask) >= 12:
            style_spec.source_font_size_px = _measure_font_size_from_core(
                core_mask=core_mask,
                reg=reg,
                rx0=rx0,
                ry0=ry0,
                font_category=style_spec.font_category,
                source_text=reg["source_text"],
                fallback_fs=float(m["style"].source_font_size_px),
            )
        elif style_spec.font_category != "gothic" and reg["orientation"] == "horizontal" and reg.get("line_polygons"):
            style_spec.source_font_size_px = _estimate_node_font_size(
                reg, source_ink, tx, ty, tw, th, rx0, ry0, rw, rh, m["_src_fs_init"], style_spec.font_category
            )
        else:
            style_spec.source_font_size_px = float(m["style"].source_font_size_px)

        est_em_final = float(style_spec.source_font_size_px)
        if (
            style_spec.font_category == "mincho"
            and est_em_final > 4.0
            and float(style_spec.stroke_width_px) / est_em_final >= 0.125
            and np.count_nonzero(core_mask) >= 12
        ):
            if measure_stroke_v_over_h(core_mask) < 1.55:
                style_spec.font_category = "gothic"

        if est_em_final > 4.0 and float(style_spec.stroke_width_px) > 0.1:
            src_txt_w = reg.get("source_text") or ""
            needs_cjk_w = (reg["orientation"] == "vertical") or any(ord(c) >= 0x3000 for c in src_txt_w)
            style_spec.font_weight = int(
                solve_font_weight_for_stroke_width(
                    style_spec.font_category,
                    est_em_final,
                    float(style_spec.stroke_width_px),
                    needs_cjk=needs_cjk_w,
                )
            )

        b_min, b_max = estimate_char_budget_from_sdf(
            m["_sdf_roi"], reg["source_text"], source_font_size_px=style_spec.source_font_size_px, style=style_spec
        )

        reasons = list(m["uncertainty"].reasons)
        ocr_ent = float(m["uncertainty"].ocr_entropy)
        if occ_amb > 0.15 and "z2_foreground_interleaving" not in reasons:
            reasons.append("z2_foreground_interleaving")
        if rest_res > 0.18 and "complex_background_slit" not in reasons:
            reasons.append("complex_background_slit")
        if repaired_pixels and "observed_source_ink_automatically_repaired" not in reasons:
            reasons.append("observed_source_ink_automatically_repaired")
        screen_fit_failed = on_screened_sign and rest_path not in ("fft_halftone_lattice", "cross_edition_fusion")
        if screen_fit_failed:
            reasons.append("screened_sign_reconstruction_unverified")

        unc_score = float(np.clip(0.45 * ocr_ent + 0.30 * occ_amb + 0.25 * rest_res, 0.0, 1.0))
        needs_rev = bool(unc_score >= 0.38 or screen_fit_failed or "z2_foreground_interleaving" in reasons or "sparse_text_evidence" in reasons)

        recorded_alpha = np.clip(np.rint(eff_alpha * 255.0), 0, 255).astype(np.uint8)
        if ctx["excluded_ink"] is not None:
            recorded_alpha[ctx["excluded_ink"]] = 0
        lettering_domain = ""
        if reg.get("scanned_caption"):
            lettering_domain = encode_png_b64(bmask_sub * 255)
        elif reg.get("detached_ink_measured") and orig_ink_roi.any():
            lx, ly, lw, lh = cv2.boundingRect(orig_ink_roi.astype(np.uint8))
            measured_domain = np.zeros_like(orig_ink_roi, dtype=np.uint8)
            measured_domain[ly:ly+lh, lx:lx+lw] = 255
            outline_protection = reg.get("detached_outline_protection")
            if outline_protection is not None:
                measured_domain[ty-ry0:ty-ry0+th, tx-rx0:tx-rx0+tw][outline_protection] = 0
            lettering_domain = encode_png_b64(measured_domain)
        patches = PatchLayers(
            roi=[rx0, ry0, rw, rh],
            clean_z0_png_b64=encode_png_b64(clean_z0),
            stroke_alpha_png_b64=encode_png_b64(recorded_alpha),
            source_observed_ink_png_b64=encode_png_b64(source_ink.astype(np.uint8) * 255),
            source_domain_png_b64=encode_png_b64(text_domain.astype(np.uint8) * 255),
            lettering_domain_png_b64=lettering_domain,
            refined_stroke_png_b64=encode_png_b64(np.clip(np.rint(refined_stroke * 255), 0, 255).astype(np.uint8)),
            inpaint_unknown_png_b64=encode_png_b64(inpaint_unknown_out.astype(np.uint8) * 255),
            inferred_background_png_b64=encode_png_b64(inferred_background),
            boundary_opacity_png_b64=encode_png_b64(np.rint(boundary_opacity * 255).astype(np.uint8)),
            z2_occluder_mask_png_b64=encode_png_b64(z2_mask) if np.any(z2_mask > 0) else "",
            shading_map_png_b64=shading_b64,
            exemplar_patch_png_b64=encode_png_b64(exemplar),
            rendered_z1_png_b64="",
        )

        node_dict = {
            "id": m["id"],
            "reading_order": m["reading_order"],
            "panel_index": m.get("panel_index"),
            "track": m["track"],
            "bbox": m["bbox"],
            "polygon": m["polygon"],
            "bubble_polygon": m["bubble_polygon"],
            "tail_tip": m["tail_tip"],
            "tail_dir": m["tail_dir"],
            "spine_points": m["spine_points"],
            "source_lines": m["source_lines"],
            "source_review_lines": m["source_review_lines"],
            "source_review_readings": m.get("source_review_readings", []),
            "source_quadrilaterals": m["source_quadrilaterals"],
            "detector_quadrilaterals": m["detector_quadrilaterals"],
            "source_readings": m["source_readings"],
            "caption_group": m["caption_group"],
            "protected_caption_ordinal": m["protected_caption_ordinal"],
            "source_trailing_mark_count": m["source_trailing_mark_count"],
            "source_exclamation_count": m["source_exclamation_count"],
            "bubble_kind": m["bubble_kind"],
            "fusion_mode": fusion_mode,
            "restoration_path": rest_path,
            "speaker_cluster_id": m.get("speaker_cluster_id", ""),
            "speaker_appearance_b64": m.get("speaker_appearance_b64", ""),
            "source_text": m["source_text"],
            "recognition_pending": m["recognition_pending"],
            "ruby_pairs": m["ruby_pairs"],
            "char_budget_min": b_min,
            "char_budget_max": b_max,
            "style": style_spec,
            "patches": patches,
            "uncertainty": UncertaintySpec(
                score=unc_score,
                ocr_entropy=ocr_ent,
                occlusion_ambiguity=occ_amb,
                restoration_residual=rest_res,
                source_ink_uncovered_ratio=uncovered_ink,
                source_ink_residual_ratio=residual_ink,
                automatic_repair_pixels=repaired_pixels,
                reasons=reasons,
                needs_review=needs_rev,
            ),
        }
        return node_dict, (clean_z0, recorded_alpha, z2_mask)

    if len(kept_meta) <= 1:
        phase2_contexts = [_phase2a_prepare(m) for m in kept_meta]
    else:
        phase2_contexts = list(_NODE_POOL.map(_phase2a_prepare, kept_meta))

    pending_indices = [idx for idx, ctx in enumerate(phase2_contexts) if ctx["needs_lama"]]
    if pending_indices:
        page_lama_mask = stroke_owners > 0
        page_z2_mask = np.zeros((H, W), dtype=bool)
        lama_target_mask = np.zeros((H, W), dtype=bool)
        for ctx in phase2_contexts:
            rx0, ry0, rw, rh = ctx["roi"]
            if ctx["z2_mask"] is not None:
                page_z2_mask[ry0 : ry0 + rh, rx0 : rx0 + rw] |= ctx["z2_mask"] > 0
            u_node = ctx["inpaint_unknown"]
            if u_node is not None:
                u_clean = u_node.copy()
                if ctx["z2_mask"] is not None:
                    u_clean &= ctx["z2_mask"] == 0
                if ctx["enclosed"] and ctx["bmask_sub"] is not None and np.any(ctx["bmask_sub"] > 0):
                    u_clean &= ctx["bmask_sub"] > 0
                page_lama_mask[ry0 : ry0 + rh, rx0 : rx0 + rw] |= u_clean
            if ctx["needs_lama"]:
                lama_target_mask[ry0 : ry0 + rh, rx0 : rx0 + rw] = True
        page_lama_mask &= ~page_z2_mask
        lama_full = learned_clean_plate_full_context(
            raw_rgb, page_lama_mask, active_mask=lama_target_mask
        )
        pending_ctxs = [phase2_contexts[idx] for idx in pending_indices]
        if len(pending_ctxs) <= 1:
            pending_done = [_phase2c_finish(ctx, lama_full) for ctx in pending_ctxs]
        else:
            pending_done = list(_NODE_POOL.map(lambda c: _phase2c_finish(c, lama_full), pending_ctxs))
        for idx, done in zip(pending_indices, pending_done):
            phase2_contexts[idx]["finished"] = done

    finished = [ctx["finished"] for ctx in phase2_contexts]

    ordered_meta = [item for item, _ in finished]
    raw_layers = [layers for _, layers in finished]
    harmonize_page_typography(ordered_meta)

    clean_canvas = raw_rgb.copy()
    touched_global = np.zeros((H, W), dtype=bool)
    nodes: list[TextNode] = []
    halftone_cnt = 0
    fusion_cnt = 0
    review_cnt = 0

    for item, (c_z0, s_a, z2_m) in zip(ordered_meta, raw_layers):
        node = TextNode(**item)
        nodes.append(node)
        if node.restoration_path == "fft_halftone_lattice":
            halftone_cnt += 1
        if node.fusion_mode in ("alpha_blended", "occluded_z2", "diegetic_planar", "exemplar_stroke"):
            fusion_cnt += 1
        if node.uncertainty.needs_review:
            review_cnt += 1

        rx0, ry0, rw, rh = node.patches.roi
        erased = s_a > 0
        if z2_m is not None and np.any(z2_m > 0):
            erased = erased & (~(z2_m > 0))
        sub_canvas = clean_canvas[ry0 : ry0 + rh, rx0 : rx0 + rw]
        sub_canvas[erased] = c_z0[erased]
        touched_global[ry0 : ry0 + rh, rx0 : rx0 + rw] |= erased

    unmasked = ~touched_global
    bit_exact = (
        float(np.mean(np.all(clean_canvas[unmasked] == raw_rgb[unmasked], axis=-1)))
        if np.any(unmasked)
        else 1.0
    )

    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    dom = PageDOM(
        schema_version=1,
        width=W,
        height=H,
        format_profile=profile,
        is_color=is_color,
        paper_tint_rgb=paper_tint,
        seam_slices=seam_slices,
        is_spread=is_spread,
        gutter_x=gutter_x,
        nodes=nodes,
        metrics=PageMetrics(
            bit_exact_unmasked_ratio=bit_exact,
            unmasked_linf=int(np.max(np.abs(clean_canvas[unmasked].astype(np.int16) - raw_rgb[unmasked].astype(np.int16)), initial=0)),
            protected_pixels=int(np.count_nonzero(unmasked)),
            total_nodes=len(nodes),
            halftone_restored_nodes=halftone_cnt,
            deep_fusion_nodes=fusion_cnt,
            needs_review_nodes=review_cnt,
            analyze_ms=elapsed_ms,
        ),
    )
    if state.get("raw_alpha") is not None:
        clean_canvas = np.dstack((clean_canvas, state["raw_alpha"]))
    return AnalyzeResponse(dom=dom, clean_preview_png_b64=encode_png_b64(clean_canvas))


class LayoutTokenExpiredError(Exception):
    """Raised when a layout_token is missing/evicted and no raw image was provided."""


def detect_page_layout(
    req: AnalyzeRequest, pre_detected_regions: list[dict] | None = None
) -> DetectLayoutResponse:
    layout_dom, cached_state = _compute_layout_state(req, pre_detected_regions=pre_detected_regions)
    token = uuid.uuid4().hex
    layout_cache.put(token, cached_state)
    return DetectLayoutResponse(dom=layout_dom, layout_token=token)


def restore_page_from_layout(req: RestoreRequest) -> AnalyzeResponse:
    state = layout_cache.get(req.layout_token)
    if state is None:
        if not req.image_png_b64:
            raise LayoutTokenExpiredError("layout_token expired or missing and image_png_b64 is empty")
        analyze_req = AnalyzeRequest(
            image_png_b64=req.image_png_b64,
            reference_edition_png_b64=req.reference_edition_png_b64 or None,
            format_profile=req.format_profile,
            recognize_text=req.recognize_text,
            seam_slices=req.seam_slices,
            is_spread=req.is_spread,
            gutter_x=req.gutter_x,
        )
        _, state = _compute_layout_state(analyze_req)
    return _restore_from_state(
        state,
        reference_edition_png_b64=req.reference_edition_png_b64 or None,
        exclude_node_ids=req.exclude_node_ids,
    )


def analyze_and_restore_page(
    req: AnalyzeRequest, pre_detected_regions: list[dict] | None = None
) -> AnalyzeResponse:
    _, state = _compute_layout_state(req, pre_detected_regions=pre_detected_regions)
    return _restore_from_state(state, reference_edition_png_b64=req.reference_edition_png_b64)


def _cluster_by_rgb_distance(
    styles: list,
    attr: str,
    max_dist: float,
) -> list[list]:
    """Partition styles having non-None RGB attr into compact clusters (dist <= max_dist to medoid)."""
    with_rgb = [
        (st, np.array(getattr(st, attr)[:3], dtype=np.float32))
        for st in styles
        if getattr(st, attr, None) is not None and len(getattr(st, attr)) >= 3
    ]
    unassigned = list(range(len(with_rgb)))
    clusters: list[list] = []
    while unassigned:
        # Pick medoid with largest neighborhood inside max_dist for deterministic stability.
        best_idx = unassigned[0]
        best_nbrs: list[int] = [best_idx]
        for i in unassigned:
            ci = with_rgb[i][1]
            nbrs = [j for j in unassigned if float(np.linalg.norm(with_rgb[j][1] - ci)) <= max_dist]
            if len(nbrs) > len(best_nbrs):
                best_idx = i
                best_nbrs = nbrs
        clusters.append([with_rgb[j][0] for j in best_nbrs])
        nbr_set = set(best_nbrs)
        unassigned = [j for j in unassigned if j not in nbr_set]
    return clusters


def _unify_style_rgb(styles: list, attr: str) -> None:
    rgbs = np.array([getattr(st, attr)[:4] for st in styles], dtype=np.float32)
    med = [int(round(v)) for v in np.median(rgbs, axis=0)]
    for st in styles:
        orig = getattr(st, attr)
        alpha = int(orig[3]) if len(orig) >= 4 else (med[3] if len(med) >= 4 else 255)
        setattr(st, attr, [med[0], med[1], med[2], alpha])


def _styles_weight_compatible(a: StyleSpec, b: StyleSpec) -> bool:
    """Return True iff two styles belong to the same typographic stroke-weight tier."""
    fw_a = int(getattr(a, "font_weight", 0) or 0)
    fw_b = int(getattr(b, "font_weight", 0) or 0)
    if fw_a > 0 and fw_b > 0:
        if abs(fw_a - fw_b) >= 150:
            return False
    else:
        if (float(getattr(a, "weight_scale", 1.0) or 1.0) >= 1.10) != (
            float(getattr(b, "weight_scale", 1.0) or 1.0) >= 1.10
        ):
            return False
    sw_a = float(getattr(a, "stroke_width_px", 0.0) or 0.0)
    sw_b = float(getattr(b, "stroke_width_px", 0.0) or 0.0)
    s_a = float(getattr(a, "source_font_size_px", 0.0) or 0.0)
    s_b = float(getattr(b, "source_font_size_px", 0.0) or 0.0)
    if sw_a > 0.1 and sw_b > 0.1 and s_a > 4.0 and s_b > 4.0 and abs(sw_a - sw_b) > 0.5:
        rho_a = sw_a / s_a
        rho_b = sw_b / s_b
        if min(rho_a, rho_b) / max(rho_a, rho_b) < 0.78:
            return False
    return True


def _partition_by_weight(styles: list[StyleSpec]) -> list[list[StyleSpec]]:
    n = len(styles)
    if n < 2:
        return [styles] if styles else []
    visited = [False] * n
    groups: list[list[StyleSpec]] = []
    for i in range(n):
        if visited[i]:
            continue
        comp = [i]
        visited[i] = True
        queue = [i]
        while queue:
            u = queue.pop()
            for v in range(n):
                if not visited[v] and _styles_weight_compatible(styles[u], styles[v]):
                    visited[v] = True
                    comp.append(v)
                    queue.append(v)
        groups.append([styles[idx] for idx in comp])
    return groups


def _cluster_floating_siblings(items: list[StyleSpec]) -> list[list[StyleSpec]]:
    """Cluster visually matching borderless floating dialogue peers without hardcoding text."""
    n = len(items)
    if n < 2:
        return []
    visited = [False] * n
    clusters: list[list[StyleSpec]] = []
    for i in range(n):
        if visited[i]:
            continue
        comp = [i]
        visited[i] = True
        queue = [i]
        while queue:
            u = queue.pop()
            su = items[u]
            ou = getattr(su, "orientation", "vertical")
            fu = float(getattr(su, "source_font_size_px", 0.0) or 0.0)
            cu = np.array((su.fg_color_rgba or [0, 0, 0])[:3], dtype=np.float32)
            for v in range(n):
                if visited[v]:
                    continue
                sv = items[v]
                if getattr(sv, "orientation", "vertical") != ou:
                    continue
                if not _styles_weight_compatible(su, sv):
                    continue
                fv = float(getattr(sv, "source_font_size_px", 0.0) or 0.0)
                if fu > 4.0 and fv > 4.0:
                    ratio = min(fu, fv) / max(fu, fv)
                    if ratio < 0.65:
                        continue
                elif (fu > 4.0) != (fv > 4.0):
                    continue
                cv = np.array((sv.fg_color_rgba or [0, 0, 0])[:3], dtype=np.float32)
                if float(np.linalg.norm(cu - cv)) <= 26.0:
                    visited[v] = True
                    comp.append(v)
                    queue.append(v)
        if len(comp) >= 2:
            clusters.append([items[idx] for idx in comp])
    return clusters


def _harmonize_style_list(entries: list[tuple[str, StyleSpec]]) -> None:
    """
    Page-level typographic coherence across peer nodes:
      1) Unify font_category, dark/close fill pigment, and outline consistency by semantic role
         and stroke-weight tier (dialogue oval / narration / floating borderless siblings).
      2) Pull in-range peer source_font_size_px toward cluster median while preserving distinct
         weight tiers (bold shouts vs regular dialogue) and bimodal physical size clusters.
    """
    enclosed_groups: dict[str, list[StyleSpec]] = {}
    floating_pool: list[StyleSpec] = []
    for bk, st in entries:
        orient = str(getattr(st, "orientation", "vertical") or "vertical")
        if bk == "speech_oval":
            enclosed_groups.setdefault(f"dialogue_oval:{orient}", []).append(st)
        elif bk == "narration_box":
            enclosed_groups.setdefault(f"narration:{orient}", []).append(st)
        elif bk == "floating_sfx" and float(getattr(st, "tremor_amplitude", 0.0) or 0.0) <= 0.05:
            sw_i = float(getattr(st, "stroke_width_px", 0.0) or 0.0)
            s0_i = float(getattr(st, "source_font_size_px", 0.0) or 0.0)
            not_giant_sfx = (sw_i / s0_i < 0.22) if s0_i > 4.0 else (sw_i < 4.5)
            if not_giant_sfx:
                floating_pool.append(st)

    for raw_grp in enclosed_groups.values():
        if len(raw_grp) < 2:
            continue
        for grp in _partition_by_weight(raw_grp):
            if len(grp) < 2:
                continue
            cat_counts = Counter(st.font_category for st in grp)
            consensus_cat = cat_counts.most_common(1)[0][0]
            for st in grp:
                st.font_category = consensus_cat

            weighted_items = [st for st in grp if float(st.source_font_size_px) > 4.0]
            if len(weighted_items) >= 2:
                scales_arr = np.array([float(st.source_font_size_px) for st in weighted_items], dtype=np.float64)
                scale_subgroups: list[list[StyleSpec]] = [weighted_items]
                if scales_arr.size >= 6:
                    is_bimodal, means_s, labels_s = _fit_1d_gmm_bic(np.log(scales_arr))
                    if is_bimodal and float(np.exp(means_s[1] - means_s[0])) >= 1.35:
                        g0 = [st for st, lb in zip(weighted_items, labels_s) if lb == 0]
                        g1 = [st for st, lb in zip(weighted_items, labels_s) if lb == 1]
                        scale_subgroups = [g for g in (g0, g1) if len(g) >= 2]
                for sub_items in scale_subgroups:
                    med_s = float(np.median([float(st.source_font_size_px) for st in sub_items]))
                    sw_vals = [float(st.stroke_width_px) for st in sub_items if float(st.stroke_width_px) > 0.1]
                    med_sw = float(np.median(sw_vals)) if sw_vals else 0.0
                    for st in sub_items:
                        s_i = float(st.source_font_size_px)
                        sw_i = float(st.stroke_width_px)
                        tight_peer = 0.75 * med_s <= s_i <= 1.35 * med_s
                        same_stroke_outlier = (
                            0.55 * med_s <= s_i <= 1.85 * med_s
                            and med_sw > 0.1
                            and 0.75 * med_sw <= sw_i <= 1.35 * med_sw
                        )
                        if tight_peer or same_stroke_outlier:
                            st.source_font_size_px = 0.25 * s_i + 0.75 * med_s

            fw_vals = [int(getattr(st, "font_weight", 0) or 0) for st in grp if int(getattr(st, "font_weight", 0) or 0) > 0]
            if len(fw_vals) >= 2:
                med_fw = int(np.clip(round(float(np.median(fw_vals)) / 20.0) * 20, 200, 900))
                for st in grp:
                    if int(getattr(st, "font_weight", 0) or 0) > 0:
                        st.font_weight = med_fw

            for col_cluster in _cluster_by_rgb_distance(grp, "fg_color_rgba", 28.0):
                if len(col_cluster) >= 2:
                    _unify_style_rgb(col_cluster, "fg_color_rgba")

            zero_outlines = sum(1 for st in grp if float(getattr(st, "outline_width_px", 0.0) or 0.0) <= 0.05)
            outlined = [st for st in grp if float(getattr(st, "outline_width_px", 0.0) or 0.0) >= 0.8]
            if zero_outlines * 2 > len(grp):
                for st in grp:
                    if 0.0 < float(getattr(st, "outline_width_px", 0.0) or 0.0) <= 1.5:
                        st.outline_width_px = 0.0
                        st.outline_color_rgba = [255, 255, 255, 255]
            elif len(outlined) * 2 > len(grp):
                for oc_cluster in _cluster_by_rgb_distance(outlined, "outline_color_rgba", 32.0):
                    if len(oc_cluster) >= 2:
                        _unify_style_rgb(oc_cluster, "outline_color_rgba")
                        med_ow = float(np.median([float(st.outline_width_px) for st in oc_cluster]))
                        for st in oc_cluster:
                            st.outline_width_px = med_ow

    for sibling_grp in _cluster_floating_siblings(floating_pool):
        cat_counts = Counter(st.font_category for st in sibling_grp)
        consensus_cat = cat_counts.most_common(1)[0][0]
        for st in sibling_grp:
            st.font_category = consensus_cat

        scales = [float(st.source_font_size_px) for st in sibling_grp if float(st.source_font_size_px) > 4.0]
        if len(scales) >= 2:
            med_s = float(np.median(scales))
            for st in sibling_grp:
                if float(st.source_font_size_px) > 4.0:
                    st.source_font_size_px = med_s

        fw_sibs = [int(getattr(st, "font_weight", 0) or 0) for st in sibling_grp if int(getattr(st, "font_weight", 0) or 0) > 0]
        if len(fw_sibs) >= 2:
            med_fw_s = int(np.clip(round(float(np.median(fw_sibs)) / 20.0) * 20, 200, 900))
            for st in sibling_grp:
                if int(getattr(st, "font_weight", 0) or 0) > 0:
                    st.font_weight = med_fw_s

        _unify_style_rgb(sibling_grp, "fg_color_rgba")

        outlined_sibs = [st for st in sibling_grp if float(getattr(st, "outline_width_px", 0.0) or 0.0) >= 0.8]
        if outlined_sibs:
            med_ow = float(np.median([float(st.outline_width_px) for st in outlined_sibs]))
            ref_with_col = [st for st in outlined_sibs if getattr(st, "outline_color_rgba", None) is not None]
            med_oc = None
            if ref_with_col:
                oc_arr = np.array([st.outline_color_rgba[:4] for st in ref_with_col], dtype=np.float32)
                med_oc = [int(round(v)) for v in np.median(oc_arr, axis=0)]
            for st in sibling_grp:
                st.outline_width_px = med_ow
                if med_oc is not None:
                    st.outline_color_rgba = list(med_oc)
            outer_sibs = [st for st in sibling_grp if float(getattr(st, "outer_outline_width_px", 0.0) or 0.0) >= 0.75]
            if outer_sibs:
                med_ow2 = float(np.median([float(st.outer_outline_width_px) for st in outer_sibs]))
                o_arr = np.array([st.outer_outline_color_rgba[:4] for st in outer_sibs], dtype=np.float32)
                med_oc2 = [int(round(v)) for v in np.median(o_arr, axis=0)]
                for st in sibling_grp:
                    st.outer_outline_width_px = med_ow2
                    st.outer_outline_color_rgba = list(med_oc2)


def harmonize_page_typography(ordered_meta: list[dict]) -> None:
    entries = [
        (str(item.get("bubble_kind", "") or ""), item["style"])
        for item in ordered_meta
        if item.get("style") is not None
    ]
    _harmonize_style_list(entries)


def harmonize_dom_nodes_typography(nodes: list) -> None:
    entries = [
        (str(getattr(node, "bubble_kind", "") or ""), node.style)
        for node in nodes
        if getattr(node, "style", None) is not None
        and not (node.style.manual_style or node.style.manual_ink or node.style.manual_outline or node.style.font_id)
    ]
    _harmonize_style_list(entries)


def _render_fingerprint(node: TextNode, rtl: bool | None = None) -> str:
    payload = node.model_dump_json(exclude={
        "layout": True, "uncertainty": True,
        "patches": {"rendered_z1_png_b64", "render_fingerprint", "render_applied"},
    })
    return hashlib.sha256(_RENDER_IMPLEMENTATION + str(rtl).encode() + payload.encode()).hexdigest()


def _gradient_lettering_tracks(lines: list[list[int]], ink: np.ndarray, foreground: np.ndarray, pad: int) -> list[list[int]]:
    _, ink_cols = np.nonzero(ink)
    if not ink_cols.size or not foreground.any():
        return []
    image_h, _ = ink.shape
    left_edge, right_edge = int(ink_cols.min()) + pad, int(ink_cols.max()) + 1 - pad
    merged: list[tuple[int, int, int, int]] = []
    for x, y, w, h in sorted(lines, key=lambda box: box[1]):
        top, bottom = max(y, 0), min(y + h, image_h)
        left, right = max(x, left_edge), min(x + w, right_edge)
        if bottom <= top or right <= left:
            continue
        if merged:
            a, b, c, d = merged[-1]
            if min(bottom, d) - max(top, b) > min(bottom - top, d - b) / 2:
                merged[-1] = (min(a, left), min(b, top), max(c, right), max(d, bottom))
                continue
        merged.append((left, top, right, bottom))

    clear = distance_transform_edt(~foreground) > pad
    tracks = []
    for left, top, right, bottom in merged:
        pivot = (bottom - top) // 2
        rows = clear[top:bottom, left:right]
        best_area, best_track = 0, None
        # Grow around the measured row center. This keeps a full-width upper
        # line usable when only its bottom edge touches the foreground outline.
        changes = np.flatnonzero(np.any(rows[1:] != rows[:-1], axis=1))
        starts_to_test = np.r_[0, changes[changes < pivot] + 1]
        ends_to_test = np.r_[changes[changes >= pivot], len(rows) - 1]
        for first in starts_to_test:
            shared = rows[first:pivot + 1].all(axis=0)
            for last in ends_to_test:
                shared &= rows[last]
                if not shared.any():
                    break
                starts, ends = np.flatnonzero(np.diff(np.r_[False, shared, False])).reshape(-1, 2).T
                longest = int(np.argmax(ends - starts))
                width = int(ends[longest] - starts[longest])
                height = last - first + 1
                area = width * height
                if width >= height and area > best_area:
                    best_area = area
                    best_track = [left + int(starts[longest]), top + int(first), width, int(height)]
        if best_track is not None:
            tracks.append(best_track)
    return tracks


def _source_dialogue_weight(node, raw, clean, alpha):
    """Use observed coverage for auto weight on previously uncalibrated dialogue."""
    style = node.style
    if (style.font_id or style.manual_style or style.font_weight or style.weight_scale != 1.0 or not node.bubble_polygon or not node.source_lines
            or style.outline_width_px > 0 or style.source_font_size_px <= 0
            or node.bubble_kind not in ("speech_oval", "thought_cloud", "shout_spiky", "narration_box")):
        return
    fg = np.asarray(style.fg_color_rgba[:3], np.float32)
    mask = alpha > 0
    if not mask.any():
        return
    # Project each observed stroke onto its own foreground/background axis.
    # A thick inpaint collar around a faint glyph is not a thick black stroke.
    axis = fg - clean[mask].astype(np.float32)
    contrast = np.sum(axis * axis, axis=1)
    pigment = raw[mask].astype(np.float32) - clean[mask]
    opacity = np.zeros_like(alpha)
    opacity[mask] = np.clip(np.sum(pigment * axis, axis=1) / np.maximum(1, contrast), 0, 1)
    width = compute_coarea_stroke_width(opacity)
    if width > 0:
        style.stroke_width_px = width
        style.font_weight = solve_font_weight_for_stroke_width(
            style.font_category, style.source_font_size_px, width,
            needs_cjk=any(ord(c) >= 0x3000 for c in (node.target_text or node.source_text)),
        )


def _render_node_ink(node: TextNode, clean_z0: np.ndarray, stroke_alpha: np.ndarray, rtl: bool | None = None) -> np.ndarray:
    if node.patches.rendered_z1_png_b64 and node.patches.render_fingerprint == _render_fingerprint(node, rtl):
        return decode_image_b64(node.patches.rendered_z1_png_b64, mode="RGBA")
    rx0,ry0,rw,rh = node.patches.roi
    exemplar = (
        decode_image_b64(node.patches.exemplar_patch_png_b64, mode="RGB")
        if node.patches.exemplar_patch_png_b64
        else np.zeros((16, 16, 3), dtype=np.uint8)
    )

    text_to_render = node.target_text if node.target_text.strip() else node.source_text
    rubies_to_render = node.target_ruby_pairs if node.target_text.strip() else node.ruby_pairs

    bx, by, bw_n, bh_n = node.bbox
    moved = node.source_bbox is not None and node.bbox != node.source_bbox
    bubble_polygon = [] if moved else node.bubble_polygon
    sdf_poly = bubble_polygon or [
        [float(bx), float(by)],
        [float(bx + bw_n), float(by)],
        [float(bx + bw_n), float(by + bh_n)],
        [float(bx), float(by + bh_n)],
    ]

    # For planar perspective signs, typeset in canonical upright space before perspective homography warp!
    enclosed = moved or bool(bubble_polygon and node.bubble_kind not in ("floating_sfx", "diegetic_surface"))
    if node.fusion_mode == "diegetic_planar" and len(bubble_polygon) == 4:
        flat_sdf = np.ones((rh, rw), dtype=np.float32)
        padded = np.pad(flat_sdf, ((1, 1), (1, 1)), mode="constant", constant_values=0)
        sdf_field = cv2.distanceTransform(padded.astype(np.uint8), cv2.DIST_L2, 5)[1:-1, 1:-1]
        pole_xy = (rw * 0.5, rh * 0.5)
    else:
        sdf_field, pole_xy = build_interior_sdf((rh, rw), (rx0, ry0), sdf_poly)
        if not bubble_polygon:
            pole_xy = (
                float(bx - rx0 + 0.5 * bw_n),
                float(by - ry0 + 0.5 * bh_n),
            )

    lines = [[x - rx0, y - ry0, w, h] for x, y, w, h in node.source_lines] if not moved else []
    quads = [] if moved else [[[x - rx0, y - ry0] for x, y in quad] for quad in node.source_quadrilaterals]
    if not enclosed and node.style.orientation == "vertical" and node.source_review_lines and len(node.source_review_lines) == len(lines):
        for i, (x, y, w, h) in enumerate(node.source_review_lines):
            if node.source_review_lines[i] != node.source_lines[i]:
                left, top = x - rx0, y - ry0
                right, bottom = left + w, top + h
                lines[i] = [left, top, w, h]
                if i < len(quads):
                    quads[i] = [[left, bottom], [left, top], [right, top], [right, bottom]]
    layout_style = node.style
    has_gradient_tracks = False
    if node.restoration_path == "light_lettering_gradient" and lines and node.patches.z2_occluder_mask_png_b64:
        foreground = decode_image_b64(node.patches.z2_occluder_mask_png_b64, mode="L") > 0
        safe_lines = _gradient_lettering_tracks(lines, stroke_alpha > 0, foreground, int(np.ceil(max(1, node.style.stroke_width_px))))
        if safe_lines:
            has_gradient_tracks = True
            lines, quads = safe_lines, []
            if not node.style.manual_outline:
                dark_art = clean_z0[foreground]
                dark_art = dark_art[dark_art.max(axis=1) <= np.quantile(dark_art.max(axis=1), .25)]
                rim = np.rint(np.median(dark_art, axis=0)).astype(int).tolist()
                layout_style = node.style.model_copy(update={
                    "outline_color_rgba": rim + [255],
                    "outline_width_px": max(node.style.outline_width_px, node.style.stroke_width_px / 2),
                    "outer_outline_width_px": 0.0,
                })

    lettering_domain = None
    if node.patches.lettering_domain_png_b64 and not moved:
        from .paper_lettering import balanced_caption_ribbons, scanned_caption_ribbons

        lettering_domain = decode_image_b64(node.patches.lettering_domain_png_b64, mode="L") > 0
        if node.style.orientation == "horizontal":
            lines = scanned_caption_ribbons(stroke_alpha > 0, lettering_domain)
        else:
            lines = [list(cv2.boundingRect(lettering_domain.astype(np.uint8)))]
            # The restored raster includes intact artwork in this rectangle.
            # Its dark mode is separate from the light lettering surface.
            known = lettering_domain & (stroke_alpha == 0)
            lightness = cv2.cvtColor(clean_z0, cv2.COLOR_RGB2GRAY)
            if known.any():
                cut, _ = otsu_threshold_and_eta(lightness[known])
                dark = known & (lightness <= np.ceil(cut))
                light = known & ~dark
                if dark.any() and light.any():
                    separation = np.quantile(lightness[light], .25) - np.quantile(lightness[dark], .75)
                    noise = max(estimate_noise_sigma(lightness), 1 / np.sqrt(12))
                    if separation > noise * np.sqrt(2 * np.log(np.count_nonzero(known))):
                        lettering_domain &= ~dark
        quads = []
        sdf_field = cv2.distanceTransform(lettering_domain.astype(np.uint8), cv2.DIST_L2, 5)
        y, x = np.unravel_index(np.argmax(sdf_field), sdf_field.shape)
        pole_xy = (float(x), float(y))
    fit_style = layout_style
    fit_domain = lettering_domain
    if enclosed and lettering_domain is None and node.fusion_mode != "diegetic_planar":
        fit_domain = sdf_field > 0
    target_segments = node.target_segments if node.target_text.strip() else []
    while True:
        layout, glyph_alpha = solve_sdf_knuth_plass_layout(
            target_text=text_to_render,
            target_segments=target_segments,
            ruby_pairs=rubies_to_render,
            sdf=sdf_field,
            pole_xy=pole_xy,
            style=fit_style,
            enclosed_bubble=enclosed,
            source_lines=lines,
            source_quadrilaterals=quads,
            reading_rtl=rtl,
            split_dialogue=node.bubble_kind in ("speech_oval", "thought_cloud", "shout_spiky"),
        )
        if fit_domain is None or not np.any((glyph_alpha > 0) & ~fit_domain):
            break
        font_cap = int(np.ceil(layout.font_size)) - 1
        if font_cap < 1 or (fit_style is not layout_style and font_cap >= fit_style.source_font_size_px):
            raise ValueError(f"Complete text {node.id} did not fit inside its measured boundary")
        fit_style = layout_style.model_copy(update={"source_font_size_px": float(font_cap), "size_override_px": 0.0})
    if lettering_domain is not None and lines and node.style.orientation == "horizontal":
        # A narrow original row can force a tiny font. Also fit against the
        # whole paper band and keep the larger layout if all ink fits.
        candidates = [[]]
        if len(lines) == 2:
            balanced = balanced_caption_ribbons(lettering_domain, lines)
            if balanced:
                candidates.append(balanced)
        for tracks in candidates:
            try:
                alternate, alternate_ink = solve_sdf_knuth_plass_layout(
                    target_text=text_to_render, target_segments=target_segments, ruby_pairs=rubies_to_render,
                    sdf=sdf_field, pole_xy=pole_xy, style=layout_style, enclosed_bubble=False,
                    source_lines=tracks,
                )
            except ValueError:
                continue
            if alternate.font_size > layout.font_size and not np.any((alternate_ink > 0) & ~lettering_domain):
                layout, glyph_alpha = alternate, alternate_ink

    z0_gray = cv2.cvtColor(clean_z0, cv2.COLOR_RGB2GRAY).astype(np.float32)
    sig_z0 = estimate_noise_sigma(z0_gray)
    ink_surface = z0_gray[glyph_alpha > 0.5]
    over_artwork = False
    if node.bubble_kind == "floating_sfx" and ink_surface.size:
        q1, q3 = np.quantile(ink_surface, [0.25, 0.75])
        # Margins can contain complex art while the glyph itself is on paper.
        # Compare its substrate IQR to the noise-only prediction interval.
        over_artwork = q3 - q1 > 2 * ndtri(0.995) * max(sig_z0, 1 / np.sqrt(12))
    comp_alpha, updated_style = conserve_optical_ink_mass(
        glyph_alpha, layout_style, over_artwork=over_artwork
    )
    node.style = updated_style
    layout.ink_density_rendered = float(np.sum(comp_alpha)) / max(float(rh * rw), 1.0)
    node.layout = layout

    render_style = node.style
    if (
        (not enclosed)
        and not render_style.manual_outline
        and node.fusion_mode not in ("diegetic_planar", "alpha_blended")
        and float(render_style.outline_width_px) < 0.25
        and np.any(comp_alpha > 0.35)
    ):
        fg_rgb = np.array(render_style.fg_color_rgba[:3], dtype=np.float32)
        visible_glyph = comp_alpha > 0.35
        bg_under = clean_z0[visible_glyph].astype(np.float32)
        dists = np.linalg.norm(bg_under - fg_rgb[None, :], axis=1)
        if dists.size > 0 and float(np.percentile(dists, 15)) < 32.0:
            high_contrast = bg_under[dists >= np.quantile(dists, 0.75)]
            contrasting = np.median(high_contrast, axis=0)
            if float(np.linalg.norm(contrasting - fg_rgb)) >= 45.0:
                radii = distance_transform_edt(visible_glyph)[visible_glyph]
                render_width = float(np.median(radii))
                source_scale = float(render_style.source_font_size_px)
                if source_scale > 0 and layout.font_size > 0:
                    render_width *= source_scale / layout.font_size
                render_style = render_style.model_copy(deep=True)
                render_style.outline_width_px = render_width
                render_style.outline_color_rgba = np.rint(contrasting).astype(int).tolist() + [255]
                node.style = render_style

    # Source outline width is a font-space measurement. Scale the actual shader
    # by the chosen font size just as the layout's clearance calculation does.
    # Keep source style in the DOM so cached/edited renders do not scale twice.
    if render_style.source_font_size_px > 0:
        fs_ratio = layout.font_size / render_style.source_font_size_px
        render_style = render_style.model_copy(update={
            "outline_width_px": render_style.outline_width_px * fs_ratio,
            "outer_outline_width_px": float(getattr(render_style, "outer_outline_width_px", 0.0) or 0.0) * fs_ratio,
        })
    if has_gradient_tracks and not render_style.manual_outline and np.any(comp_alpha > 0.5):
        core = comp_alpha > 0.5
        rim_radius = float(np.median(distance_transform_edt(core)[core]))
        render_style = render_style.model_copy(update={"outline_width_px": max(rim_radius, render_style.outline_width_px)})
    z1_rgba = apply_exemplar_stroke_shader(
        glyph_alpha=comp_alpha,
        exemplar_patch=exemplar if node.fusion_mode == "exemplar_stroke" else None,
        style=render_style,
    )
    # Apply 3D planar Homography or curved SFX spine TPS warp when physically grounded in scene
    if lettering_domain is not None:
        z1_rgba[~lettering_domain] = 0
    elif node.fusion_mode == "diegetic_planar" and len(bubble_polygon) == 4:
        quad_loc = np.array([[p[0] - rx0, p[1] - ry0] for p in bubble_polygon], dtype=np.float32)
        H_mat = compute_diegetic_homography(z1_rgba.shape[:2], quad_loc)
        node.homography_3x3 = [[float(v) for v in row] for row in H_mat.tolist()]
        z1_rgba = warp_diegetic_layer_perspective_or_spine(
            z1_rgba, (rh, rw), quad_local=quad_loc, vertical=(node.style.orientation == "vertical")
        )
    elif enclosed:
        z1_rgba[sdf_field <= 0] = 0
    elif (
        node.bubble_kind == "floating_sfx"
        and not moved
        and not node.source_quadrilaterals
        and 1 <= len(layout.lines) <= 3
        and len(node.spine_points) >= 4
    ):
        spine_loc = np.array([[p[0] - rx0, p[1] - ry0] for p in node.spine_points], dtype=np.float64)
        chord_vec = spine_loc[-1] - spine_loc[0]
        chord_len = float(np.hypot(chord_vec[0], chord_vec[1]))
        min_warp_len = max(44.0, 2.2 * max(float(node.style.source_font_size_px), float(layout.font_size)))
        if chord_len >= min_warp_len:
            # Measure perpendicular sagitta from straight axis; only warp genuinely curved/tilted single SFX strips
            unit_c = chord_vec / chord_len
            rel = spine_loc - spine_loc[0]
            perp = np.abs(rel[:, 0] * (-unit_c[1]) + rel[:, 1] * unit_c[0])
            axis_tilt = min(abs(unit_c[0]), abs(unit_c[1]))
            if axis_tilt >= 0.22 or (
                float(np.max(perp)) >= max(6.0, 0.12 * chord_len)
                and float(node.style.stroke_width_px) >= 3.2
            ):
                z1_rgba = warp_diegetic_layer_perspective_or_spine(
                    z1_rgba, (rh, rw), spine_local=spine_loc, vertical=(node.style.orientation == "vertical")
                )

    node.patches.rendered_z1_png_b64 = encode_png_b64(z1_rgba)
    node.patches.render_fingerprint = _render_fingerprint(node, rtl)
    return z1_rgba


def _manual_ink(rgb: np.ndarray, box: tuple[int, int, int, int]) -> tuple[np.ndarray, np.ndarray | None, np.ndarray]:
    """A manual rectangle limits the search; it is not an erasure mask."""
    x, y, w, h = box
    domain = np.zeros(rgb.shape[:2], bool)
    domain[y:y+h, x:x+w] = True
    crossing = np.zeros_like(domain)
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    samples = gray[domain].astype(float)
    delta = np.abs(gray.astype(float) - np.median(samples))
    # Broad gradients and photographic noise do not establish a separate
    # ink mode. Test contrast against both local noise and tone variation.
    sigma = max(estimate_noise_sigma(gray), np.median(delta[domain]) / ndtri(.75), 1 / np.sqrt(12))
    threshold = sigma * np.sqrt(2 * np.log(max(2, samples.size)))
    if delta[domain].max() <= threshold:
        return np.zeros_like(domain), None, crossing
    flat = separate_paper_ink(rgb, domain)
    if flat is not None:
        ink, color = flat
    else:
        cut, eta = otsu_threshold_and_eta(delta[domain])
        ink = domain & (delta > max(cut, threshold)) if eta else np.zeros_like(domain)
        color = None

    # Reject dots on a confirmed periodic lattice, including inverted screens.
    # Do not turn preserved dots into occluders over the replacement glyphs.
    exclude_screen_dots(ink)
    # Lines continuing out of the selection are panel/illustration evidence.
    # Use the same pigment test on the immediate exterior instead of erasing
    # a whole connected frame when only a few pixels fall inside the box.
    if ink.any():
        outside = ~domain & (cv2.dilate(domain.astype(np.uint8), np.ones((3, 3), np.uint8)) > 0)
        if outside.any():
            center = color if color is not None else np.median(rgb[domain & ~ink], axis=0)
            fg = np.median(rgb[ink], axis=0)
            distance = np.linalg.norm(rgb[outside].astype(float) - fg, axis=1)
            exterior_ink = np.zeros_like(domain)
            exterior_ink[outside] = distance < np.linalg.norm(rgb[outside].astype(float) - center, axis=1)
            count, labels = cv2.connectedComponents((ink | exterior_ink).astype(np.uint8))
            border = np.bincount(labels[exterior_ink], minlength=count) > 0
            crossing = ink & border[labels]
            ink &= ~crossing
    return ink, color, crossing


def _ensure_node_patches_for_render(raw_rgb: np.ndarray, node: TextNode) -> None:
    """Materialize Z0 patches for user-drawn manual boxes, or expand ROI when a box is moved/resized.

    Strictly preserves L_inf == 0 outside the erased stroke mask and newly rendered Z1 pixels.
    """
    H, W = raw_rgb.shape[:2]
    if not node.bbox or len(node.bbox) != 4:
        return
    bx = max(0, min(W - 1, int(round(node.bbox[0]))))
    by = max(0, min(H - 1, int(round(node.bbox[1]))))
    bw = max(0, min(W - bx, int(round(node.bbox[2]))))
    bh = max(0, min(H - by, int(round(node.bbox[3]))))
    if bw < 6 or bh < 6:
        return
    node.bbox = [bx, by, bw, bh]

    # Case 1: Brand-new user-drawn box (no Z0 patch yet) -> inpaint ONLY inside user's drawn box.
    if not node.patches.clean_z0_png_b64 or not node.patches.roi or len(node.patches.roi) != 4 or node.patches.roi[2] <= 0 or node.patches.roi[3] <= 0:
        sx, sy, sw, sh = node.source_bbox or node.bbox
        sx, sy = max(0, min(W - 1, sx)), max(0, min(H - 1, sy))
        sw, sh = max(1, min(W - sx, sw)), max(1, min(H - sy, sh))
        pad = max(8, min(32, min(sw, sh) // 4))
        rx0, ry0 = max(0, sx - pad), max(0, sy - pad)
        rw, rh = min(W, sx + sw + pad) - rx0, min(H, sy + sh + pad) - ry0
        raw_roi = raw_rgb[ry0:ry0+rh, rx0:rx0+rw]
        region, paper, crossing = _manual_ink(raw_roi, (sx-rx0, sy-ry0, sw, sh))
        alpha_u8 = region.astype(np.uint8) * 255
        clean_roi = raw_roi.copy()
        if not region.any():
            if node.source_text.strip():
                node.uncertainty.needs_review = True
                if "manual_ink_unresolved" not in node.uncertainty.reasons:
                    node.uncertainty.reasons.append("manual_ink_unresolved")
        elif paper is not None:
            clean_roi[region] = paper
            node.restoration_path = "solid_fill"
        else:
            full_mask = np.zeros((H, W), dtype=bool)
            full_mask[ry0:ry0+rh, rx0:rx0+rw] = region
            try:
                prediction = learned_clean_plate_full_context(raw_rgb, full_mask, roi=(rx0, ry0, rw, rh))
            except (RuntimeError, OSError, ValueError):
                prediction = None
            if prediction is None or prediction.shape != raw_roi.shape:
                radius = float(np.median(fast_edt(region)[region]))
                prediction = cv2.inpaint(raw_roi, alpha_u8, radius, cv2.INPAINT_TELEA)
                node.restoration_path = "narrow_slit_pde"
            else:
                node.restoration_path = "lama_masked"
            clean_roi[region] = prediction[region]

        # If a brand-new manual box still carries the default dark ink color on a dark substrate,
        # invert text polarity so manual labels on black panels remain legible.
        if not node.style.manual_ink and node.style.fg_color_rgba[:3] == [12, 12, 14]:
            box_clean = clean_roi[sy - ry0 : sy - ry0 + sh, sx - rx0 : sx - rx0 + sw]
            if box_clean.size > 0 and float(np.median(box_clean)) < 90.0:
                node.style.fg_color_rgba = [248, 248, 250, 255]

        node.patches.roi = [rx0, ry0, rw, rh]
        node.patches.clean_z0_png_b64 = encode_png_b64(clean_roi)
        node.patches.stroke_alpha_png_b64 = encode_png_b64(alpha_u8)
        node.patches.source_observed_ink_png_b64 = node.patches.stroke_alpha_png_b64
        node.patches.z2_occluder_mask_png_b64 = encode_png_b64(crossing.astype(np.uint8) * 255) if crossing.any() else ""
        node.patches.shading_map_png_b64 = ""
        node.patches.rendered_z1_png_b64 = ""
        node.patches.render_fingerprint = ""

    # Case 2: Existing node whose bbox was dragged or resized outside its original ROI.
    rx0, ry0, rw, rh = node.patches.roi
    rx1, ry1 = rx0 + rw, ry0 + rh
    if bx >= rx0 and by >= ry0 and (bx + bw) <= rx1 and (by + bh) <= ry1:
        return

    pad = max(8, min(32, min(bw, bh) // 4))
    nx0, ny0 = max(0, min(rx0, bx - pad)), max(0, min(ry0, by - pad))
    nx1, ny1 = min(W, max(rx1, bx + bw + pad)), min(H, max(ry1, by + bh + pad))
    nw, nh = nx1 - nx0, ny1 - ny0
    y, x = slice(ry0 - ny0, ry1 - ny0), slice(rx0 - nx0, rx1 - nx0)
    for field in ("clean_z0_png_b64", "inferred_background_png_b64", "shading_map_png_b64",
                  "stroke_alpha_png_b64", "source_observed_ink_png_b64", "source_domain_png_b64",
                  "lettering_domain_png_b64", "refined_stroke_png_b64", "inpaint_unknown_png_b64",
                  "boundary_opacity_png_b64", "z2_occluder_mask_png_b64"):
        payload = getattr(node.patches, field)
        if not payload:
            continue
        if field in ("clean_z0_png_b64", "inferred_background_png_b64"):
            expanded = raw_rgb[ny0:ny1, nx0:nx1].copy()
        elif field == "shading_map_png_b64":
            expanded = np.full((nh, nw, 3), 255, dtype=np.uint8)
        else:
            expanded = np.zeros((nh, nw), dtype=np.uint8)
        expanded[y, x] = decode_image_b64(payload, mode="RGB" if expanded.ndim == 3 else "L")
        setattr(node.patches, field, encode_png_b64(expanded))
    node.patches.roi = [nx0, ny0, nw, nh]
    node.patches.rendered_z1_png_b64 = ""
    node.patches.render_fingerprint = ""


@lru_cache(maxsize=1)
def _hanzi_variant_table() -> dict[int, str]:
    path = Path(__file__).with_name("hanzi_variants.txt")
    raw: dict[str, str] = {}
    if path.is_file():
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if len(line) == 2 and line[0] != line[1]:
                raw[line[0]] = line[1]
    resolved: dict[int, str] = {}
    for k, v in raw.items():
        cur = v
        for _ in range(4):
            nxt = raw.get(cur)
            if not nxt or nxt == cur or nxt == k:
                break
            cur = nxt
        resolved[ord(k)] = cur
    return resolved


def _is_unchanged_surface_text(node: TextNode, target_lang: str = "") -> bool:
    if bool(getattr(node, "keep_original", False)):
        return True
    if node.style.manual_style or node.style.manual_ink or node.style.manual_outline:
        return False
    if node.source_bbox is not None and node.bbox != node.source_bbox:
        return False
    is_surface = (
        node.bubble_kind in ("floating_sfx", "diegetic_surface")
        or str(getattr(node, "visual_role", "") or "").strip().lower() in ("sign", "header")
    )
    if not is_surface:
        return False
    raw_src = node.source_text or ""
    src_norm = unicodedata.normalize("NFKC", raw_src)
    tgt_norm = unicodedata.normalize("NFKC", node.target_text or "")
    src = "".join(ch for ch in src_norm if not ch.isspace())
    tgt = "".join(ch for ch in tgt_norm if not ch.isspace())
    if not (src and tgt):
        return False
    if src.casefold() == tgt.casefold():
        return True
    if target_lang.strip().lower().startswith("zh"):
        if not any("\u3040" <= ch <= "\u30ff" for ch in raw_src) and not any("\u3040" <= ch <= "\u30ff" for ch in src):
            table = _hanzi_variant_table()
            if src.translate(table).casefold() == tgt.translate(table).casefold():
                return True
    return False


def typeset_and_render_page(req: RenderRequest) -> RenderResponse:
    t0 = time.perf_counter()
    raw_page = decode_image_b64(req.raw_image_png_b64, mode=None)
    raw_rgb = np.ascontiguousarray(raw_page[:, :, :3])
    H, W = raw_rgb.shape[:2]
    dom = req.dom.model_copy(deep=True)
    active_nodes = []
    for node in dom.nodes:
        if node.source_bbox is None and len(node.bbox) == 4:
            node.source_bbox = node.bbox.copy()
        node.patches.rendered_z2_extension_png_b64 = ""
        node.patches.render_applied = False
        # A partial editor save must not erase the other, still-unread bubbles.
        if node.recognition_pending and not node.target_text.strip() and not node.source_text.strip():
            continue
        if _is_unchanged_surface_text(node, req.target_lang):
            continue
        _ensure_node_patches_for_render(raw_rgb, node)
        active_nodes.append(node)
    rtl = dom.format_profile == "manga_rtl"
    any_valid_cache = any(
        bool(n.patches.rendered_z1_png_b64) and n.patches.render_fingerprint == _render_fingerprint(n, rtl)
        for n in active_nodes
    )
    if not any_valid_cache:
        harmonize_dom_nodes_typography(active_nodes)

    composite = raw_rgb.copy()
    modified_mask = np.zeros((H, W), dtype=bool)

    # Apply every Z0 patch before any Z1 text, and every Z2 occluder after all
    # text. Interleaving node-local Z0/Z1/Z2 erases previous nodes where ROIs
    # overlap, and makes an occluder depend on the arbitrary node loop order.
    # Decode each node's patch arrays ONCE and reuse across Z0 composition and Z1 rendering.
    foreground_alpha = np.zeros((H, W), dtype=np.float32)
    decoded_inputs: list[
        tuple[TextNode, int, int, int, int, np.ndarray, np.ndarray, np.ndarray | None, np.ndarray, np.ndarray | None]
    ] = []
    for node in active_nodes:
        rx0, ry0, rw, rh = node.patches.roi
        if rw <= 0 or rh <= 0 or not node.patches.clean_z0_png_b64:
            continue
        node.patches.render_applied = True
        alpha_u8 = (
            decode_image_b64(node.patches.stroke_alpha_png_b64, mode="L")
            if node.patches.stroke_alpha_png_b64
            else np.zeros((rh, rw), dtype=np.uint8)
        )
        erased = alpha_u8 > 0
        z2: np.ndarray | None = None
        if node.patches.z2_occluder_mask_png_b64:
            z2 = decode_image_b64(node.patches.z2_occluder_mask_png_b64, mode="L")
            erased &= z2 < 255
            foreground_alpha[ry0 : ry0 + rh, rx0 : rx0 + rw] = np.maximum(
                foreground_alpha[ry0 : ry0 + rh, rx0 : rx0 + rw],
                z2.astype(np.float32) / 255.0,
            )
        clean_z0 = decode_image_b64(node.patches.clean_z0_png_b64, mode="RGB")
        canvas_roi = composite[ry0 : ry0 + rh, rx0 : rx0 + rw]
        canvas_roi[erased] = clean_z0[erased]
        modified_mask[ry0 : ry0 + rh, rx0 : rx0 + rw] |= alpha_u8 > 0

        stroke_alpha = alpha_u8.astype(np.float32) / 255.0
        shading_u8 = (
            decode_image_b64(node.patches.shading_map_png_b64, mode="RGB")
            if node.patches.shading_map_png_b64
            else None
        )
        decoded_inputs.append((node, rx0, ry0, rw, rh, clean_z0, stroke_alpha, shading_u8, alpha_u8, z2))

    def _render_item(
        item: tuple[TextNode, int, int, int, int, np.ndarray, np.ndarray, np.ndarray | None, np.ndarray, np.ndarray | None],
    ):
        node, rx0, ry0, rw, rh, clean_z0, stroke_alpha, shading_u8, alpha_u8, z2 = item
        _source_dialogue_weight(node, raw_rgb[ry0:ry0+rh, rx0:rx0+rw], clean_z0, stroke_alpha)
        z1_rgba = _render_node_ink(node, clean_z0, stroke_alpha, rtl)
        return (node, rx0, ry0, rw, rh, clean_z0, stroke_alpha, shading_u8, alpha_u8, z2, z1_rgba)

    if len(decoded_inputs) <= 1:
        prepared = [_render_item(it) for it in decoded_inputs]
    else:
        prepared = list(_NODE_POOL.map(_render_item, decoded_inputs))

    # Peer harmony is computed from measured source styles before layout.
    # A long translation on another balloon must not shrink this one's source em.
    sigma_n_est: float | None = None
    for node, rx0, ry0, rw, rh, clean_z0, stroke_alpha, shading_u8, alpha_u8, z2, z1_rgba in prepared:
        raw_roi = composite[ry0 : ry0 + rh, rx0 : rx0 + rw].copy()
        merged_roi = composite_node_layers(
            raw_roi_rgb=raw_roi,
            clean_z0_rgb=clean_z0,
            stroke_alpha_orig=np.zeros_like(stroke_alpha),
            rendered_z1_rgba=z1_rgba,
            z2_occluder_mask=None,
            shading_map_u8=shading_u8,
            style=node.style,
            fusion_mode=node.fusion_mode,
        )
        composite[ry0 : ry0 + rh, rx0 : rx0 + rw] = merged_roi

        drawn = z1_rgba[:, :, 3] > 0
        modified_mask[ry0 : ry0 + rh, rx0 : rx0 + rw] |= drawn
        if z2 is not None and np.any(z2 > 127):
            ext_domain = drawn & (alpha_u8 == 0) & (z2 < 255)
            if np.any(ext_domain):
                if sigma_n_est is None:
                    sigma_n_est = estimate_noise_sigma(cv2.cvtColor(raw_rgb, cv2.COLOR_RGB2GRAY))
                seed_mask = z2 > 127
                raw_roi_orig = raw_rgb[ry0 : ry0 + rh, rx0 : rx0 + rw].astype(np.float32)
                seed_med = np.median(raw_roi_orig[seed_mask], axis=0)
                color_tol = max(12.0, 3.0 * sigma_n_est)
                color_ok = np.linalg.norm(raw_roi_orig - seed_med[None, None, :], axis=2) <= color_tol
                max_ext_r = max(4.0, float(node.style.source_font_size_px or 12.0) * 0.75)
                dist_from_seed = distance_transform_edt(~seed_mask)
                walkable = seed_mask | (ext_domain & color_ok & (dist_from_seed <= max_ext_r))
                _, comp_labels = cv2.connectedComponents(walkable.astype(np.uint8), connectivity=8)
                seed_labels = np.unique(comp_labels[seed_mask])
                seed_labels = seed_labels[seed_labels > 0]
                if seed_labels.size > 0:
                    extended = np.isin(comp_labels, seed_labels) & ext_domain & color_ok
                    if np.any(extended):
                        node.patches.rendered_z2_extension_png_b64 = encode_png_b64(extended.astype(np.uint8) * 255)
                        foreground_alpha[ry0 : ry0 + rh, rx0 : rx0 + rw] = np.maximum(
                            foreground_alpha[ry0 : ry0 + rh, rx0 : rx0 + rw],
                            extended.astype(np.float32),
                        )

    active_fg = modified_mask & (foreground_alpha > 0.0)
    if np.any(active_fg):
        a_fg = foreground_alpha[active_fg, None]
        composite[active_fg] = np.clip(
            np.rint(
                a_fg * raw_rgb[active_fg].astype(np.float32)
                + (1.0 - a_fg) * composite[active_fg].astype(np.float32)
            ),
            0.0,
            255.0,
        ).astype(np.uint8)
    if raw_page.shape[2] == 4:
        composite = np.dstack((composite, raw_page[:, :, 3]))
    untouched = ~modified_mask
    bit_exact = (
        float(np.mean(np.all(composite[untouched] == raw_page[untouched], axis=-1)))
        if np.any(untouched)
        else 1.0
    )
    dom.metrics.bit_exact_unmasked_ratio = bit_exact
    dom.metrics.unmasked_linf = int(np.max(np.abs(composite[untouched].astype(np.int16) - raw_page[untouched].astype(np.int16)), initial=0))
    dom.metrics.protected_pixels = int(np.count_nonzero(untouched))
    dom.metrics.total_nodes = len(dom.nodes)
    dom.metrics.halftone_restored_nodes = sum(n.restoration_path == "fft_halftone_lattice" for n in dom.nodes)
    dom.metrics.deep_fusion_nodes = sum(n.fusion_mode in ("alpha_blended", "occluded_z2", "diegetic_planar", "exemplar_stroke") for n in dom.nodes)
    dom.metrics.needs_review_nodes = sum(n.uncertainty.needs_review for n in dom.nodes)
    dom.metrics.render_ms = (time.perf_counter() - t0) * 1000.0

    # Lossless re-slicing for Webtoon Virtual Continuous Canvas!
    slice_b64s: list[str] = []
    if dom.seam_slices:
        for sl in dom.seam_slices:
            y0 = max(0, min(H, sl.y_offset))
            y1 = max(y0, min(H, sl.y_offset + sl.height))
            if y1 > y0:
                slice_b64s.append(encode_png_b64(composite[y0:y1, :, :]))

    return RenderResponse(
        dom=dom,
        composite_png_b64=encode_png_b64(composite),
        slice_pngs_b64=slice_b64s,
    )
