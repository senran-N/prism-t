"""Recover printed display lettering on an independently bounded paper surface."""
from __future__ import annotations

from collections.abc import Callable

import cv2
import numpy as np
from scipy.ndimage import binary_fill_holes, distance_transform_edt, median_filter
from scipy.special import ndtri
from scipy.stats import chi2

from .preprocess import estimate_noise_sigma, estimate_substrate_noise, otsu_threshold_and_eta, substrate_squared_distance


def scan_detail_scale(gray: np.ndarray) -> float:
    """Find the first negative covariance minimum past the scan's positive lobe."""
    mixed = gray[:-1, :-1] - gray[1:, :-1] - gray[:-1, 1:] + gray[1:, 1:]
    if not mixed.size:
        return 0.0
    mixed -= mixed.mean()
    variance = float(np.mean(mixed * mixed))
    if variance <= 0:
        return 0.0
    lags = []
    for residual in (mixed, mixed.T):
        previous, current = 1.0, 1.0
        for lag in range(1, int(np.sqrt(residual.shape[0])) + 1):
            a, b = residual[:-lag], residual[lag:]
            covariance = float(np.mean(a * b)) / variance
            if lag == 1 and covariance <= 3 / np.sqrt(a.size):
                return 0.0
            if current < min(0.0, previous, covariance):
                lags.append(lag - 1)
                break
            previous, current = current, covariance
    return float(np.median(lags)) if len(lags) == 2 else 0.0


