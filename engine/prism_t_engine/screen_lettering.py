"""Read dark lettering printed over a regular dot screen in the original artwork."""
from __future__ import annotations

import cv2
import numpy as np
from scipy.spatial import cKDTree

from .restoration import SPECTRAL_FALSE_ALARM, fisher_g_survival


def _screen_domains(gray):
    _, dark = cv2.threshold(gray, 0, 1, cv2.THRESH_BINARY_INV | cv2.THRESH_OTSU)
    _, labels, stats, centers = cv2.connectedComponentsWithStats(dark)
    w, h, area = stats[:, 2:].T
    ids = np.flatnonzero((area > 1) & (np.maximum(w, h) <= 2 * np.minimum(w, h)))
    ids = ids[ids != 0]
    # Two opposite pairs from the eight nearest neighbours identify interior
    # lattice samples, even when lettering obscures part of the screen.
    if len(ids) < 9:
        return
    tree = cKDTree(centers[ids])
    support = np.zeros(gray.shape, np.uint8)
    seeds, pitches = [], []
    for group in np.array_split(ids, (len(ids) + 2047) // 2048):
        distances, neighbors = tree.query(centers[group], k=9)
        near = ids[neighbors[:, 1:]]
        vectors = centers[near] - centers[group, None]
        diameter = np.sqrt(area[group])
        similar = ((area[near] * 2 >= area[group, None]) & (area[near] <= 2 * area[group, None])
                   & (distances[:, 1:] < 4 * diameter[:, None]))
        error = np.linalg.norm(vectors[:, :, None] + vectors[:, None, :], axis=-1)
        opposite = (error < diameter[:, None, None] / 2) & similar[:, :, None] & similar[:, None, :]
        matched = opposite.any(axis=2)
        for row in np.flatnonzero(matched.sum(axis=1) >= 4):
            pitch = float(np.min(distances[row, 1:][matched[row]]))
            seed = group[row]
            cv2.circle(support, tuple(np.rint(centers[seed]).astype(int)), int(np.ceil(pitch)), 1, -1)
            seeds.append(seed)
            pitches.append(pitch)
    if not seeds:
        return
    count, domains, boxes, _ = cv2.connectedComponentsWithStats(support)
    seeds = np.asarray(seeds)
    pitches = np.asarray(pitches)
    points = np.rint(centers[seeds]).astype(int)
    membership = domains[points[:, 1], points[:, 0]]
    for i in range(1, count):
        members = membership == i
        if members.sum() < 9:
            continue
        pitch = float(np.median(pitches[members]))
        x, y, width, height = boxes[i, :4]
        if min(width, height) < 2 * pitch:
            continue
        local = gray[y:y+height, x:x+width].astype(np.float32)
        residual = local - cv2.GaussianBlur(local, (0, 0), pitch)
        power = abs(np.fft.rfft2(residual * np.outer(np.hanning(height), np.hanning(width)))) ** 2
        frequency = np.hypot(np.fft.fftfreq(height)[:, None], np.fft.rfftfreq(width)[None, :])
        band = (frequency >= .5 / pitch) & (frequency <= np.sqrt(2) / pitch)
        total = float(power.sum() - power[0, 0])
        if total <= 0 or not band.any() or fisher_g_survival(float(power[band].max()/total), power.size-1) > SPECTRAL_FALSE_ALARM:
            continue
        pad = int(np.ceil(pitch))
        x0, y0 = max(0, x-pad), max(0, y-pad)
        x1, y1 = min(gray.shape[1], x+width+pad), min(gray.shape[0], y+height+pad)
        yield x0, y0, x1, y1, seeds[members], labels, stats


def _dot_area_limit(dots, stats):
    sizes = stats[dots, cv2.CC_STAT_AREA]
    q1, q3 = np.quantile(sizes, [.25, .75])
    return max(sizes.max(), q3 + 1.5 * (q3 - q1))


def exclude_screen_dots(ink: np.ndarray) -> None:
    """Remove lattice components in-place from a proposed manual erasure."""
    for x0, y0, x1, y1, dots, labels, stats in _screen_domains((~ink).astype(np.uint8) * 255):
        local = labels[y0:y1, x0:x1]
        ink[y0:y1, x0:x1] &= stats[local, cv2.CC_STAT_AREA] > _dot_area_limit(dots, stats)


def recover_screen_lettering(rgb, known, detect):
    """Propose word polygons on a descreened view and measure ink on raw pixels."""
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    records = []
    observed = [cv2.convexHull(np.asarray(r["polygon"], np.float32)) for r in known if len(r["polygon"]) >= 3]
    for x0, y0, x1, y1, dots, labels, stats in _screen_domains(gray):
        local = labels[y0:y1, x0:x1]
        max_dot = _dot_area_limit(dots, stats)
        screen_hull = cv2.convexHull((stats[dots, :2] + stats[dots, 2:4] / 2).astype(np.float32))
        ink = (local != 0) & (stats[local, cv2.CC_STAT_AREA] > max_dot)
        if not ink.any():
            continue
        if observed:
            known_mask = np.zeros(ink.shape, np.uint8)
            offset = np.array([x0, y0], np.float32)
            for hull in observed:
                cv2.fillConvexPoly(known_mask, np.rint(hull - offset).astype(np.int32), 1)
            if not np.any(ink & (known_mask == 0)):
                continue
        # A binary view removes dot fringes as well as their interiors. Only
        # the detector sees this view. Its output is mapped back to raw ink.
        view = np.where(ink, 0, 255).astype(np.uint8)
        for poly in detect(view):
            poly = np.asarray(poly, np.float32)
            page_poly = poly + np.array([x0, y0], np.float32)
            area = cv2.contourArea(poly)
            if cv2.pointPolygonTest(screen_hull, tuple(map(float, page_poly.mean(axis=0))), False) < 0:
                continue
            if area <= 0 or any(cv2.intersectConvexConvex(page_poly, hull)[0] > min(area, cv2.contourArea(hull)) / 2
                                for hull in observed):
                continue
            mask = np.zeros(view.shape, np.uint8)
            cv2.fillPoly(mask, [np.rint(poly).astype(np.int32)], 1)
            ids, inside = np.unique(local[ink & (mask > 0)], return_counts=True)
            owned = ids[inside > stats[ids, cv2.CC_STAT_AREA] / 2]
            if not len(owned):
                continue
            strokes = np.isin(local, owned).astype(np.uint8)
            x, y, w, h = cv2.boundingRect(strokes)
            box = [x0+x, y0+y, w, h]
            polygon = cv2.boxPoints(cv2.minAreaRect(cv2.findNonZero(strokes))) + [x0, y0]
            observed.append(polygon.astype(np.float32))
            records.append(dict(bbox=box, polygon=polygon.tolist(), orientation="horizontal" if w >= h else "vertical",
                                source_text="", ruby_pairs=[], spine_points=[], ocr_entropy=0.,
                                sparse_text_evidence=True, detached_ink_measured=True,
                                ink_mask_roi=strokes[y:y+h, x:x+w], column_boxes=[box],
                                line_polygons=[polygon.tolist()], col_scale_px=float(min(w, h))))
    return records
