from __future__ import annotations

import base64
import heapq
import cv2
import numpy as np
from .preprocess import estimate_noise_sigma, otsu_threshold_and_eta
from .schemas import ResolvedFormatProfile


def _split_color_gutter_panels(img_rgb: np.ndarray) -> list[tuple[int, int, int, int]]:
    """Split full-color/gradient pages along uniform horizontal/vertical panel gutters."""
    H, W = img_rgb.shape[:2]
    if H < 32 or W < 32:
        return [(0, 0, W, H)]

    gray = cv2.cvtColor(img_rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)
    sigma_n = estimate_noise_sigma(gray)
    min_gutter_span = max(3, int(round(min(H, W) * 0.005)))
    min_panel_area = 0.025 * float(H * W)

    img_f = img_rgb.astype(np.float32)
    diff_tol = max(2.5 * sigma_n, 2.0)
    std_tol = max(3.5 * sigma_n, 3.0)

    def _active_spans(is_gutter: np.ndarray, total_len: int) -> list[tuple[int, int]]:
        non_g = ~is_gutter
        if not np.any(non_g) or np.all(non_g):
            return [(0, total_len)]
        # Suppress short gutter flickers smaller than min_gutter_span inside active artwork
        pad_g = np.concatenate([[False], is_gutter, [False]])
        gs = np.flatnonzero(pad_g[1:] & ~pad_g[:-1])
        ge = np.flatnonzero(~pad_g[1:] & pad_g[:-1])
        clean_g = is_gutter.copy()
        for s_i, e_i in zip(gs, ge):
            if (e_i - s_i) < min_gutter_span:
                clean_g[s_i:e_i] = False
        active = ~clean_g
        pad_a = np.concatenate([[False], active, [False]])
        starts = np.flatnonzero(pad_a[1:] & ~pad_a[:-1])
        ends = np.flatnonzero(~pad_a[1:] & pad_a[:-1])
        return [(int(s), int(e)) for s, e in zip(starts, ends) if (e - s) >= min_gutter_span]

    row_diff = np.mean(np.abs(np.diff(img_f, axis=1)), axis=(1, 2))
    row_std = np.mean(np.std(img_f, axis=1), axis=1)
    row_gutter = (row_diff <= diff_tol) & (row_std <= std_tol)
    y_bands = _active_spans(row_gutter, H)

    panels: list[tuple[int, int, int, int]] = []
    for y0, y1 in y_bands:
        band = img_f[y0:y1, :, :]
        bh = y1 - y0
        if bh >= 8:
            col_diff = np.mean(np.abs(np.diff(band, axis=0)), axis=(0, 2))
            col_std = np.mean(np.std(band, axis=0), axis=1)
            col_gutter = (col_diff <= diff_tol) & (col_std <= std_tol)
            x_bands = _active_spans(col_gutter, W)
        else:
            x_bands = [(0, W)]
        for x0, x1 in x_bands:
            if float((x1 - x0) * bh) >= min_panel_area:
                panels.append((x0, y0, x1 - x0, bh))

    return panels if len(panels) >= 2 else [(0, 0, W, H)]