def recover_scanned_balloon(
    rgb: np.ndarray, box: list[int], tracks: list[list[int]],
) -> tuple[list[list[float]], np.ndarray] | None:
    """Find a bright closed paper island and separate its dark lettering."""
    heights = [h for _, _, w, h in tracks if w > h]
    if len(heights) < 2:
        return None
    x, y, w, h = box
    reach = int(np.ceil(np.median(heights)))
    left, top = max(0, x - reach), max(0, y - reach)
    crop = rgb[top:y+h+reach, left:x+w+reach]
    gray = cv2.cvtColor(crop, cv2.COLOR_RGB2GRAY).astype(np.float32)
    sigma = max(estimate_noise_sigma(gray), 1 / np.sqrt(12))
    fringe_width = max(1, scan_detail_scale(gray))
    gray_smooth = cv2.GaussianBlur(gray, (0, 0), fringe_width / 2)
    threshold, _ = otsu_threshold_and_eta(gray_smooth)
    _, labels = cv2.connectedComponents((gray_smooth > threshold).astype(np.uint8), connectivity=4)
    local = np.s_[y-top:y-top+h, x-left:x-left+w]
    votes = np.bincount(labels[local].ravel())
    votes[0] = 0
    if not votes.any():
        return None
    paper = binary_fill_holes(labels == votes.argmax())
    if paper[0].any() or paper[-1].any() or paper[:, 0].any() or paper[:, -1].any():
        return None
    for tx, ty, tw, th in tracks:
        tx0, ty0 = max(0, tx-left), max(0, ty-top)
        tx1, ty1 = tx-left+tw, ty-top+th
        footprint = paper[ty0:ty1, tx0:tx1]
        if not footprint.size or footprint.mean() <= 0.5:
            return None
    depth = distance_transform_edt(paper)
    safe = depth > fringe_width
    contour, _ = cv2.findContours(paper.astype(np.uint8), cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
    if len(contour) != 1 or not safe.any():
        return None
    rim = (~paper) & (distance_transform_edt(~paper) <= fringe_width)
    bright = safe & (gray >= np.quantile(gray[safe], .5))
    shade = np.median(gray[bright])
    if not rim.any() or shade - np.quantile(gray[rim], .75) <= sigma * np.sqrt(2 * np.log(paper.size)):
        return None

    # Select dark connected strokes in the measured text extent. Use the
    # bright half of the paper to calibrate its scanner excursions.
    domain = np.zeros_like(paper)
    domain[local] = True
    domain &= safe
    if not domain.any():
        return None
    dark_cut, _ = otsu_threshold_and_eta(gray[domain])
    paper_fence = np.quantile(gray[bright], .25) - sigma * np.sqrt(2 * np.log(paper.size))
    primary = domain & (gray < dark_cut)
    # A transition sample adjacent to the wall may also touch a glyph. Give
    # weak ink one additional lattice step of clearance from that boundary.
    weak = domain & (depth > fringe_width + 1) & (gray < paper_fence)
    count, shapes = cv2.connectedComponents((primary | weak).astype(np.uint8), connectivity=8)
    supported = np.bincount(shapes[primary], minlength=count) > 0
    ink = (primary | weak) & supported[shapes]
    if not ink.any() or np.count_nonzero(ink) >= np.count_nonzero(domain) / 2:
        return None
    polygon = cv2.approxPolyDP(contour[0], .5, True)[:, 0] + [left, top]
    return polygon.astype(float).tolist(), ink[local].astype(np.uint8)


def recover_scanned_caption(
    rgb: np.ndarray, box: list[int], tracks: list[list[int]], *, single_panel: bool = False,
    numbered_page: bool = False,
) -> tuple[np.ndarray, tuple[int, int, np.ndarray], bool] | None:
    """Separate a wide band of printed paper from its neighboring panels."""
    x, y, w, h = box
    runs = [row for row in tracks if row[2] > row[3]]
    heights = [row[3] for row in runs]
    if w < 3 * h or len(heights) < 2:
        return None
    reach = int(np.ceil(np.median(heights)))
    top = max(0, y - reach)
    crop = rgb[top:y+h+reach, x:x+w]
    gray = cv2.cvtColor(crop, cv2.COLOR_RGB2GRAY)
    row_lightness = np.median(gray, axis=1)
    cutoff, _ = otsu_threshold_and_eta(row_lightness)
    spans = np.flatnonzero(np.diff(np.r_[False, row_lightness > cutoff, False])).reshape(-1, 2)
    if not len(spans):
        return None
    offset = y - top
    overlap = np.minimum(spans[:, 1], offset + h) - np.maximum(spans[:, 0], offset)
    lo, hi = spans[int(np.argmax(overlap))]
    if overlap.max() <= h / 2 or lo == 0:
        return None
    if any(min(ty + th, top + hi) - max(ty, top + lo) <= th / 2
           for _, ty, tw, th in runs if tw > reach):
        return None

    band = gray[lo:hi]
    scan = max(1.0, scan_detail_scale(gray.astype(np.float32)))
    sigma = max(estimate_noise_sigma(band), 1 / np.sqrt(12))
    universal_noise = sigma * np.sqrt(2 * np.log(band.size))
    flanks = [row_lightness[:lo], row_lightness[hi:]]
    flank_levels = [np.quantile(rows, .75) for rows in flanks if len(rows)]
    if not flank_levels or np.median(row_lightness[lo:hi]) - min(flank_levels) <= universal_noise:
        return None
    paper_cut, _ = otsu_threshold_and_eta(band)
    dark = band <= np.ceil(paper_cut)
    if not dark.any() or not np.any(~dark):
        return None
    if np.quantile(band[~dark], .25) - np.quantile(band[dark], .75) <= universal_noise:
        return None

    # Horizontal ink much longer than a typical em belongs to the panel
    # rule. Retain its antialias where it enters the visible paper band.
    horizontal = cv2.morphologyEx(dark.astype(np.uint8), cv2.MORPH_OPEN, np.ones((1, 2 * reach + 1), np.uint8))
    radius = int(np.ceil(scan))
    wall = cv2.dilate(horizontal, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2*radius+1, 2*radius+1))) > 0
    inner = ~wall
    glyphs = dark & inner
    if not glyphs.any():
        return None
    # Height alone cannot distinguish an ordinal from two tightly printed
    # glyphs joined by the scan. Require independent evidence that it lies
    # outside the detector's body-text spans.
    _, labels, stats, _ = cv2.connectedComponentsWithStats(glyphs.astype(np.uint8), connectivity=8)
    body = stats[1:]
    protected_ordinal = False
    paper_fence = max(paper_cut, np.median(band[~dark]) - universal_noise)
    letter_heights = body[(body[:, 3] > 2 * scan) & (body[:, 2] <= reach), 3]
    if len(letter_heights):
        q1, q3 = np.quantile(letter_heights, [.25, .75])
        tall = max(q3 + 1.5 * (q3 - q1), q3 + scan, (hi-lo) / 2)
        detected_text = np.zeros(w, dtype=bool)
        starts = []
        for tx, _, tw, _ in runs:
            if tw > reach:
                start = max(0, tx-x)
                detected_text[start:min(w, tx+tw-x)] = True
                starts.append(start)
        occupancy = np.r_[0, np.cumsum(detected_text, dtype=int)]
        ends = body[:, 0] + body[:, 2]
        body_overlap = occupancy[ends] - occupancy[body[:, 0]]
        tall_narrow = (body[:, 3] > tall) & (body[:, 2] < reach * 2)
        ordinal_parts = tall_narrow & (2 * body_overlap < body[:, 2])
        if single_panel and detected_text.any():
            # The measured divider fixes panel ownership. Use the center of
            # observed writing to distinguish preceding ordinals from joined
            # letters beyond the trailing OCR edge.
            body_center = np.median(np.flatnonzero(detected_text))
            leading = body[:, 0] + body[:, 2] / 2 < body_center
            ordinal_parts &= leading
            # One detector can cross the divider and cover the whole ordinal.
            # Protect the leading isolated ink run when other detectors begin
            # after it and its component still spans the caption's two rows.
            if len(starts) > 1:
                leading_run = np.flatnonzero(np.diff(np.r_[False, glyphs.any(axis=0), False]))[:2]
                next_start = sorted(starts)[1]
                ordinal_parts |= tall_narrow & (ends <= min(leading_run[1], next_start, body_center))
            protected_ordinal = bool(np.any(ordinal_parts & leading))
        elif numbered_page:
            boundary = _scanned_ordinal_boundary(band, glyphs, inner, body, tall, scan, paper_cut, paper_fence)
            if boundary:
                inner[:, :boundary] = False
                glyphs[:, :boundary] = False
                ordinal_parts[:] = False
                protected_ordinal = True
        if ordinal_parts.any():
            indices = np.flatnonzero(ordinal_parts) + 1
            ordinals = np.isin(labels, indices)
            inner &= cv2.dilate(ordinals.astype(np.uint8), np.ones((2*radius+1, 2*radius+1), np.uint8)) == 0
            glyphs &= inner
    near_glyphs = distance_transform_edt(~glyphs) <= scan
    ink = glyphs | (inner & near_glyphs & (band < paper_fence))
    if np.count_nonzero(ink) < reach:
        return None
    active = np.zeros_like(gray, dtype=np.uint8)
    allowed = np.zeros_like(active)
    active[lo:hi] = ink
    allowed[lo:hi] = inner
    return active[offset:offset+h], (x, top, allowed), protected_ordinal


