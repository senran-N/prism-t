"""Independent recognizer observations, never a substitute for source pixels."""
from __future__ import annotations

import cv2
import numpy as np

from .ocr_tps import _get_rapidocr, _rapid_inference_lock
from .source_ocr import get_source_ocr


def horizontal_word_polygon(polygons: list) -> list | None:
    """Join detector fragments sharing a baseline within one lettering region."""
    if len(polygons) < 2:
        return None
    parts = [np.asarray(p, np.float32) for p in polygons]
    hull = cv2.boxPoints(cv2.minAreaRect(np.vstack(parts)))
    edges = np.roll(hull, -1, axis=0) - hull
    axis = edges[np.argmax(np.linalg.norm(edges, axis=1))]
    if abs(axis[0]) <= abs(axis[1]):
        return None
    axis = axis / np.linalg.norm(axis)
    normal = np.array([-axis[1], axis[0]])
    bands = [p @ normal for p in parts]
    thickness = np.median([np.ptp(b) for b in bands])
    if thickness <= 0 or min(b.max() for b in bands) - max(b.min() for b in bands) < thickness / 2:
        return None
    spans = sorted((v.min(), v.max()) for v in (p @ axis for p in parts))
    end = spans[0][1]
    for lo, hi in spans[1:]:
        if lo - end > thickness:
            return None
        end = max(end, hi)
    return hull.tolist()


def complete_horizontal_word(rgb, word):
    """Recover the full connected strokes whose majority lies in the OCR word."""
    quad = np.asarray(word, np.float32)
    x, y, w, h = cv2.boundingRect(quad)
    left, top = max(0, x-h), max(0, y-h)
    gray = cv2.cvtColor(rgb[top:y+2*h, left:x+w+h], cv2.COLOR_RGB2GRAY)
    _, ink = cv2.threshold(gray, 0, 1, cv2.THRESH_BINARY_INV | cv2.THRESH_OTSU)
    _, labels, stats, _ = cv2.connectedComponentsWithStats(ink)
    domain = np.zeros_like(ink)
    cv2.fillPoly(domain, [np.rint(quad-[left, top]).astype(np.int32)], 1)
    ids, counts = np.unique(labels[(ink > 0) & (domain > 0)], return_counts=True)
    areas = stats[ids, cv2.CC_STAT_AREA]
    owned = ids[counts > areas / 2]
    # Border components may extend arbitrarily far into the surrounding art.
    cx, cy, cw, ch, _ = stats[owned].T
    owned = owned[(cx > 0) & (cy > 0) & (cx+cw < gray.shape[1]) & (cy+ch < gray.shape[0])]
    mask = np.isin(labels, owned).astype(np.uint8)
    if not mask.any() or (mask & domain).sum() <= (ink & domain).sum() / 2:
        return None
    polygon = cv2.boxPoints(cv2.minAreaRect(cv2.findNonZero(mask))) + [left, top]
    bx, by, bw, bh = cv2.boundingRect(mask)
    return polygon.tolist(), [left+bx, top+by, bw, bh], mask[by:by+bh, bx:bx+bw]


def rectify_source_line(rgb: np.ndarray, polygon: np.ndarray, vertical: bool) -> np.ndarray:
    """Keep upright glyphs while removing the observed line's rotation."""
    points = cv2.boxPoints(cv2.minAreaRect(np.asarray(polygon, np.float32)))
    edges = np.roll(points, -1, axis=0) - points
    lengths = np.linalg.norm(edges, axis=1)
    axes = edges / np.maximum(lengths[:, None], np.finfo(float).eps)
    reference = np.array([0., 1.]) if vertical else np.array([1., 0.])
    u = axes[np.argmax(np.abs(axes @ reference))]
    if u @ reference < 0:
        u = -u
    v = np.array([u[1], -u[0]]) if vertical else np.array([-u[1], u[0]])
    along, cross = points @ u, points @ v
    basis = np.column_stack((v, u)) if vertical else np.column_stack((u, v))
    origin = u * along.min() + v * cross.min()
    width, height = (np.ptp(cross), np.ptp(along)) if vertical else (np.ptp(along), np.ptp(cross))
    transform = np.column_stack((basis, origin)).astype(np.float32)
    return cv2.warpAffine(
        rgb, cv2.invertAffineTransform(transform),
        (max(1, int(np.ceil(width))), max(1, int(np.ceil(height)))),
        flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE,
    )