def extract_panel_boxes(
    img_rgb: np.ndarray, is_spread: bool = False, gutter_x: int | None = None
) -> list[tuple[int, int, int, int]]:
    """
    Scale-invariant panel frame extraction supporting framed manga/comics and frameless webtoons.
    Returns list of panel bounding boxes (x, y, w, h).
    """
    H, W = img_rgb.shape[:2]
    if is_spread and gutter_x is not None and 0 < gutter_x < W:
        right_panels = extract_panel_boxes(img_rgb[:, gutter_x:], is_spread=False)
        left_panels = extract_panel_boxes(img_rgb[:, :gutter_x], is_spread=False)
        shifted_right = [(x + gutter_x, y, w, h) for (x, y, w, h) in right_panels]
        return shifted_right + left_panels

    gray = cv2.cvtColor(img_rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)
    thresh, eta = otsu_threshold_and_eta(gray)
    if eta < 0.08:
        return _split_color_gutter_panels(img_rgb)

    # Gutter substrate is typically the dominant border intensity (white or black gutter)
    border_pixels = np.concatenate([gray[0, :], gray[-1, :], gray[:, 0], gray[:, -1]])
    gutter_is_bright = float(np.median(border_pixels)) >= thresh
    non_gutter = (gray < thresh) if gutter_is_bright else (gray > thresh)

    # Close thin internal gaps smaller than 0.5% of short edge to keep panel frames unified
    k_sz = max(3, int(round(min(H, W) * 0.006)) | 1)
    closed = cv2.morphologyEx(
        non_gutter.astype(np.uint8), cv2.MORPH_CLOSE, np.ones((k_sz, k_sz), np.uint8)
    )
    cnts, _ = cv2.findContours(closed, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
    page_area = float(H * W)
    panels: list[tuple[int, int, int, int]] = []
    for cnt in cnts:
        x, y, w, h = cv2.boundingRect(cnt)
        if float(w * h) >= 0.025 * page_area:
            panels.append((int(x), int(y), int(w), int(h)))

    if not panels:
        return [(0, 0, W, H)]

    # Suppress nested boxes that are >85% contained inside a larger panel
    panels.sort(key=lambda b: b[2] * b[3], reverse=True)
    kept: list[tuple[int, int, int, int]] = []
    for bx, by, bw, bh in panels:
        inside = False
        for kx, ky, kw, kh in kept:
            ix0, iy0 = max(bx, kx), max(by, ky)
            ix1, iy1 = min(bx + bw, kx + kw), min(by + bh, ky + kh)
            if ix1 > ix0 and iy1 > iy0:
                inter = float((ix1 - ix0) * (iy1 - iy0))
                if inter / float(bw * bh) >= 0.85:
                    inside = True
                    break
        if not inside:
            kept.append((bx, by, bw, bh))

    return kept if kept else [(0, 0, W, H)]


def _topological_order_boxes(
    boxes: list[tuple[float, float, float, float]], rtl: bool
) -> list[int]:
    """
    Order axis-aligned boxes (x0, y0, x1, y1) via a strict 2D spatial precedence DAG:
      - Vertical rule: i precedes j if i lies strictly above j (up to minor overlap fraction)
      - Horizontal rule: when i and j overlap vertically, i precedes j right-to-left (if rtl) or left-to-right
    Cycles from diagonal/burst layouts are broken by dropping minimum-margin precedence edges,
    followed by deterministic Kahn topological sort.
    """
    n = len(boxes)
    if n <= 1:
        return list(range(n))

    edges: list[tuple[float, int, int]] = []  # (strength, u, v) meaning u -> v
    for i in range(n):
        ax0, ay0, ax1, ay1 = boxes[i]
        aw, ah = max(1.0, ax1 - ax0), max(1.0, ay1 - ay0)
        for j in range(i + 1, n):
            bx0, by0, bx1, by1 = boxes[j]
            bw, bh = max(1.0, bx1 - bx0), max(1.0, by1 - by0)

            ov_y = min(ay1, by1) - max(ay0, by0)
            min_h = min(ah, bh)

            if ov_y <= 0.25 * min_h:
                # Clearly separated vertically: upper precedes lower
                if ay0 + 0.5 * ah <= by0 + 0.5 * bh:
                    strength = (by0 - ay1) / min_h + 2.0
                    edges.append((strength, i, j))
                else:
                    strength = (ay0 - by1) / min_h + 2.0
                    edges.append((strength, j, i))
            else:
                # Overlapping vertical band: apply reading-direction horizontal rule
                acx = 0.5 * (ax0 + ax1)
                bcx = 0.5 * (bx0 + bx1)
                min_w = min(aw, bw)
                if rtl:
                    if acx >= bcx:
                        edges.append(((acx - bcx) / min_w + 0.5, i, j))
                    else:
                        edges.append(((bcx - acx) / min_w + 0.5, j, i))
                else:
                    if acx <= bcx:
                        edges.append(((bcx - acx) / min_w + 0.5, i, j))
                    else:
                        edges.append(((acx - bcx) / min_w + 0.5, j, i))

    # Build acyclic DAG greedily from strongest geometric precedence to weakest
    edges.sort(key=lambda e: e[0], reverse=True)
    adj: list[list[int]] = [[] for _ in range(n)]
    indeg = [0] * n

    def reachable(src: int, dst: int) -> bool:
        stack = [src]
        seen = {src}
        while stack:
            curr = stack.pop()
            if curr == dst:
                return True
            for nxt in adj[curr]:
                if nxt not in seen:
                    seen.add(nxt)
                    stack.append(nxt)
        return False

    for _, u, v in edges:
        if not reachable(v, u):
            adj[u].append(v)
            indeg[v] += 1

    # Tie-breaker key matching canonical reading sweep
    def tie_key(idx: int) -> tuple[float, float]:
        x0, y0, x1, y1 = boxes[idx]
        cy = 0.5 * (y0 + y1)
        cx = -0.5 * (x0 + x1) if rtl else 0.5 * (x0 + x1)
        return (cy, cx)

    heap: list[tuple[tuple[float, float], int]] = [
        (tie_key(i), i) for i in range(n) if indeg[i] == 0
    ]
    heapq.heapify(heap)
    order: list[int] = []
    while heap:
        _, u = heapq.heappop(heap)
        order.append(u)
        for v in adj[u]:
            indeg[v] -= 1
            if indeg[v] == 0:
                heapq.heappush(heap, (tie_key(v), v))

    if len(order) < n:
        rem = [i for i in range(n) if i not in set(order)]
        rem.sort(key=tie_key)
        order.extend(rem)
    return order


def ground_speaker_via_tail_ray(
    img_rgb: np.ndarray,
    tail_tip: list[float] | None,
    tail_dir: list[float] | None,
    panel_box: tuple[int, int, int, int],
) -> tuple[np.ndarray | None, str]:
    """
    Raycast along the bubble tail vector (tail_tip + t * tail_dir) within panel_box to locate
    the speaking character region, extracting a 64-dim L2-normalized background-suppressed
    appearance descriptor (luminance/screentone, chroma-gated hue, spatial edge orientation,
    and multi-scale Laplacian texture spectrum) for cross-node speaker clustering.
    """
    if tail_tip is None or tail_dir is None:
        return None, ""
    H, W = img_rgb.shape[:2]
    px, py, pw, ph = panel_box
    panel_diag = float(np.hypot(pw, ph))
    max_reach = max(16.0, 0.45 * panel_diag)

    tx, ty = tail_tip
    vx, vy = tail_dir
    gray = cv2.cvtColor(img_rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)
    sigma_n = estimate_noise_sigma(gray)
    gx = cv2.Scharr(gray, cv2.CV_32F, 1, 0) / 16.0
    gy = cv2.Scharr(gray, cv2.CV_32F, 0, 1) / 16.0
    grad = np.hypot(gx, gy)
    g_thresh, _ = otsu_threshold_and_eta(grad)

    # March outward starting just past the tail tip border until striking rich structural edges (character art)
    hit_x, hit_y = -1, -1
    patch_r = max(12, int(round(min(H, W) * 0.035)))
    for step in np.linspace(4.0, max_reach, 32):
        cx = int(round(tx + vx * step))
        cy = int(round(ty + vy * step))
        if not (px <= cx < px + pw and py <= cy < py + ph):
            break
        if not (0 <= cx < W and 0 <= cy < H):
            break
        x0, y0 = max(0, cx - patch_r // 2), max(0, cy - patch_r // 2)
        x1, y1 = min(W, cx + patch_r // 2 + 1), min(H, cy + patch_r // 2 + 1)
        if float(np.mean(grad[y0:y1, x0:x1] >= g_thresh * 0.75)) >= 0.12:
            hit_x, hit_y = cx, cy
            break

    if hit_x < 0:
        return None, ""

    # Refine hit center toward local gradient-weighted centroid so the patch anchors on character art
    # rather than straddling half into an empty gutter.
    rx0, ry0 = max(px, hit_x - patch_r // 2), max(py, hit_y - patch_r // 2)
    rx1, ry1 = min(px + pw, hit_x + patch_r // 2 + 1), min(py + ph, hit_y + patch_r // 2 + 1)
    if rx1 > rx0 and ry1 > ry0:
        sub_g = grad[ry0:ry1, rx0:rx1]
        g_sum = float(np.sum(sub_g))
        if g_sum > 1e-5:
            yy_g, xx_g = np.mgrid[ry0:ry1, rx0:rx1]
            cx_ref = int(round(float(np.sum(xx_g * sub_g) / g_sum)))
            cy_ref = int(round(float(np.sum(yy_g * sub_g) / g_sum)))
            hit_x = int(np.clip(cx_ref, px, px + pw - 1))
            hit_y = int(np.clip(cy_ref, py, py + ph - 1))

    x0, y0 = max(0, hit_x - patch_r), max(0, hit_y - patch_r)
    x1, y1 = min(W, hit_x + patch_r), min(H, hit_y + patch_r)
    patch = img_rgb[y0:y1, x0:x1]
    if patch.size < 48 or patch.shape[0] < 4 or patch.shape[1] < 4:
        return None, ""

    p_gx = gx[y0:y1, x0:x1]
    p_gy = gy[y0:y1, x0:x1]
    p_mag = grad[y0:y1, x0:x1]
    p_gray = gray[y0:y1, x0:x1]

    quiet = p_mag <= max(0.35 * g_thresh, 2.5 * sigma_n)
    bg_color = (
        np.median(patch[quiet].astype(np.float32), axis=0)
        if np.any(quiet)
        else np.median(patch.reshape(-1, 3).astype(np.float32), axis=0)
    )
    bg_dist = np.linalg.norm(patch.astype(np.float32) - bg_color[None, None, :], axis=2)
    mag_ref = max(float(np.percentile(p_mag, 90)), 1e-3)
    fg_weight = np.clip(
        0.05 + 0.55 * np.tanh(bg_dist / max(4.0 * sigma_n, 16.0)) + 0.40 * np.clip(p_mag / mag_ref, 0.0, 1.0),
        0.05,
        1.0,
    ).astype(np.float32)

    lab = cv2.cvtColor(patch, cv2.COLOR_RGB2LAB).astype(np.float32)
    h_l, _ = np.histogram(lab[:, :, 0], bins=16, range=(0.0, 256.0), weights=fg_weight)

    da = lab[:, :, 1] - 128.0
    db = lab[:, :, 2] - 128.0
    chroma = np.hypot(da, db)
    chroma_gate = max(6.0, 2.5 * sigma_n)
    chroma_w = fg_weight * np.clip((chroma - chroma_gate) / chroma_gate, 0.0, 1.0) * chroma
    if np.any(chroma_w > 0.0):
        hue = (np.arctan2(db, da) + np.pi) % (2.0 * np.pi)
        h_hue, _ = np.histogram(hue, bins=16, range=(0.0, 2.0 * np.pi), weights=chroma_w)
    else:
        h_hue = np.zeros(16, dtype=np.float32)

    ph_h = patch.shape[0]
    mid_y = max(2, ph_h // 2)
    angles = (np.arctan2(p_gy, p_gx) + np.pi) % (2.0 * np.pi)
    ori_w = p_mag * fg_weight
    h_ori_top, _ = np.histogram(angles[:mid_y, :], bins=16, range=(0.0, 2.0 * np.pi), weights=ori_w[:mid_y, :])
    h_ori_bot, _ = np.histogram(angles[mid_y:, :], bins=8, range=(0.0, 2.0 * np.pi), weights=ori_w[mid_y:, :])

    lap = np.abs(cv2.Laplacian(p_gray, cv2.CV_32F, ksize=3))
    h_lap, _ = np.histogram(np.log1p(lap), bins=8, range=(0.0, 6.0), weights=fg_weight)

    def _unit(block: np.ndarray, scale: float = 1.0) -> np.ndarray:
        arr = np.asarray(block, dtype=np.float32)
        n = float(np.linalg.norm(arr))
        if n <= 1e-8:
            return np.zeros_like(arr)
        return (arr / n) * np.float32(scale)

    inv_sqrt2 = 1.0 / float(np.sqrt(2.0))
    vec = np.concatenate([
        _unit(h_l),
        _unit(h_hue),
        _unit(h_ori_top),
        _unit(h_ori_bot, inv_sqrt2),
        _unit(h_lap, inv_sqrt2),
    ]).astype(np.float32)
    norm = float(np.linalg.norm(vec))
    if norm <= 1e-8:
        return None, ""
    vec /= norm
    b64 = base64.b64encode(vec.tobytes()).decode("ascii")
    return vec, b64


def _box_distance(a: list[int], b: list[int]) -> float:
    ax0, ay0, aw, ah = a
    bx0, by0, bw, bh = b
    dx = max(0.0, float(bx0 - (ax0 + aw)), float(ax0 - (bx0 + bw)))
    dy = max(0.0, float(by0 - (ay0 + ah)), float(ay0 - (by0 + bh)))
    return float(np.hypot(dx, dy))


def build_narrative_dag_and_ground_speakers(
    img_rgb: np.ndarray,
    nodes_meta: list[dict],
    profile: ResolvedFormatProfile,
    is_spread: bool = False,
    gutter_x: int | None = None,
) -> list[dict]:
    """
    Assign panel hierarchy, topological reading_order, primary vs aside track, and clustered speaker IDs.
    """
    if not nodes_meta:
        return nodes_meta

    rtl = profile == "manga_rtl"
    panels = extract_panel_boxes(img_rgb, is_spread=is_spread, gutter_x=gutter_x)
    panel_rects = [(float(x), float(y), float(x + w), float(y + h)) for (x, y, w, h) in panels]
    ordered_panel_ids = _topological_order_boxes(panel_rects, rtl=rtl)
    panel_rank = {pid: rank for rank, pid in enumerate(ordered_panel_ids)}

    # Classify primary vs aside track: borderless floating text significantly smaller than median dialogue stroke/area
    enclosed_areas = [
        float(m["bbox"][2] * m["bbox"][3])
        for m in nodes_meta
        if m["bubble_kind"] not in ("floating_sfx", "diegetic_surface")
    ]
    med_area = float(np.median(enclosed_areas)) if enclosed_areas else 0.0

    panel_buckets: dict[int, list[int]] = {pid: [] for pid in range(len(panels))}
    for idx, m in enumerate(nodes_meta):
        bx, by, bw, bh = m["bbox"]
        cx, cy = bx + 0.5 * bw, by + 0.5 * bh
        best_p = 0
        best_dist = 1e18
        for pid, (px, py, pw, ph) in enumerate(panels):
            if px <= cx <= px + pw and py <= cy <= py + ph:
                best_p = pid
                best_dist = 0.0
                break
            dx = max(px - cx, 0.0, cx - (px + pw))
            dy = max(py - cy, 0.0, cy - (py + ph))
            d2 = dx * dx + dy * dy
            if d2 < best_dist:
                best_dist = d2
                best_p = pid
        panel_buckets[best_p].append(idx)
        m["_panel_id"] = best_p

        if m["bubble_kind"] == "floating_sfx" and med_area > 0 and float(bw * bh) < 0.30 * med_area:
            m["track"] = "aside"
        else:
            m["track"] = "primary"

    # The rightmost balloon can start on the same row as its reply even
    # when the printed words sit lower inside it. Measure the balloon body
    # through the text center so a side tail cannot pull it into another row.
    reading_boxes = []
    for i, node in enumerate(nodes_meta):
        x, y, w, h = node["bbox"]
        top, bottom = y, y + h
        polygon = node.get("bubble_polygon")
        if rtl and polygon and node["bubble_kind"] in ("speech_oval", "thought_cloud", "shout_spiky"):
            pid = node["_panel_id"]
            contour = np.asarray(polygon, np.float32)
            cx, cy = x + w / 2, y + h / 2
            shared = False
            for other in panel_buckets[pid]:
                if other == i:
                    continue
                ox, oy, ow, oh = nodes_meta[other]["bbox"]
                if cv2.pointPolygonTest(contour, (ox + ow / 2, oy + oh / 2), False) >= 0:
                    shared = True
                    break
            if not shared:
                crossings = sorted(
                    ay + (cx - ax) * (by - ay) / (bx - ax)
                    for (ax, ay), (bx, by) in zip(polygon, polygon[1:] + polygon[:1])
                    if min(ax, bx) <= cx < max(ax, bx)
                )
                _, py, _, ph = panels[pid]
                for upper, lower in zip(crossings[::2], crossings[1::2]):
                    if upper <= cy <= lower:
                        top, bottom = min(y, max(py, upper)), max(y + h, min(py + ph, lower))
                        break
        reading_boxes.append((x, top, x + w, bottom))

    def _sort_group(indices: list[int]) -> list[int]:
        if len(indices) <= 1:
            return list(indices)
        # A joined balloon is one turn in the panel. Sort the two utterances
        # inside it before expanding the panel order, so that a nearby balloon
        # cannot interrupt the exchange. Groups never cross panel boundaries.
        groups = {}
        for i in indices:
            group = nodes_meta[i].get("_dialogue_group")
            groups.setdefault(("dialogue", group) if group is not None else ("single", i), []).append(i)
        turns, bounds = [], []
        for members in groups.values():
            boxes = [reading_boxes[i] for i in members]
            if len(members) == 1:
                turns.append(members)
                bounds.append(boxes[0])
                continue
            axis = nodes_meta[members[0]]["_dialogue_axis"]
            turns.append(sorted(members, key=lambda i: nodes_meta[i]["bbox"][axis], reverse=axis == 0 and rtl))
            left, top, right, bottom = zip(*boxes)
            bounds.append((min(left), min(top), max(right), max(bottom)))
        return [i for k in _topological_order_boxes(bounds, rtl=rtl) for i in turns[k]]

    # Order nodes panel-by-panel: attach localized aside commentary immediately after its closest
    # primary anchor within the panel, keeping distant isolated asides at the end of the panel.
    global_order: list[int] = []
    for pid in sorted(panel_buckets.keys(), key=lambda p: panel_rank[p]):
        members = panel_buckets[pid]
        if not members:
            continue
        prim = _sort_group([i for i in members if nodes_meta[i]["track"] == "primary"])
        aside = [i for i in members if nodes_meta[i]["track"] == "aside"]
        if not prim:
            global_order.extend(_sort_group(aside))
            continue
        if not aside:
            global_order.extend(prim)
            continue

        _, _, pw, ph = panels[pid]
        anchor_limit = 0.35 * float(np.hypot(pw, ph))
        attached: dict[int, list[int]] = {p_idx: [] for p_idx in prim}
        unattached: list[int] = []
        for a_idx in aside:
            a_box = nodes_meta[a_idx]["bbox"]
            best_p = min(prim, key=lambda p_idx: _box_distance(a_box, nodes_meta[p_idx]["bbox"]))
            if _box_distance(a_box, nodes_meta[best_p]["bbox"]) <= anchor_limit:
                attached[best_p].append(a_idx)
            else:
                unattached.append(a_idx)
        for p_idx in prim:
            global_order.append(p_idx)
            if attached[p_idx]:
                global_order.extend(_sort_group(attached[p_idx]))
        if unattached:
            global_order.extend(_sort_group(unattached))

    for rank, node_idx in enumerate(global_order):
        nodes_meta[node_idx]["reading_order"] = rank

    # Ground speakers via tail raycasting and cluster appearance vectors on the unit hypersphere
    centroids: list[np.ndarray] = []
    for m in nodes_meta:
        pbox = panels[m["_panel_id"]]
        vec, b64 = ground_speaker_via_tail_ray(img_rgb, m.get("tail_tip"), m.get("tail_dir"), pbox)
        m["speaker_appearance_b64"] = b64
        if vec is not None:
            assigned = -1
            best_sim = -1.0
            for cid, cvec in enumerate(centroids):
                sim = float(np.dot(vec, cvec))
                if sim > best_sim:
                    best_sim = sim
                    assigned = cid
            # Cosine threshold cos(pi/7) ~ 0.901 for tight local color/texture speaker consistency
            if assigned >= 0 and best_sim >= np.cos(np.pi / 7.0):
                new_c = centroids[assigned] + vec
                centroids[assigned] = new_c / max(float(np.linalg.norm(new_c)), 1e-8)
                m["speaker_cluster_id"] = f"spk_{assigned + 1}"
            else:
                centroids.append(vec.copy())
                m["speaker_cluster_id"] = f"spk_{len(centroids)}"
        else:
            m["speaker_cluster_id"] = ""
        m["panel_index"] = panel_rank[m.pop("_panel_id")]

    nodes_meta.sort(key=lambda item: item["reading_order"])
    return nodes_meta