def _scanned_ordinal_boundary(
    band: np.ndarray, ink: np.ndarray, paper: np.ndarray, body: np.ndarray,
    tall: float, scan: float, dark_cut: float, paper_fence: float,
) -> int:
    """Locate a leading two-row numeral using the neighboring printed baselines."""
    height, width = ink.shape
    middle = ink[:, width//4:3*width//4]
    rows = paper_source_rows(middle, (0, 0), scan, tall)
    if len(rows) != 2:
        return 0
    centers = [top + h / 2 for _, top, _, h in rows]
    radius = int(np.ceil(scan))
    # A weak outlined stroke may disappear at the main ink threshold. Only
    # accept the lower-contrast observation while it is still a separate shape.
    softer = (band <= (dark_cut + paper_fence) / 2) & paper
    _, _, soft_components, _ = cv2.connectedComponentsWithStats(softer.astype(np.uint8), connectivity=8)
    for observed, components in ((ink, body), (softer, soft_components[1:])):
        spans = []
        for left, top, w, h, _ in components.tolist():
            if left >= tall + radius:
                continue
            if h <= tall or w > height or top > centers[0] + scan or top+h < centers[1] - scan:
                continue
            if top == 0 and h == height and left <= radius:
                # A continuous panel rule can end up inside the strip.
                if observed[:, left:left+w].all(axis=0).any():
                    continue
            spans.append((left, left+w))
        if spans:
            spans.sort()
            _, right = spans[0]
            for left, end in spans[1:]:
                if left >= right:
                    break
                right = max(right, end)
            ordinary = body[(body[:, 0] >= right) & (body[:, 3] > scan) & (body[:, 3] <= tall)]
            if len(ordinary) and np.min(ordinary[:, 0]) - right <= tall:
                return int(min(right + radius, np.min(ordinary[:, 0])))
    return 0


def _paper_inset(substrate: np.ndarray) -> np.ndarray:
    return cv2.erode(
        substrate.astype(np.uint8), np.ones((3, 3), np.uint8),
        borderType=cv2.BORDER_CONSTANT, borderValue=0,
    ) > 0


def balanced_caption_ribbons(substrate: np.ndarray, baseline: list[list[int]]) -> list[list[int]]:
    """Find two compatible rows on a single measured caption strip."""
    safe = _paper_inset(substrate)
    rows = np.flatnonzero(safe.any(axis=1))
    if len(rows) < 2:
        return []
    first, end = int(rows[0]), int(rows[-1]) + 1
    safe = safe[first:end]
    centers = [y + h / 2 for _, y, _, h in baseline]
    coverage = np.pad(np.cumsum(safe, axis=0, dtype=np.int32), ((1, 0), (0, 0)))
    best_score = (0, 0.0)
    best = []
    for height in range(1, len(safe)//2 + 1):
        spans = []
        for row, shared in enumerate(coverage[height:] - coverage[:-height] == height):
            runs = np.flatnonzero(np.diff(np.r_[False, shared, False])).reshape(-1, 2)
            left, right = max(runs, key=lambda run: run[1] - run[0], default=(0, 0))
            spans.append([int(left), first + row, int(right-left), height])
        tail = spans[-1]
        for index in range(len(spans) - height - 1, -1, -1):
            top, bottom = spans[index], spans[index+height]
            if (bottom[2], -abs(bottom[1] + height/2 - centers[1])) > (
                    tail[2], -abs(tail[1] + height/2 - centers[1])):
                tail = bottom
            width = min(top[2], tail[2])
            if width < height:
                continue
            distance = abs(top[1] + height/2 - centers[0]) + abs(tail[1] + height/2 - centers[1])
            score = (width * height, -distance)
            if score > best_score:
                best_score, best = score, [top, tail]
    return best


def scanned_caption_ribbons(
    ink: np.ndarray, substrate: np.ndarray,
) -> list[list[int]]:
    """Find usable horizontal line rectangles on measured paper."""
    measured = paper_source_rows(ink, (0, 0), 1.0, float(ink.shape[0]))
    if not measured:
        return []
    safe = _paper_inset(substrate)
    centers = [top + (height - 1) // 2 for _, top, _, height in measured]
    ceiling = max(1, int(np.ceil(np.median(np.diff(centers)) / 2)))
    boundaries = [max(0, centers[0] - ceiling),
                  *[(a + b + 1) // 2 for a, b in zip(centers, centers[1:])],
                  min(len(safe), centers[-1] + ceiling + 1)]
    ribbons = []
    for middle, top, bottom in zip(centers, boundaries, boundaries[1:]):
        best_area, best = 0, None
        common_above = np.ones(ink.shape[1], dtype=bool)
        for first in range(middle, top - 1, -1):
            common_above &= safe[first]
            shared = common_above.copy()
            for last in range(middle, bottom):
                shared &= safe[last]
                if not shared.any():
                    break
                starts, stops = np.flatnonzero(np.diff(np.r_[False, shared, False])).reshape(-1, 2).T
                longest = int(np.argmax(stops - starts))
                width = int(stops[longest] - starts[longest])
                available_height = last - first + 1
                area = width * available_height
                if width >= available_height and area > best_area:
                    best_area = area
                    best = [int(starts[longest]), first, width, available_height]
        if best is not None:
            ribbons.append(best)
    return ribbons


def split_scanned_caption_panels(rgb: np.ndarray, region: dict) -> list[dict]:
    """Split OCR which bridges a pair of printed panels across a paper gutter."""
    if region["orientation"] != "horizontal" or region.get("paper_substrate") is not None:
        return [region]
    x, y, w, h = region["bbox"]
    if w < 3 * h or y < h or len(region["column_boxes"]) < 2:
        return [region]
    full = recover_scanned_caption(rgb, region["bbox"], region["column_boxes"])
    if full is None:
        return [region]
    _, (_, paper_y, substrate), _ = full
    rows = np.flatnonzero(substrate.any(axis=1))
    y0, y1 = paper_y + int(rows[0]), paper_y + int(rows[-1]) + 1
    panel_above = cv2.cvtColor(rgb[max(0, y0-h):y0, x:x+w], cv2.COLOR_RGB2GRAY)
    paper = cv2.cvtColor(rgb[y0:y1, x:x+w], cv2.COLOR_RGB2GRAY)
    ink_cut, _ = otsu_threshold_and_eta(paper)
    paper_values = paper[paper > ink_cut]
    if not paper_values.size:
        return [region]
    candidate = np.quantile(paper, .25, axis=0)
    upper = np.quantile(panel_above, .25, axis=0)
    scale = max(1.0, estimate_noise_sigma(panel_above))
    noise_limit = scale * np.sqrt(2 * np.log(panel_above.size))
    white_cut = np.quantile(paper_values, .25) - noise_limit
    blank = (candidate >= white_cut) & (upper >= white_cut)
    gaps = np.flatnonzero(np.diff(np.r_[False, blank, False])).reshape(-1, 2)
    candidates = []
    for left, right in gaps:
        if left < 2*h or w-right < 2*h or right-left > h:
            continue
        shoulders = [np.median(upper[left-h:left]), np.median(upper[right:right+h])]
        score = float(np.max(upper[left:right]) - max(shoulders))
        if score > noise_limit:
            candidates.append((score, int(left), int(right)))
    for _, left, right in sorted(candidates, reverse=True):
        # The split is justified only when an observed line actually crosses
        # the independently detected gutter.
        if not any(bx < x+left and bx+bw > x+right for bx, _, bw, _ in region["column_boxes"]):
            continue
        parts = []
        for first, last in ((x, x+left), (x+right, x+w)):
            boxes = []
            for bx, by, bw, bh in region["column_boxes"]:
                l, r = max(first, bx), min(last, bx+bw)
                if r-l > bh:
                    boxes.append([l, by, r-l, bh])
            box = [first, y, last-first, h]
            measured = recover_scanned_caption(rgb, box, boxes, single_panel=True)
            if measured is None:
                break
            ink, support, protected_ordinal = measured
            source_rows = paper_source_rows(ink, (first, y), 1.0, float(h))
            if len(source_rows) < 2:
                break
            typical_height = float(np.median([row[3] for row in source_rows]))
            if len(source_rows) > 2 and source_rows[0][3] < typical_height / 2:
                ax, ay, aw, _ = source_rows.pop(0)
                bx, by, bw, bh = source_rows[0]
                sx = min(ax, bx)
                source_rows[0] = [sx, ay, max(ax+aw, bx+bw)-sx, by+bh-ay]
            parts.append(_caption_record(region, box, source_rows, ink, support, f"{x}:{y}", protected_ordinal))
        if len(parts) == 2:
            return parts
    return [region]


def recover_numbered_footer(rgb: np.ndarray, records: list[dict]) -> list[dict]:
    """Reconstruct an exterior caption row from aligned panel rules and ordinals."""
    height, width = rgb.shape[:2]
    candidates = [
        region for region in records
        if region["orientation"] == "horizontal" and region.get("paper_substrate") is None
        and region["bbox"][2] > 3 * region["bbox"][3]
        and height - region["bbox"][1] - region["bbox"][3] <= region["bbox"][3]
    ]
    if not candidates:
        return records
    template = max(candidates, key=lambda region: region["bbox"][2])
    candidate_ids = {id(region) for region in candidates}
    _, y, _, h = template["bbox"]
    start = max(0, y - h)
    gray = cv2.cvtColor(rgb[start:], cv2.COLOR_RGB2GRAY)
    lightness = np.median(gray, axis=1)
    cut, _ = otsu_threshold_and_eta(lightness)
    rules = np.flatnonzero(lightness < cut)
    if not len(rules):
        return records
    top = int(rules[-1]) + 1
    if top < y - start or top >= y + h - start or top == len(gray):
        return records
    paper = gray[top:]
    paper_cut, _ = otsu_threshold_and_eta(paper)
    core = paper <= np.ceil(paper_cut)
    _, _, shapes, _ = cv2.connectedComponentsWithStats(core.astype(np.uint8), connectivity=8)
    shapes = shapes[1:]
    glyphs = shapes[(shapes[:, 3] >= shapes[:, 2]) & (shapes[:, 3] > 1)]
    if not len(glyphs):
        return records
    q1, em, q3 = np.quantile(glyphs[:, 3], [.25, .5, .75])
    tall = shapes[(shapes[:, 3] > q3 + 1.5 * (q3-q1)) & (shapes[:, 1] < em / 2)
                  & (shapes[:, 2] < 3 * shapes[:, 3])]
    if not len(tall):
        return records
    upper = gray[max(0, top - int(np.ceil(np.median(tall[:, 3])))):top].astype(np.float32)
    edges = np.quantile(np.abs(np.diff(upper, axis=1)), .25, axis=0)
    low, high = np.quantile(edges, [.25, .75])
    sigma = max(estimate_noise_sigma(upper), 1 / np.sqrt(12))
    fence = max(high + 3 * (high-low), sigma * np.sqrt(2 * np.log(upper.size)))
    leftmost = np.flatnonzero(edges > fence)
    body_width = float(np.median(glyphs[:, 2]))
    symbols: list[tuple[int, int]] = []
    for x, _, w, _, _ in sorted(tall.tolist()):
        if symbols and x <= symbols[-1][1] + em:
            left, right = symbols[-1]
            symbols[-1] = (left, max(right, x+w))
        else:
            symbols.append((x, x+w))
    anchors = []
    backdrop = np.median(upper, axis=0)
    for left, right in symbols:
        frame = leftmost[np.abs(leftmost-left) <= em]
        if frame.size:
            rim = np.unique(np.r_[frame, frame+1])
            rim = rim[(rim > 0) & (rim < left) & (rim < width-1)]
            trough = rim[(backdrop[rim] <= backdrop[rim-1]) & (backdrop[rim] < backdrop[rim+1])]
            # When the strong core skips a weak outer edge, keep the ruled
            # column with the numeral. A one-pixel mismatch is quantization.
            boundary = int(trough[-1]) if len(trough) else left
            anchors.append((boundary if left-boundary > 1 else left, right))
    if len(anchors) < 3:
        return records

    margin_top = start + top
    observed = [
        region for region in candidates
        if any(by+bh/2 >= margin_top-em/2 for _, by, _, bh in region["column_boxes"])
    ]
    observed_lines = [line for region in observed for line in region["column_boxes"]]
    detections = [poly for region in observed for poly in region.get("detector_polygons", [])]
    template = dict(template, detector_polygons=detections)
    parts = []
    for (_, ordinal_end), (panel_end, _) in zip(anchors, [*anchors[1:], (width, width)]):
        if panel_end - ordinal_end <= em:
            return records
        # A wide printed number can have weak disconnected serifs. Leave its
        # outer fringe to the paper when a nearby low-density column exists.
        projection = core[:, ordinal_end:panel_end].sum(axis=0)
        occupied = projection[projection > 0]
        if not len(occupied):
            return records
        fringe = projection[:int(np.ceil(body_width))]
        gutter_end = np.flatnonzero(fringe < np.quantile(occupied, .25))
        left = ordinal_end + (int(gutter_end[0]) if len(gutter_end) else 0)
        local = paper[:, left:panel_end]
        local_core = core[:, left:panel_end]
        ruled = cv2.morphologyEx(
            local_core.astype(np.uint8), cv2.MORPH_OPEN,
            np.ones((1, 2 * int(np.ceil(em)) + 1), np.uint8),
        )
        rule_rim = cv2.dilate(ruled, np.ones((3, 3), np.uint8)) > 0
        local_core = local_core & ~rule_rim
        rows = paper_source_rows(local_core, (left, margin_top), 1, 2 * em, stabilize_density=True)
        if not rows:
            occupancy = local_core.sum(axis=1)
            cutoff, _ = otsu_threshold_and_eta(occupancy)
            ys, xs = np.nonzero(local_core & (occupancy > cutoff)[:, None])
            if not len(ys) or np.ptp(ys) + 1 > em + (q3-q1):
                return records
            rows = [[left+int(xs.min()), margin_top+int(ys.min()), int(np.ptp(xs))+1, int(np.ptp(ys))+1]]
        ordinary = float(np.median([row[3] for row in rows]))
        if ordinary > 2 * em:
            return records
        for rx, ry, rw, rh in rows:
            seen = np.zeros(rw, dtype=bool)
            for bx, by, bw, bh in observed_lines:
                if min(ry+rh, by+bh) - max(ry, by) <= 0:
                    continue
                a, b = max(rx, bx), min(rx+rw, bx+bw)
                if a < b:
                    seen[a-rx:b-rx] = True
            if seen.mean() <= .5:
                return records
        first = min(row[1] for row in rows)
        last = max(row[1]+row[3] for row in rows)
        # The paper receiver stops at the next number and before panel rules,
        # including rules which sit a little lower in an uneven scan.
        domain = np.zeros_like(local_core)
        domain[first-margin_top:last-margin_top, :] = True
        domain &= ~rule_rim
        core_here = local_core & domain
        paper_values = local[domain & (local >= paper_cut)]
        if not len(paper_values):
            return records
        local_sigma = max(estimate_noise_sigma(local[domain.any(axis=1)]), 1 / np.sqrt(12))
        paper_fence = np.quantile(paper_values, .25) - local_sigma * np.sqrt(2 * np.log(local.size))
        scan = max(1, scan_detail_scale(local.astype(np.float32)))
        ink = core_here | (domain & (local < paper_fence) & (distance_transform_edt(~core_here) <= scan))
        parts.append(_caption_record(
            template, [left, first, panel_end-left, last-first], rows,
            ink[first-margin_top:last-margin_top].astype(np.uint8),
            (left, margin_top, domain.astype(np.uint8)), f"0:{margin_top}", True,
        ))

    result = []
    detached = []
    replaced = 0
    for region in records:
        if id(region) not in candidate_ids:
            result.append(region)
            continue
        lines = region["column_boxes"]
        intersects_footer = any(
            by + bh > margin_top and any(
                bx < part["bbox"][0] + part["bbox"][2] and bx+bw > part["bbox"][0] for part in parts
            ) for bx, by, bw, bh in lines
        )
        if not intersects_footer:
            result.append(region)
            continue
        replaced += 1
        # Preserve independently detected lettering in the illustration
        # above the rule, even if the OCR grouped it with the footer.
        indices = [i for i, (_, by, _, bh) in enumerate(lines) if by+bh/2 < margin_top-em/2]
        if indices:
            if any(lines[i][1] + lines[i][3] > margin_top for i in indices):
                return records
            detached.append(_detached_caption_tracks(region, indices))
    return [*result, *detached, *parts] if replaced else records


def _clip_detectors(region: dict, box: list[int]) -> list[list[list[float]]]:
    x, y, w, h = box
    owner = np.float32([[x, y], [x+w, y], [x+w, y+h], [x, y+h]])
    clipped = []
    for vertices in region.get("detector_polygons", []):
        area, polygon = cv2.intersectConvexConvex(cv2.convexHull(np.float32(vertices)), owner)
        if area > 0:
            clipped.append(polygon[:, 0].tolist())
    return clipped


def _caption_record(region: dict, box: list[int], rows: list[list[int]], ink: np.ndarray,
                    support: tuple[int, int, np.ndarray], group: str, protected_ordinal: bool) -> dict:
    x, y, w, h = box
    return dict(
        region, bbox=box, polygon=[[x, y], [x+w, y], [x+w, y+h], [x, y+h]],
        source_text="", ruby_pairs=[], column_boxes=rows,
        line_polygons=[[[a, b], [a+c, b], [a+c, b+d], [a, b+d]] for a, b, c, d in rows],
        detector_polygons=_clip_detectors(region, box),
        col_scale_px=float(np.median([row[3] for row in rows])),
        spine_points=[], ink_mask_roi=ink, paper_substrate=support, scanned_caption=True,
        caption_group=group, protected_caption_ordinal=protected_ordinal,
    )


def _detached_caption_tracks(region: dict, indices: list[int]) -> dict:
    lines = [region["column_boxes"][i] for i in indices]
    first = min(x for x, _, _, _ in lines)
    top = min(y for _, y, _, _ in lines)
    right = max(x+w for x, _, w, _ in lines)
    bottom = max(y+h for _, y, _, h in lines)
    ox, oy, _, _ = region["bbox"]
    box = [first, top, right-first, bottom-top]
    observed = region["ink_mask_roi"][top-oy:bottom-oy, first-ox:right-ox]
    return dict(
        region, bbox=box, polygon=[[first, top], [right, top], [right, bottom], [first, bottom]],
        source_text="", ruby_pairs=[], spine_points=[], column_boxes=lines,
        line_polygons=[region["line_polygons"][i] for i in indices],
        detector_polygons=_clip_detectors(region, box), ink_mask_roi=observed.copy(),
    )


def _paper_ink(
    rgb: np.ndarray, contour: np.ndarray, line: np.ndarray, scale: float,
) -> tuple[np.ndarray, np.ndarray] | None:
    shape = rgb.shape[:2]
    paper = cv2.drawContours(np.zeros(shape, np.uint8), [contour], 0, 1, cv2.FILLED)
    safe = distance_transform_edt(paper) > 2 * scale
    y0, y1 = line[:, 1].min(), line[:, 1].max()
    rows = np.arange(shape[0])[:, None]
    upper = safe & (rows < y0 - scale)
    lower = safe & (rows > y1 + scale)
    if not upper.any() or not lower.any():
        return None
    columns = np.arange(shape[1])
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)

    def paper_levels(samples: np.ndarray) -> np.ndarray:
        supported = columns[samples.any(axis=0)]
        levels = [np.quantile(gray[:, x][samples[:, x]], .75) for x in supported]
        return median_filter(np.interp(columns, supported, levels), size=2 * int(np.ceil(scale)) + 1)

    fraction = np.clip((rows - y0) / (y1 - y0), 0, 1)
    residual = (1 - fraction) * paper_levels(upper) + fraction * paper_levels(lower) - gray
    observed = upper | lower
    normal = float(np.median(residual[observed]))
    noise = max(estimate_noise_sigma(gray), 1 / np.sqrt(12))
    line_mask = cv2.fillConvexPoly(np.zeros(shape, np.uint8), np.rint(line).astype(np.int32), 1)
    candidate = safe & (distance_transform_edt(line_mask == 0) <= 2 * scale)
    if not candidate.any():
        return None
    middle, _ = otsu_threshold_and_eta(residual[candidate])
    # Require the ink core to exceed the observed excursions on both sides.
    if middle <= np.quantile(residual[observed], .95):
        return None
    fringe = candidate & (residual > normal + 2 * noise)
    core = fringe & (residual > middle)
    if not core.any():
        return None
    _, components = cv2.connectedComponents(fringe.astype(np.uint8), connectivity=8)
    return np.isin(components, np.unique(components[core])), safe


def paper_source_rows(
    ink: np.ndarray, origin: tuple[int, int], scan_scale: float, ordinary_height: float,
    *, stabilize_density: bool = False,
) -> list[list[int]]:
    """Split a dense paper caption using the row projection of its recovered ink."""
    projection = ink.sum(axis=1)
    # Square-root counts prevent a short last line from being compared only
    # with the much higher density of the preceding full-width lines.
    density = np.sqrt(projection) if stabilize_density else projection
    threshold, _ = otsu_threshold_and_eta(density)
    active = density > threshold
    edges = np.diff(np.r_[False, active, False].astype(np.int8))
    starts = np.flatnonzero(edges == 1)
    ends = np.flatnonzero(edges == -1)
    tall = ends - starts > scan_scale
    starts, ends = starts[tall], ends[tall]
    if starts.size < 2 or float(np.median(ends - starts)) > ordinary_height:
        return []
    centers = (starts + ends - 1) / 2
    pitches = np.diff(centers)
    if pitches.min() <= scan_scale:
        return []
    separators = [end + int(np.argmin(projection[end:next_start])) for end, next_start in zip(ends, starts[1:])]
    # Punctuation and ascenders in the valleys remain owned by their closest
    # row. The measured line pitch also isolates nearby decorations.
    bounds = [max(0, int(np.floor(centers[0] - pitches[0]/2))),
              *separators,
              min(len(projection), int(np.ceil(centers[-1] + pitches[-1]/2)) + 1)]
    ox, oy = origin
    rows = []
    for start, stop in zip(bounds, bounds[1:]):
        top, bottom = int(start), int(stop)
        mids, cols = np.nonzero(ink[top:bottom])
        if not len(cols):
            continue
        left, right = int(cols.min()), int(cols.max()) + 1
        first, last = top + int(mids.min()), top + int(mids.max()) + 1
        if right - left <= last - first:
            return []
        rows.append([ox+left, oy+first, right-left, last-first])
    return rows


def _dense_paper_fringe(
    rgb: np.ndarray, ink: np.ndarray, substrate: np.ndarray,
    rows: list[list[int]], origin: tuple[int, int], scan_scale: float,
) -> np.ndarray:
    domain = np.zeros_like(ink, dtype=bool)
    ox, oy = origin
    for x, y, w, h in rows:
        domain[y-oy:y-oy+h, x-ox:x-ox+w] = True
    domain &= substrate > 0
    distance = distance_transform_edt(~ink.astype(bool))
    known = domain & (distance > scan_scale)
    if np.count_nonzero(known) < np.pi * scan_scale**2 / 0.05:
        return ink

    center = np.median(rgb[known], axis=0)
    noise = estimate_substrate_noise(rgb, known)
    deviation = substrate_squared_distance(rgb, center, noise)
    # Bright paper supplies the central mode even if the farther collar still
    # contains a few faint printed edges from the same small caption.
    if np.median(deviation[known]) > chi2.ppf(0.5, 3):
        return ink
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    candidates = (domain & (distance <= scan_scale) & (distance > 0)
                  & (gray < np.quantile(gray[known], 0.25)) & (deviation > chi2.isf(0.05, 3)))
    count, labels = cv2.connectedComponents((ink | candidates).astype(np.uint8), connectivity=8)
    owned = np.bincount(labels[ink > 0], minlength=count) > 0
    return ink | (candidates & owned[labels])


def recover_paper_lettering(
    rgb: np.ndarray,
    native_lines: list[np.ndarray],
    detect: Callable[[np.ndarray], list[np.ndarray]],
) -> list[dict]:
    """Find display lettering corroborated by a closed paper contour."""
    if not native_lines:
        return []
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    linear = gray.astype(np.float32)
    scale = scan_detail_scale(linear)
    if scale == 0:
        return []
    observed_heights = [min(cv2.minAreaRect(line.astype(np.float32))[1]) for line in native_lines]
    ordinary_height = np.quantile(observed_heights, .75)
    edges_image = cv2.GaussianBlur(gray, (0, 0), scale / 2)
    gradient = np.hypot(cv2.Sobel(edges_image, cv2.CV_32F, 1, 0), cv2.Sobel(edges_image, cv2.CV_32F, 0, 1))
    cutoff, _ = otsu_threshold_and_eta(gradient)
    edges = cv2.Canny(edges_image, float(np.median(gradient)), cutoff, L2gradient=True)
    contours, _ = cv2.findContours(edges, cv2.RETR_LIST, cv2.CHAIN_APPROX_SIMPLE)
    surfaces = []
    for contour in contours:
        x, y, w, h = cv2.boundingRect(contour)
        if w <= h or h <= ordinary_height:
            continue
        area = cv2.contourArea(contour)
        if area > w * h / 2:
            surfaces.append((area, (x, y, w, h), contour))
    if not surfaces:
        return []
    detail = cv2.GaussianBlur(linear, (0, 0), scale) - linear
    white = float(np.quantile(detail, .99))
    if white <= 0:
        return []
    enhanced = np.uint8(np.clip(255 * (1 - detail / white), 0, 255))
    results = []
    for line in detect(enhanced):
        line = np.asarray(line, dtype=np.float32)
        x, y, w, h = cv2.boundingRect(line)
        if w <= h or h <= ordinary_height:
            continue
        enclosing = []
        for area, rect, contour in surfaces:
            sx, sy, sw, sh = rect
            if not (sx <= x and sy <= y and sx+sw >= x+w and sy+sh >= y+h and sh <= 2*h and sw <= w+2*h):
                continue
            hull = cv2.convexHull(contour.astype(np.float32))
            overlap, _ = cv2.intersectConvexConvex(hull, line)
            if overlap > .75 * cv2.contourArea(line):
                enclosing.append((area, rect, contour))
        if not enclosing:
            continue
        _, (sx, sy, sw, sh), contour = min(enclosing, key=lambda surface: surface[0])
        origin = np.array([sx, sy], dtype=np.int32)
        evidence = _paper_ink(rgb[sy:sy+sh, sx:sx+sw], contour-origin, line-origin, scale)
        if evidence is None:
            continue
        mask, substrate = evidence
        yy, xx = np.nonzero(mask)
        x0, x1 = min(x, sx + int(xx.min())), max(x + w, sx + int(xx.max()) + 1)
        y0, y1 = min(y, sy + int(yy.min())), max(y + h, sy + int(yy.max()) + 1)
        ink = mask[y0-sy:y1-sy, x0-sx:x1-sx].astype(np.uint8)
        source_rows = paper_source_rows(ink, (x0, y0), scale, ordinary_height)
        if len(source_rows) > 1:
            ink = _dense_paper_fringe(
                rgb[y0:y1, x0:x1], ink, substrate[y0-sy:y1-sy, x0-sx:x1-sx],
                source_rows, (x0, y0), scale,
            )
        source_quads = [
            [[rx, ry], [rx+rw-1, ry], [rx+rw-1, ry+rh-1], [rx, ry+rh-1]]
            for rx, ry, rw, rh in source_rows
        ]
        results.append({
            "bbox": [x0, y0, x1-x0, y1-y0],
            "polygon": line.tolist(),
            "orientation": "horizontal",
            "source_text": "",
            "ruby_pairs": [],
            "spine_points": [],
            "ocr_entropy": 0.0,
            "sparse_text_evidence": True,
            "ink_mask_roi": ink,
            "paper_substrate": (sx, sy, substrate.astype(np.uint8)),
            "detector_polygons": [line.tolist()],
            "column_boxes": source_rows or [[x, y, w, h]],
            "line_polygons": source_quads or [line.tolist()],
            "col_scale_px": float(np.median([row[3] for row in source_rows])) if source_rows else float(h),
        })
    return results


def _colour_ink(
    lab: np.ndarray, line: slice, observed: np.ndarray, scale: float,
) -> tuple[np.ndarray, np.ndarray] | None:
    """Use paper witnessed around an existing line to recover distinct darker pigments."""
    within = lab[:, line]
    luminance, _ = otsu_threshold_and_eta(within[:, :, 0])
    bright = within[within[:, :, 0] > luminance]
    dark = within[within[:, :, 0] <= luminance]
    if not bright.size or not dark.size:
        return None
    step = 100 / 255
    center = np.median(bright, axis=0)
    scale_lab = np.maximum(np.quantile(np.abs(bright-center), .75, axis=0) / ndtri(.875), step)
    contrast = (np.median(dark, axis=0) - center) / scale_lab
    if float(contrast[1:] @ contrast[1:]) <= chi2.isf(.01, 2):
        return None
    # Exclude the chroma mixture's ink side before estimating the paper envelope.
    chroma_axis = contrast[1:] / np.linalg.norm(contrast[1:])
    projection = ((bright[:, 1:] - center[1:]) / scale_lab[1:]) @ chroma_axis
    center = np.median(bright[projection <= np.median(projection)], axis=0)
    scale_lab = np.maximum(np.quantile(np.abs(bright-center), .75, axis=0) / ndtri(.875), step)
    deviation = np.linalg.norm((lab-center) / scale_lab, axis=2)
    sample = deviation[:, line][within[:, :, 0] > luminance]
    paper_like = deviation <= np.quantile(sample, .95)
    number, labels, stats, _ = cv2.connectedComponentsWithStats(paper_like.astype(np.uint8), connectivity=8)
    if number <= 1:
        return None
    weights = np.bincount(labels[:, line].ravel(), minlength=number)
    weights[0] = 0
    best = int(np.argmax(weights))
    x, y, w, h, _ = stats[best]
    window_height, window_width = observed.shape
    # Refuse a mode that continues past the search window or spans only a fragment of the line.
    line_width = within.shape[1]
    if x == 0 or x+w == window_width or w < line_width / 2 or h <= window_height / 2:
        return None
    yy, xx = np.nonzero(labels == best)
    hull = cv2.convexHull(np.column_stack((xx, yy)).astype(np.int32))
    paper = cv2.fillConvexPoly(np.zeros(observed.shape, np.uint8), hull, 1) > 0
    wall_distance = distance_transform_edt(np.pad(paper, 1))[1:-1, 1:-1]
    safe = wall_distance > scale
    core = safe & (lab[:, :, 0] < luminance)
    if not core.any() or np.count_nonzero(observed & core) <= np.count_nonzero(observed & ~paper):
        return None
    weak = safe & (lab[:, :, 0] < np.quantile(bright[:, 0], .25)) & (deviation > np.quantile(sample, .9))
    _, pigment = cv2.connectedComponents((core | weak).astype(np.uint8), connectivity=8)
    support = pigment[core & (wall_distance > 2 * scale)]
    if not support.size:
        return None
    return np.isin(pigment, np.unique(support)), safe


def recover_colour_lettering(rgb: np.ndarray, regions: list[dict], native_lines: list[np.ndarray]) -> None:
    """Complete large native lines over coloured print substrates."""
    if not native_lines:
        return
    heights = [min(cv2.minAreaRect(line.astype(np.float32))[1]) for line in native_lines]
    q1, q3 = np.quantile(heights, [.25, .75])
    ordinary = q3 + 1.5 * (q3 - q1)
    candidates = [
        region for region in regions
        if region["orientation"] == "horizontal"
        and region.get("paper_substrate") is None
        and region.get("ink_mask_roi") is not None
        and region["col_scale_px"] > ordinary
        and region["bbox"][2] > region["bbox"][3]
    ]
    if not candidates:
        return
    scale = scan_detail_scale(cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY).astype(np.float32))
    if scale == 0:
        return
    for region in candidates:
        x, y, w, h = region["bbox"]
        left, right = max(0, x-2*h), min(rgb.shape[1], x+w+2*h)
        crop = rgb[y:y+h, left:right]
        line = slice(x-left, x-left+w)
        lab = cv2.cvtColor(crop.astype(np.float32)/255, cv2.COLOR_RGB2LAB)
        observed = np.zeros(crop.shape[:2], dtype=bool)
        observed[:, line] = region["ink_mask_roi"] > 0
        evidence = _colour_ink(lab, line, observed, scale)
        if evidence is None:
            continue
        ink, substrate = evidence
        yy, xx = np.nonzero(ink)
        if xx.size == 0:
            continue
        first, last = int(xx.min()), int(xx.max()) + 1
        top, bottom = int(yy.min()), int(yy.max()) + 1
        def quadrilateral(x0: int, y0: int, x1: int, y1: int) -> list[list[int]]:
            return [[x0, y0], [x1-1, y0], [x1-1, y1-1], [x0, y1-1]]

        rect = quadrilateral(left+first, y+top, left+last, y+bottom)
        # Keep independently detected small words as separate OCR crops when
        # a measured interword gap separates them from larger display type.
        cuts = _source_word_cuts(ink, left, region["line_polygons"], first, last)
        line_polygons, column_boxes = [], []
        for start, end in zip(cuts, cuts[1:]):
            rows, cols = np.nonzero(ink[:, start:end])
            if rows.size:
                x0, x1 = left+start+int(cols.min()), left+start+int(cols.max())+1
                y0, y1 = y+int(rows.min()), y+int(rows.max())+1
                if len(cuts) > 2:
                    center = (x0+x1) / 2
                    anchors = [np.asarray(poly) for poly in region["detector_polygons"]]
                    nearest = min(anchors, key=lambda poly: abs(float(np.mean(poly[:, 0])) - center))
                    y0 = max(y0, int(np.floor(nearest[:, 1].min() - scale)))
                    y1 = min(y1, int(np.ceil(nearest[:, 1].max() + scale)))
                    if y1 <= y0:
                        y0, y1 = y+int(rows.min()), y+int(rows.max())+1
                line_polygons.append(quadrilateral(x0, y0, x1, y1))
                column_boxes.append([x0, y0, x1-x0, y1-y0])
        recovered_rows = paper_source_rows(ink, (left, y), scale, ordinary)
        if len(recovered_rows) > 1:
            column_boxes = recovered_rows
            line_polygons = [quadrilateral(rx, ry, rx+rw, ry+rh) for rx, ry, rw, rh in recovered_rows]
            ink = _dense_paper_fringe(crop, ink, substrate, recovered_rows, (left, y), scale)
        region.update(
            bbox=[left+first, y+top, last-first, bottom-top],
            polygon=rect,
            column_boxes=column_boxes,
            line_polygons=line_polygons,
            ink_mask_roi=ink[top:bottom, first:last].astype(np.uint8),
            paper_substrate=(left, y, substrate.astype(np.uint8)),
            sparse_text_evidence=True,
        )
        if len(recovered_rows) > 1:
            region["col_scale_px"] = float(np.median([row[3] for row in recovered_rows]))


def _source_word_cuts(
    ink: np.ndarray, left: int, polygons: list, first: int, last: int,
) -> list[int]:
    bounds = sorted(
        (float(poly[:, 0].min()) - left, float(poly[:, 0].max()) - left)
        for poly in map(np.asarray, polygons)
    )
    projection = ink.sum(axis=0)
    cuts = {first, last}
    for (ax0, ax1), (bx0, bx1) in zip(bounds, bounds[1:]):
        # Check between the near edges, even if the detector padded the
        # two words enough to overlap. Bound the search by their centers.
        start = max(first+1, int(np.ceil((ax0+ax1)/2)))
        end = min(last, int(np.floor((bx0+bx1)/2))+1)
        if start >= end:
            continue
        blank = np.flatnonzero(projection[start:end] == 0) + start
        if blank.size:
            cuts.add(int(blank[np.argmin(np.abs(blank - (ax1+bx0)/2))]))
    return sorted(cuts)