def collect_source_readings(
    rgb: np.ndarray,
    polygons: list,
    vertical: bool,
    japanese: bool,
    format_profile: str | None = None,
) -> list[dict]:
    """Read owned lines without re-detection, confidence filtering or voting.

    Scores belong to their recognizer, not a shared correctness scale. Keeping
    conflicting and empty readings lets the vision model inspect the glyphs
    instead of inheriting an OCR winner or silently losing a difficult region.
    """
    return collect_page_source_readings(
        rgb,
        [(polygons, vertical, japanese)],
        format_profile=format_profile,
    )[0]


def collect_outline_fragment_readings(
    rgb: np.ndarray, ink: np.ndarray, origin: tuple[int, int], bands: list[list[int]],
) -> list[dict]:
    """Emit an observation only when two crop margins give the same reading."""
    model = get_source_ocr()
    if model is None:
        return []
    readings = []
    rx, ry = origin
    for index, (x, y, w, h) in enumerate(bands):
        local = ink[y-ry:y-ry+h, x-rx:x-rx+w] > 0
        crop = np.where(local[:, :, None], rgb[y:y+h, x:x+w], 255).astype(np.uint8)
        variants = []
        for divisor in (8, 4):
            pad = max(1, round(min(w, h) / divisor))
            image = cv2.copyMakeBorder(crop, pad, pad, pad, pad, cv2.BORDER_CONSTANT, value=(255, 255, 255))
            variants.append(model.recognize(image))
        (text, truncated), (alternate, alternate_truncated) = variants
        if text.strip() and text == alternate and not truncated and not alternate_truncated:
            readings.append(dict(
                line_index=index, recognizer="manga_ocr_nar_small_isolated_fragment",
                text=text, confidence=None, truncated=False,
            ))
    return readings


def collect_page_source_readings(
    rgb: np.ndarray,
    node_specs: list[tuple[list, bool, bool]],
    format_profile: str | None = None,
) -> list[list[dict]]:
    """Batch-collect independent recognizer observations across all nodes on a page.

    All horizontal CTC crops on the page are batched into a single `ocr.text_rec`
    call instead of one locked call per node.
    """
    per_node_readings: list[list[dict]] = [[] for _ in node_specs]
    per_node_crops: list[list[np.ndarray]] = []
    ctc_jobs: list[tuple[int, int, np.ndarray]] = []
    mocr_jobs: list[tuple[int, int, np.ndarray]] = []

    for node_idx, (polygons, vertical, japanese) in enumerate(node_specs):
        crops = [rectify_source_line(rgb, polygon, vertical) for polygon in polygons]
        per_node_crops.append(crops)
        if not crops:
            continue
        # Only invoke Japanese NAR OCR when Japanese script evidence is present,
        # or on explicit manga_rtl / unspecified direct unit-test calls; never on
        # non-Japanese comic_ltr or webtoon_vertical pages solely due to vertical aspect.
        use_mocr = japanese or (vertical and format_profile in (None, "manga_rtl"))
        if use_mocr:
            for line_idx, crop in enumerate(crops):
                mocr_jobs.append((node_idx, line_idx, crop))
        # CTC's input contract is a horizontal row of upright glyphs. Rotating a
        # vertical column would rotate each glyph and is not valid evidence.
        if not vertical:
            for line_idx, crop in enumerate(crops):
                ctc_jobs.append((node_idx, line_idx, crop))

    if mocr_jobs:
        mocr = get_source_ocr()
        if mocr is not None:
            for node_idx, line_idx, crop in mocr_jobs:
                text, truncated = mocr.recognize(crop)
                per_node_readings[node_idx].append(
                    dict(
                        line_index=line_idx,
                        recognizer="manga_ocr_nar_small",
                        text=text,
                        confidence=None,
                        truncated=truncated,
                    )
                )

    if ctc_jobs:
        ocr = _get_rapidocr()
        if ocr is not None:
            bgr_crops = [cv2.cvtColor(crop, cv2.COLOR_RGB2BGR) for _, _, crop in ctc_jobs]
            with _rapid_inference_lock:
                results, _ = ocr.text_rec(bgr_crops)
            for (node_idx, line_idx, _), (text, probability) in zip(ctc_jobs, results):
                per_node_readings[node_idx].append(
                    dict(
                        line_index=line_idx,
                        recognizer="rapidocr_ctc",
                        text=str(text),
                        confidence=float(probability),
                    )
                )

    return per_node_readings
