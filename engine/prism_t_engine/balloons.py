"""Source-track geometry shared by dialogue detection and reflow."""
from __future__ import annotations

from dataclasses import dataclass

import cv2
import numpy as np


@dataclass(frozen=True)
class BalloonSplit:
    axis: int  # x = 0, y = 1
    cut: int   # first coordinate in the high half, in the same space as the boxes
    low: tuple[int, ...]
    high: tuple[int, ...]
    gap: float

    def groups(self, rtl: bool):
        return (self.high, self.low) if self.axis == 0 and rtl else (self.low, self.high)


def dialogue_split(boxes, vertical: bool, mask: np.ndarray, origin=(0, 0)) -> BalloonSplit | None:
    """Find a paragraph break supported by both tracks and balloon shape.

    A cloud can have a single distance maximum despite two printed groups.
    Measure gaps in units of local track thickness, and compare them with
    the other gaps. A narrow join needs an actual indentation or stagger.
    """
    if len(boxes) < 2 or any(len(b) != 4 for b in boxes):
        return None
    rects = np.asarray(boxes, float)
    if np.any(rects[:, 2:] <= 0):
        return None
    cross = 0 if vertical else 1
    thickness = rects[:, cross + 2]
    em = float(np.median(thickness))
    centers = rects[:, :2] + rects[:, 2:] / 2
    best, score = None, 0.0
    hull = None
    for axis in (cross, 1 - cross):
        order = np.argsort(centers[:, axis], kind="stable")
        start = rects[order, axis]
        ends = np.maximum.accumulate(start + rects[order, axis + 2])[:-1]
        starts = np.minimum.accumulate(start[::-1])[::-1][1:]
        gaps = starts - ends
        j = int(np.argmax(gaps))
        gap = gaps[j]
        if gap < -em / 2:
            continue
        left, right = order[:j+1], order[j+1:]
        # Ignore side dots, ruby and small emphasis fragments.
        if any(np.max(thickness[g]) < em / 2 or np.max(rects[g, 3-cross]) < em for g in (left, right)):
            continue
        cut = int(round((ends[j] + starts[j]) / 2))
        lo, hi = centers[left, axis].max(), centers[right, axis].min()
        if not lo < cut < hi:
            continue
        other = np.delete(gaps, j)
        if other.size:
            q1, q3 = np.quantile(other, [.25, .75])
            if gap <= q3 + 1.5 * (q3 - q1):
                continue
        # The convex hull only measures the notch. Never use it as a drawing mask.
        if hull is None:
            contours, _ = cv2.findContours(mask.astype(np.uint8), cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
            if not contours:
                return None
            hull = cv2.fillConvexPoly(np.zeros(mask.shape, np.uint8), cv2.convexHull(np.vstack(contours)), 1)
        a = max(0, int(np.floor(lo)) - origin[axis])
        b = min(mask.shape[1-axis], int(np.ceil(hi)) - origin[axis])
        if a >= b:
            continue
        widths = np.count_nonzero(mask, axis=axis)
        notch = (hull.sum(axis=axis).astype(float) - widths)[a:b].max()
        stagger = abs(np.median(centers[left, 1-axis]) - np.median(centers[right, 1-axis]))
        if axis == cross:
            # A normal paragraph can have ragged ends; do not infer a second
            # speaker from raggedness alone or from a cloud's scalloped rim.
            separate = gap >= em or (gap >= em / 2 and (stagger >= em or notch >= em / 2))
        else:
            # On the writing axis, a normal space between words is not a break.
            separate = (gap >= em and notch >= em / 2) or (notch >= em and hi - lo >= 2 * em)
        if not separate:
            continue
        strength = gap / em + (axis == cross)
        if best is None or strength > score:
            low = tuple(sorted(int(i) for i in left))
            high = tuple(sorted(int(i) for i in right))
            best, score = BalloonSplit(axis, cut, low, high, float(gap)), strength
    return best


def partition_enclosure(polygon, boxes, vertical: bool):
    """Return disjoint interior contours and the indices of their printed lines."""
    if len(boxes) < 2 or polygon is None or len(polygon) < 3:
        return None
    points = np.rint(polygon).astype(np.int32)
    x, y, w, h = cv2.boundingRect(points)
    mask = np.zeros((h, w), np.uint8)
    cv2.fillPoly(mask, [points - np.int32([x, y])], 1)
    split = dialogue_split(boxes, vertical, mask, (x, y))
    if split is None:
        return None
    coord = np.arange((w, h)[split.axis]) + (x, y)[split.axis]
    low = coord < split.cut
    if split.axis == 1:
        low = low[:, None]
    parts = []
    for side, group in ((low, split.low), (~low, split.high)):
        contours, _ = cv2.findContours(mask & side.astype(np.uint8), cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
        if not contours:
            return None
        contour = max(contours, key=cv2.contourArea)
        centers = [(boxes[i][0] + boxes[i][2]/2 - x, boxes[i][1] + boxes[i][3]/2 - y) for i in group]
        if sum(cv2.pointPolygonTest(contour, pt, False) >= 0 for pt in centers) <= len(group) / 2:
            return None
        poly = (contour[:, 0, :] + [x, y]).astype(float).tolist()
        parts.append((group, poly))
    return split, parts


def split_region(reg: dict, bubble: list, recognize=None):
    """Give each dialogue its own OCR crop, ink, line evidence and interior.

    Never duplicate a whole OCR string, guess a character boundary inside it,
    or detach a ruby from a previously recognized base.
    """
    polygon, kind, tip, direction = bubble
    if kind not in ("speech_oval", "thought_cloud", "shout_spiky") or reg.get("ruby_pairs"):
        return None
    boxes = reg.get("column_boxes") or []
    vertical = reg["orientation"] == "vertical"
    partition = partition_enclosure(polygon, boxes, vertical)
    if partition is None:
        return None
    split, parts = partition
    source = reg.get("source_text", "")
    transcripts = reg.get("line_texts") or source.splitlines()
    x, y, w, h = reg["bbox"]
    if not (x, y)[split.axis] < split.cut < (x+w, y+h)[split.axis]:
        return None
    ink = reg.get("ink_mask_roi")
    if ink is not None and ink.shape != (h, w):
        return None
    result = []
    for side, (group, poly) in enumerate(parts):
        part = dict(reg, dialogue_axis=split.axis, spine_points=[], column_boxes=[boxes[i] for i in group])
        for key in ("line_polygons", "detector_polygons", "line_texts"):
            values = reg.get(key) or []
            part[key] = [values[i] for i in group] if len(values) == len(boxes) else []
        part["source_readings"] = [dict(r, line_index=group.index(r["line_index"]))
                                   for r in reg.get("source_readings", []) if r["line_index"] in group]
        # Restrict each crop at the join; keep the detector's original padding
        # on the other sides and include all owned source pixels.
        start, end = [x, y], [x+w, y+h]
        (start if side else end)[split.axis] = split.cut
        if any(a >= b for a, b in zip(start, end)):
            return None
        if ink is not None:
            sub = ink[start[1]-y:end[1]-y, start[0]-x:end[0]-x]
            if not sub.any():
                return None
            l, t, sw, sh = cv2.boundingRect((sub > 0).astype(np.uint8))
            top = np.minimum([l+start[0], t+start[1]], np.min(np.array(part["column_boxes"])[:, :2], axis=0))
            bottom = np.maximum([l+start[0]+sw, t+start[1]+sh], np.max([np.add(b[:2], b[2:]) for b in part["column_boxes"]], axis=0))
            start = np.maximum(start, top).astype(int).tolist()
            end = np.minimum(end, bottom).astype(int).tolist()
            part["ink_mask_roi"] = ink[start[1]-y:end[1]-y, start[0]-x:end[0]-x].copy()
        x0, y0 = start
        x1, y1 = end
        part["bbox"] = [x0, y0, x1-x0, y1-y0]
        part["polygon"] = [[x0,y0], [x1,y0], [x1,y1], [x0,y1]]
        if source:
            text = ""
            if len(transcripts) == len(boxes):
                rows = [transcripts[i].strip() for i in group]
                # Retain successfully read rows when one track was missed.
                if recognize is not None:
                    for j, i in enumerate(group):
                        if not rows[j]:
                            rows[j], entropy = recognize(boxes[i], vertical)
                            part["ocr_entropy"] = max(part.get("ocr_entropy", 0.0), entropy)
                if all(rows):
                    text = ("" if vertical else " ").join(rows)
                    part["line_texts"] = rows
            if not text and recognize is not None:
                if len(group) > 1 or len(transcripts) != len(boxes):
                    text, part["ocr_entropy"] = recognize(part["bbox"], vertical, whole=True)
                    part["line_texts"] = []
            if not text:
                return None
            part["source_text"] = text
        owns_tail = tip is not None and len(tip) == 2 and (tip[split.axis] >= split.cut) == side
        result.append((part, [poly, kind, tip if owns_tail else None, direction if owns_tail else None]))
    return result
