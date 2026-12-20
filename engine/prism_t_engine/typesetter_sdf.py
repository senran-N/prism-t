from __future__ import annotations

from collections import OrderedDict
import os
from functools import lru_cache
from pathlib import Path
import threading
import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTFont
from scipy.optimize import brentq
from .balloons import dialogue_split
from .preprocess import fast_edt
from .schemas import GlyphBox, RubyPair, StyleSpec, TypesetLayout

# JIS X 4051 / GB/T 15834 Kinsoku Shori character sets
_LINE_START_FORBIDDEN = set("，。、！？：；）》」』】〉〕—…～·,.!?:;)]}ゝゞーァィゥェォッャュョヮヵヶ")
_LINE_END_FORBIDDEN = set("（《「『【〈〔([{")

# Unicode Vertical Presentation Forms for authentic vertical manga typesetting
_VERTICAL_PUNCT_MAP = str.maketrans(
    {
        "（": "︵",
        "）": "︶",
        "「": "﹁",
        "」": "﹂",
        "『": "﹃",
        "』": "﹄",
        "“": "〝",
        "”": "〟",
        "【": "︻",
        "】": "︼",
        "《": "︽",
        "》": "︾",
        "〈": "︿",
        "〉": "﹀",
        "〔": "︹",
        "〕": "︺",
        "—": "︱",
        "ー": "︱",
        "～": "︱",
        "〜": "︱",
        "~": "︱",
        "…": "︙",
    }
)

_VERTICAL_GLYPH_SUB = {
    "，": "︐",
    "、": "︑",
    "。": "︒",
    "：": "︓",
    "；": "︔",
    "！": "︕",
    "？": "︖",
}
_VERTICAL_CORNER_PUNCT = set("，、。︐︑︒")
_VERTICAL_SYMMETRIC_BRACKETS = set("︵︶︽︾︻︼︿﹀︹︺")
_VERTICAL_CENTERED_PUNCT = _VERTICAL_SYMMETRIC_BRACKETS | {"︙", "︱"}
_VERTICAL_CORNER_BRACKETS = set("﹁﹂﹃﹄〝〟〞")
_VERTICAL_DOUBLE_PRIME_FALLBACK = {"〝": "﹁", "〟": "﹂", "〞": "﹂"}


_FONT_METRIC_LOCK = threading.Lock()
_FONT_RESOLVE_LOCK = threading.Lock()
_THREAD_LOCAL_FONTS = threading.local()
_FONT_BBOX_CACHE: dict[tuple, tuple[int, int, int, int]] = {}
_FONT_TIGHT_BBOX_CACHE: dict[tuple, tuple[int, int, int, int]] = {}
_FONT_METRICS_CACHE: dict[tuple, tuple[int, int]] = {}
_TEXT_ADVANCE_CACHE: dict[tuple, float] = {}
_MAX_METRIC_CACHE_ENTRIES = 65536


def _font_cache_key(font: ImageFont.FreeTypeFont) -> tuple:
    key = getattr(font, "_prism_key", None)
    if key is not None:
        return key
    return (getattr(font, "path", id(font)), getattr(font, "size", 0), False)


def _font_bbox(font: ImageFont.FreeTypeFont, text: str, anchor: str | None = None) -> tuple[int, int, int, int]:
    key = (_font_cache_key(font), text, anchor)
    with _FONT_METRIC_LOCK:
        cached = _FONT_BBOX_CACHE.get(key)
    if cached is not None:
        return cached
    bb = font.getbbox(text, anchor=anchor) if anchor is not None else font.getbbox(text)
    val = (int(bb[0]), int(bb[1]), int(bb[2]), int(bb[3]))
    with _FONT_METRIC_LOCK:
        if len(_FONT_BBOX_CACHE) >= _MAX_METRIC_CACHE_ENTRIES:
            _FONT_BBOX_CACHE.clear()
        _FONT_BBOX_CACHE[key] = val
    return val


def _font_tight_bbox(font: ImageFont.FreeTypeFont, ch: str) -> tuple[int, int, int, int]:
    """Return tight pixel-ink bounding box in font draw coordinates (trims empty glyph box padding)."""
    key = (_font_cache_key(font), ch)
    with _FONT_METRIC_LOCK:
        cached = _FONT_TIGHT_BBOX_CACHE.get(key)
    if cached is not None:
        return cached
    bb = _font_bbox(font, ch)
    mbb = font.getmask(ch).getbbox()
    val = bb if mbb is None else (bb[0] + int(mbb[0]), bb[1] + int(mbb[1]), bb[0] + int(mbb[2]), bb[1] + int(mbb[3]))
    with _FONT_METRIC_LOCK:
        if len(_FONT_TIGHT_BBOX_CACHE) >= _MAX_METRIC_CACHE_ENTRIES:
            _FONT_TIGHT_BBOX_CACHE.clear()
        _FONT_TIGHT_BBOX_CACHE[key] = val
    return val


def _font_metrics(font: ImageFont.FreeTypeFont) -> tuple[int, int]:
    key = _font_cache_key(font)
    with _FONT_METRIC_LOCK:
        cached = _FONT_METRICS_CACHE.get(key)
    if cached is not None:
        return cached
    a, d = font.getmetrics()
    val = (int(a), int(d))
    with _FONT_METRIC_LOCK:
        if len(_FONT_METRICS_CACHE) >= 2048:
            _FONT_METRICS_CACHE.clear()
        _FONT_METRICS_CACHE[key] = val
    return val


def _vertical_char_metrics(
    ch: str,
    next_ch: str | None,
    font: ImageFont.FreeTypeFont,
    font_size: float,
    char_spacing: float,
    has_next: bool,
) -> tuple[str, float, float, bool]:
    """Return (draw_char, advance_h, after_gap, is_upper_right_punct) for one vertical char."""
    draw_ch = _VERTICAL_GLYPH_SUB.get(ch, ch)
    if draw_ch != ch:
        path = getattr(font, "path", None)
        if not path or ord(draw_ch) not in _font_coverage(str(path)):
            draw_ch = ch
    elif draw_ch in _VERTICAL_DOUBLE_PRIME_FALLBACK:
        path = getattr(font, "path", None)
        if not path or ord(draw_ch) not in _font_coverage(str(path)):
            draw_ch = _VERTICAL_DOUBLE_PRIME_FALLBACK[draw_ch]

    if ch in _VERTICAL_CORNER_PUNCT:
        ch_h = font_size * 0.62
        is_corner = True
    elif ch == "︙":
        ch_h = font_size * (0.72 if next_ch == ch else 0.88)
        is_corner = False
    elif ch == "︱":
        ch_h = font_size * (0.72 if next_ch == ch else 0.86)
        is_corner = False
    elif ch in _VERTICAL_SYMMETRIC_BRACKETS or ch in _VERTICAL_CORNER_BRACKETS:
        tbb = _font_tight_bbox(font, draw_ch)
        ch_h = max(font_size * 0.56, float(tbb[3] - tbb[1]) + font_size * 0.16)
        is_corner = False
    elif _is_cjk_char(ch):
        ch_h = font_size
        is_corner = False
    else:
        bbox = _font_bbox(font, draw_ch)
        ch_h = max(font_size * 0.55, float(bbox[3] - bbox[1]))
        is_corner = False

    if not has_next:
        gap = 0.0
    elif (ch == "︙" and next_ch == "︙") or (ch == "︱" and next_ch == "︱"):
        gap = 0.0
    else:
        gap = font_size * char_spacing
    return draw_ch, ch_h, gap, is_corner


_FONT_CANDIDATES: dict[str, list[str]] = {
    "gothic": [
        "NotoSansSC-VF.ttf",
        "SourceHanSansSC-Regular.otf",
        "msyh.ttc",
        "Dengb.ttf",
        "YuGothM.ttc",
        "NotoSansCJK-Regular.ttc",
        "simhei.ttf",
        "Arial Unicode.ttf",
        "arial.ttf",
    ],
    "gothic_bold": [
        "NotoSansSC-VF.ttf",
        "msyhbd.ttc",
        "NotoSansCJK-Bold.ttc",
        "NotoSansSC-Bold.otf",
        "simhei.ttf",
        "Dengb.ttf",
        "YuGothB.ttc",
        "arialbd.ttf",
    ],
    "mincho": [
        "NotoSerifSC-VF.ttf",
        "STSONG.TTF",
        "simsun.ttc",
        "msmincho.ttc",
        "NotoSerifCJK-Regular.ttc",
        "times.ttf",
    ],
    "rounded": [
        "SIMYOU.TTF",
        "Deng.ttf",
        "msyh.ttc",
        "YuGothM.ttc",
        "NotoSansCJK-Regular.ttc",
        "arial.ttf",
    ],
    "brush": [
        "simkai.ttf",
        "STKAITI.TTF",
        "msyhbd.ttc",
        "HGRGY.TTC",
    ],
    "comic_sans": [
        "comicbd.ttf",
        "comic.ttf",
        "msyhbd.ttc",
        "arialbd.ttf",
    ],
}

_ASCII_ONLY_FONTS = {"comicbd.ttf", "comic.ttf", "arialbd.ttf", "arial.ttf", "times.ttf"}
_font_path_cache: dict[tuple, str | None] = {}
_font_dir_index: dict[Path, dict[str, str]] = {}


_font_coverage_cache: dict[str, frozenset[int]] = {}
_font_variations_cache: dict[tuple[str, int], tuple[float, ...]] = {}
_font_weight_range_cache: dict[str, tuple[float, float] | None] = {}
_font_weight_curve_cache: dict[tuple[str, int, bool], tuple[tuple[int, ...], tuple[float, ...]]] = {}
_WEIGHT_CALIB_SAMPLES = (200, 300, 400, 500, 600, 700, 800, 900)


def _quantize_font_weight(weight: int | bool) -> int:
    if isinstance(weight, bool):
        return 700 if weight else 400
    return int(np.clip(round(float(weight) / 20.0) * 20, 100, 900))


def _font_weight_range(path: str) -> tuple[float, float] | None:
    with _FONT_RESOLVE_LOCK:
        if path in _font_weight_range_cache:
            return _font_weight_range_cache[path]
    res: tuple[float, float] | None = None
    with TTFont(path, fontNumber=0, lazy=True) as font:
        if "fvar" in font:
            for axis in font["fvar"].axes:
                if axis.axisTag == "wght":
                    res = (float(axis.minValue), float(axis.maxValue))
                    break
    with _FONT_RESOLVE_LOCK:
        if len(_font_weight_range_cache) >= 256:
            _font_weight_range_cache.clear()
        return _font_weight_range_cache.setdefault(path, res)


def _get_dir_font_index(d: Path) -> dict[str, str]:
    with _FONT_RESOLVE_LOCK:
        idx = _font_dir_index.get(d)
    if idx is not None:
        return idx
    built: dict[str, str] = {}
    try:
        for p in d.rglob("*"):
            if p.is_file():
                lname = p.name.lower()
                if lname not in built:
                    built[lname] = str(p)
    except OSError:
        pass
    with _FONT_RESOLVE_LOCK:
        return _font_dir_index.setdefault(d, built)


def _font_coverage(path: str) -> frozenset[int]:
    with _FONT_RESOLVE_LOCK:
        cached = _font_coverage_cache.get(path)
    if cached is not None:
        return cached
    with TTFont(path, fontNumber=0, lazy=True) as font:
        cov = frozenset(font.getBestCmap() or ())
    with _FONT_RESOLVE_LOCK:
        if len(_font_coverage_cache) >= 256:
            _font_coverage_cache.clear()
        return _font_coverage_cache.setdefault(path, cov)


def _font_variations(path: str, weight: int | bool = 400) -> tuple[float, ...]:
    eff_w = _quantize_font_weight(weight)
    key = (path, eff_w)
    with _FONT_RESOLVE_LOCK:
        cached = _font_variations_cache.get(key)
    if cached is not None:
        return cached
    with TTFont(path, fontNumber=0, lazy=True) as font:
        if "fvar" not in font:
            vars_t: tuple[float, ...] = ()
        else:
            # OpenType/CSS nominal weights: a variable font's own default may be
            # Thin (100), rather than Regular (400). Select the requested weight.
            vars_t = tuple(
                float(np.clip(eff_w, axis.minValue, axis.maxValue))
                if axis.axisTag == "wght"
                else axis.defaultValue
                for axis in font["fvar"].axes
            )
    with _FONT_RESOLVE_LOCK:
        if len(_font_variations_cache) >= 512:
            _font_variations_cache.clear()
        return _font_variations_cache.setdefault(key, vars_t)


def resolve_font_path(category: str, needs_cjk: bool = False, bold: bool = False, required_text: str = "") -> str | None:
    norm_cat = "comic_sans" if category == "comic" else category
    required = frozenset(ord(ch) for ch in required_text if not ch.isspace())
    if category.startswith("user:"):
        key = category[5:]
        root = os.environ.get("PRISM_T_DATA_DIR")
        if not root or len(key) != 64 or any(c not in "0123456789abcdef" for c in key):
            raise ValueError("Invalid imported font identifier or missing PRISM_T_DATA_DIR")
        path = Path(root) / "fonts" / (key + ".font")
        if not path.is_file() or path.is_symlink():
            raise ValueError("找不到已导入字体，请重新导入字体文件或换用内置字体")
        missing = required - _font_coverage(str(path))
        if missing:
            sample = "".join(chr(c) for c in sorted(missing)[:8])
            raise ValueError(f"所选字体缺少字形：{sample}，请换用包含这些字符的字体")
        return str(path)
    cache_key = (norm_cat, needs_cjk, bold, required)
    with _FONT_RESOLVE_LOCK:
        if cache_key in _font_path_cache:
            return _font_path_cache[cache_key]

    eff_cat = "gothic_bold" if (norm_cat == "gothic" and bold) else norm_cat
    search_dirs = [
        Path.cwd() / "fonts",
        Path(__file__).resolve().parent.parent / "fonts",
        Path("C:/Windows/Fonts"),
        Path("/usr/share/fonts"),
        Path("/usr/local/share/fonts"),
        Path("/System/Library/Fonts"),
        Path.home() / ".local/share/fonts",
    ]
    raw_names = _FONT_CANDIDATES.get(eff_cat, _FONT_CANDIDATES["gothic"]) + _FONT_CANDIDATES["gothic"]
    if needs_cjk:
        names = [n for n in raw_names if n.lower() not in _ASCII_ONLY_FONTS]
    else:
        names = raw_names
    resolved: str | None = None
    for d in search_dirs:
        if not d.exists():
            continue
        for name in names:
            direct = d / name
            if direct.is_file() and required <= _font_coverage(str(direct)):
                resolved = str(direct)
                break
        if resolved is not None:
            break
        dir_idx = _get_dir_font_index(d)
        for name in names:
            hit = dir_idx.get(name.lower())
            if hit is not None and required <= _font_coverage(hit):
                resolved = hit
                break
        if resolved is not None:
            break

    # Symbol-only effects can require a math or symbol face outside the chosen
    # family. Select an installed face by actual cmap coverage, preserving the
    # requested Unicode characters rather than substituting missing-glyph boxes.
    if resolved is None:
        for d in search_dirs:
            for path in _get_dir_font_index(d).values():
                if Path(path).suffix.lower() in (".ttf", ".ttc", ".otf") and required <= _font_coverage(path):
                    resolved = path
                    break
            if resolved is not None:
                break
    with _FONT_RESOLVE_LOCK:
        if len(_font_path_cache) >= 4096:
            _font_path_cache.clear()
        _font_path_cache[cache_key] = resolved
    return resolved


def load_font(
    category: str,
    size_px: float,
    needs_cjk: bool = False,
    bold: bool = False,
    required_text: str = "",
    weight: int | None = None,
) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    sz = max(1, int(round(size_px)))
    if weight is not None and int(weight) > 0:
        eff_w = _quantize_font_weight(int(weight))
        eff_bold = eff_w >= 580
    else:
        eff_w = 700 if bold else 400
        eff_bold = bool(bold)
    fpath = resolve_font_path(category, needs_cjk=needs_cjk, bold=eff_bold, required_text=required_text)
    if fpath is None:
        raise ValueError(f"No installed font covers requested text in category {category}")
    return _load_font_face(fpath, sz, eff_w)


def _load_font_face(fpath: str, size: int, weight: int | bool = 400) -> ImageFont.FreeTypeFont:
    # Each worker thread owns its own FreeTypeFont (FT_Face) handles via thread-local
    # storage, enabling lock-free concurrent rasterization across nodes.
    eff_w = _quantize_font_weight(weight)
    faces: OrderedDict[tuple[str, int, int], ImageFont.FreeTypeFont] | None = getattr(
        _THREAD_LOCAL_FONTS, "faces", None
    )
    if faces is None:
        faces = OrderedDict()
        _THREAD_LOCAL_FONTS.faces = faces
    key = (fpath, size, eff_w)
    cached = faces.get(key)
    if cached is not None:
        faces.move_to_end(key)
        return cached
    font = ImageFont.truetype(fpath, size)
    variations = _font_variations(fpath, eff_w)
    if variations:
        font.set_variation_by_axes(list(variations))
    font._prism_key = key
    faces[key] = font
    while len(faces) > 256:
        faces.popitem(last=False)
    return font


def _measure_font_weight_curve(
    fpath: str, size_int: int, is_cjk: bool
) -> tuple[tuple[int, ...], tuple[float, ...]]:
    key = (fpath, size_int, is_cjk)
    with _FONT_RESOLVE_LOCK:
        cached = _font_weight_curve_cache.get(key)
    if cached is not None:
        return cached

    from .deep_fusion import compute_coarea_stroke_width

    w_range = _font_weight_range(fpath)
    strip = "永田请等" if is_cjk else "HNM"
    ss = 2
    sz_ss = max(8, size_int * ss)
    cw_ss = max(32, int(np.ceil(sz_ss * (len(strip) + 1.5))))
    ch_ss = max(24, int(np.ceil(sz_ss * 2.0)))
    out_w = max(16, cw_ss // ss)
    out_h = max(12, ch_ss // ss)

    if w_range is None:
        font = ImageFont.truetype(fpath, sz_ss)
        img = Image.new("L", (cw_ss, ch_ss), 0)
        ImageDraw.Draw(img).text((sz_ss // 2, sz_ss // 3), strip, fill=255, font=font)
        arr = np.asarray(img.resize((out_w, out_h), resample=Image.Resampling.BOX), dtype=np.float32) / 255.0
        result: tuple[tuple[int, ...], tuple[float, ...]] = ((400,), (compute_coarea_stroke_width(arr),))
    else:
        w_min, w_max = w_range
        weights_out: list[int] = []
        sws_out: list[float] = []
        font = ImageFont.truetype(fpath, sz_ss)
        with TTFont(fpath, fontNumber=0, lazy=True) as ttf:
            axes = list(ttf["fvar"].axes)
        for w_val in _WEIGHT_CALIB_SAMPLES:
            clipped = float(np.clip(w_val, w_min, w_max))
            if weights_out and abs(clipped - weights_out[-1]) < 1.0:
                continue
            coords = [clipped if ax.axisTag == "wght" else ax.defaultValue for ax in axes]
            font.set_variation_by_axes(coords)
            img = Image.new("L", (cw_ss, ch_ss), 0)
            ImageDraw.Draw(img).text((sz_ss // 2, sz_ss // 3), strip, fill=255, font=font)
            arr = np.asarray(img.resize((out_w, out_h), resample=Image.Resampling.BOX), dtype=np.float32) / 255.0
            weights_out.append(int(round(clipped)))
            sws_out.append(compute_coarea_stroke_width(arr))
        result = (tuple(weights_out), tuple(sws_out))

    with _FONT_RESOLVE_LOCK:
        if len(_font_weight_curve_cache) >= 512:
            _font_weight_curve_cache.clear()
        return _font_weight_curve_cache.setdefault(key, result)


def solve_font_weight_for_stroke_width(
    category: str,
    size_px: float,
    target_sw_px: float,
    needs_cjk: bool = True,
    required_text: str = "",
) -> int:
    """
    Solve the OpenType `wght` value (200..900, 20-step quantized) whose rendered coarea
    stroke width at `size_px` matches `target_sw_px`.
    """
    if size_px <= 4.0 or target_sw_px <= 0.1:
        return 400
    sz_int = max(8, int(round(size_px)))
    eff_target = float(target_sw_px) * (float(sz_int) / float(size_px))
    ref_text = required_text if required_text else ("永田请等" if needs_cjk else "HNM")
    fpath = resolve_font_path(category, needs_cjk=needs_cjk, bold=False, required_text=ref_text)
    if fpath is None:
        return 400
    w_range = _font_weight_range(fpath)
    if w_range is not None:
        weights, sws = _measure_font_weight_curve(fpath, sz_int, needs_cjk)
        if len(weights) >= 2:
            w_arr = np.asarray(weights, dtype=np.float64)
            sw_mono = np.maximum.accumulate(np.asarray(sws, dtype=np.float64))
            if eff_target <= sw_mono[0]:
                raw_w = float(w_arr[0])
            elif eff_target >= sw_mono[-1]:
                raw_w = float(w_arr[-1])
            else:
                raw_w = float(np.interp(eff_target, sw_mono, w_arr))
            return int(np.clip(round(raw_w / 20.0) * 20, 200, 900))

    # Non-VF static font fallback: choose bold iff target stroke width is closer to bold
    fpath_bold = resolve_font_path(category, needs_cjk=needs_cjk, bold=True, required_text=ref_text)
    _, reg_sws = _measure_font_weight_curve(fpath, sz_int, needs_cjk)
    reg_sw = reg_sws[0] if reg_sws else 0.0
    if fpath_bold and fpath_bold != fpath:
        _, bold_sws = _measure_font_weight_curve(fpath_bold, sz_int, needs_cjk)
        bold_sw = bold_sws[0] if bold_sws else reg_sw
        if bold_sw > reg_sw and abs(eff_target - bold_sw) < abs(eff_target - reg_sw):
            return 700
    return 400


def _resolve_style_weight(
    style: StyleSpec,
    render_fs: float,
    needs_cjk: bool = True,
    required_text: str = "",
) -> int:
    fw = int(getattr(style, "font_weight", 0) or 0)
    if style.font_id and not fw:
        return 400
    if fw > 0:
        return _quantize_font_weight(fw)
    bold_floor = 700 if float(style.weight_scale) >= 1.10 else 0
    s0 = float(getattr(style, "source_font_size_px", 0.0) or 0.0)
    sw = float(getattr(style, "stroke_width_px", 0.0) or 0.0)
    if sw > 0.1 and s0 > 4.0:
        fs_eff = float(render_fs) if render_fs > 4.0 else s0
        target_sw = sw * (fs_eff / s0)
        solved = solve_font_weight_for_stroke_width(
            style.font_key, fs_eff, target_sw, needs_cjk=needs_cjk, required_text=required_text
        )
        return max(solved, bold_floor) if bold_floor else solved
    return bold_floor if bold_floor else 400


def _text_advance(font: ImageFont.FreeTypeFont, text: str) -> float:
    key = (_font_cache_key(font), text)
    with _FONT_METRIC_LOCK:
        cached = _TEXT_ADVANCE_CACHE.get(key)
    if cached is not None:
        return cached
    val = float(font.getlength(text))
    with _FONT_METRIC_LOCK:
        if len(_TEXT_ADVANCE_CACHE) >= _MAX_METRIC_CACHE_ENTRIES:
            _TEXT_ADVANCE_CACHE.clear()
        _TEXT_ADVANCE_CACHE[key] = val
    return val


def build_interior_sdf(
    roi_shape: tuple[int, int],
    roi_offset: tuple[int, int],
    bubble_polygon: list[list[float]],
) -> tuple[np.ndarray, tuple[float, float]]:
    """
    Compute exact Euclidean Signed Distance Field inside the bubble/region polygon within ROI,
    plus its Pole of Inaccessibility (argmax SDF) as the natural optical center!
    """
    h, w = roi_shape
    ox, oy = roi_offset
    mask = np.zeros((h, w), dtype=np.uint8)
    if bubble_polygon and len(bubble_polygon) >= 3:
        pts = np.array([[p[0] - ox, p[1] - oy] for p in bubble_polygon], dtype=np.int32)
        cv2.fillPoly(mask, [pts], 1)
        if np.count_nonzero(mask) < 16:
            mask[:, :] = 1
    else:
        mask[:, :] = 1

    # Pad 0 border so image edges act as region boundaries
    padded = np.pad(mask, ((1, 1), (1, 1)), mode="constant", constant_values=0)
    sdf = fast_edt(padded)[1:-1, 1:-1].astype(np.float32)
    max_idx = int(np.argmax(sdf))
    py, px = divmod(max_idx, w)
    return sdf, (float(px), float(py))


def estimate_char_budget_from_sdf(
    sdf: np.ndarray, source_text: str, source_font_size_px: float = 0.0,
    style: StyleSpec | None = None,
) -> tuple[int, int]:
    """Count font cells that actually fit at the measured source scale.

    The CJK em cell is a geometric unit, not a vocabulary entry. Integrating
    whole row/column bands respects curved bubbles instead of converting total
    area with an assumed packing ratio. No source-length language ratio or
    absolute minimum font size constrains the translation.
    """
    style = style or StyleSpec(source_font_size_px=source_font_size_px)
    scale = float(source_font_size_px or style.source_font_size_px)
    if scale <= 0:
        return 1, 0  # No measured type scale: no invented capacity limit.
    # This estimate uses the em box, never require an unrelated glyph from a custom face.
    sample = "" if style.font_id else "田"
    eff_w = _resolve_style_weight(style, scale, needs_cjk=True, required_text=sample)
    font = load_font(style.font_key, scale, required_text=sample, weight=eff_w)
    ascent, descent = _font_metrics(font)
    step = float(ascent + descent)
    advance = scale if style.font_id else _text_advance(font, sample)
    vertical = style.orientation == "vertical"
    support = sdf > float(style.outline_width_px)
    # Each along-axis position must stay within the bubble across the whole
    # font-height band. Evaluate all distinct raster phases, then use the best.
    mask = support.T if vertical else support
    band = max(1, int(np.ceil(scale if vertical else step)))
    cell = float(scale if vertical else advance)
    if mask.shape[0] < band or cell <= 0:
        return 1, 0
    row_any = np.any(mask, axis=1)
    if not np.any(row_any):
        return 1, 0
    r_idx = np.flatnonzero(row_any)
    r0, r1 = int(r_idx[0]), int(r_idx[-1]) + 1
    if r1 - r0 < band:
        return 1, 0
    col_any = np.any(mask[r0:r1], axis=0)
    c_idx = np.flatnonzero(col_any)
    c0, c1 = int(c_idx[0]), int(c_idx[-1]) + 1
    sub_mask = mask[r0:r1, c0:c1]

    # Exact vectorized sliding-band AND via vertical cumulative sum of invalid pixels
    bad = (~sub_mask).astype(np.int32)
    cs = np.zeros((sub_mask.shape[0] + 1, sub_mask.shape[1]), dtype=np.int32)
    np.cumsum(bad, axis=0, out=cs[1:])
    band_ok = (cs[band:] - cs[:-band]) == 0

    padded = np.pad(band_ok, ((0, 0), (1, 1)), mode="constant", constant_values=False)
    diff = padded[:, 1:].view(np.int8) - padded[:, :-1].view(np.int8)
    r_s, c_s = np.nonzero(diff == 1)
    if r_s.size == 0:
        return 1, 0
    _, c_e = np.nonzero(diff == -1)
    run_counts = np.floor((c_e - c_s).astype(np.float64) / cell).astype(np.int64)
    row_totals = np.bincount(r_s, weights=run_counts, minlength=band_ok.shape[0]).astype(np.int64)
    best_count = max(int(row_totals[phase::band].sum()) for phase in range(band))
    return 1, best_count


class _Token:
    __slots__ = ("text", "ruby", "is_cjk", "leading")

    def __init__(self, text: str, ruby: str = "", is_cjk: bool = True):
        self.text = text
        self.ruby = ruby
        self.is_cjk = is_cjk
        self.leading = ""


def _is_cjk_char(ch: str) -> bool:
    cp = ord(ch)
    return (
        0x3000 <= cp <= 0x9FFF
        or 0xF900 <= cp <= 0xFAFF
        or 0xFF00 <= cp <= 0xFFEF
        or 0xAC00 <= cp <= 0xD7AF
    )


def _tokenize_with_ruby(text: str, ruby_pairs: list[RubyPair]) -> list[_Token]:
    """
    Tokenize target text into atomic line-breakable units while keeping:
      1) Annotated RubyPair base spans (`宿敌` -> `挚友`) strictly indivisible!
      2) Space-separated Latin words indivisible (for comic_ltr / mixed English).
    """
    if not text:
        return []
    span_map: dict[int, RubyPair] = {}
    for rp in ruby_pairs:
        if 0 <= rp.char_start < rp.char_end <= len(text) and rp.ruby:
            span_map[rp.char_start] = rp

    tokens: list[_Token] = []
    i = 0
    n = len(text)
    leading = ""
    while i < n:
        if text[i].isspace() and text[i] != "\n":
            leading += text[i]
            i += 1
            continue
        before = len(tokens)
        if i in span_map:
            rp = span_map[i]
            sub = text[rp.char_start : rp.char_end]
            tokens.append(_Token(sub, ruby=rp.ruby, is_cjk=any(_is_cjk_char(c) for c in sub)))
            tokens[-1].leading, leading = leading, ""
            i = rp.char_end
            continue

        ch = text[i]
        if ch == "\n":
            tokens.append(_Token("\n", is_cjk=True))
            i += 1
        elif ch in "！？":
            j = i + 1
            while j < n and text[j] in "！？" and j not in span_map:
                j += 1
            if j - i == 2:
                tokens.append(_Token(text[i:j], is_cjk=True))
                i = j
            else:
                tokens.append(_Token(ch, is_cjk=True))
                i += 1
        elif _is_cjk_char(ch):
            tokens.append(_Token(ch, is_cjk=True))
            i += 1
        elif ch in "—…⋯":
            j = i + 1
            while j < n and text[j] == ch and j not in span_map:
                j += 1
            tokens.append(_Token(text[i:j], is_cjk=False))
            i = j
        else:
            # Collect contiguous Latin/digit word
            j = i + 1
            while j < n and j not in span_map and not _is_cjk_char(text[j]) and not text[j].isspace() and text[j] not in "—…⋯":
                j += 1
            tokens.append(_Token(text[i:j], is_cjk=False))
            i = j
        if len(tokens) > before:
            tokens[-1].leading, leading = leading, ""

    return tokens


def _semantic_breaks(text: str, segments: list[str] | None, tokens: list[_Token]) -> set[int] | None:
    """Map exact model-supplied linguistic boundaries onto rendering tokens.

    Ruby and Latin atoms remain intact; an incompatible proposed boundary
    cannot split either. A manually edited target invalidates its old segments.
    """
    # A whole utterance in one JSON segment supplies no internal boundary.
    # Use printed clause punctuation when the editor supplied no finer units.
    printed = {i + 1 for i, token in enumerate(tokens[:-1])
               if token.text and token.text[-1] in "，。；：！？、,.;:!?"}
    if not segments or "".join(segments) != text:
        return printed or None
    compact = lambda value: "".join(c for c in value if not c.isspace())
    ends, offset = {0}, 0
    for segment in segments:
        offset += len(compact(segment))
        ends.add(offset)
    allowed, offset = {0}, 0
    for index, token in enumerate(tokens):
        offset += len(compact(token.text))
        if offset in ends:
            allowed.add(index+1)
    return allowed if any(0 < boundary < len(tokens) for boundary in allowed) else printed or None


def _semantic_break_penalties(count: int, boundaries: set[int] | None) -> np.ndarray:
    """Short linguistic units resist splitting more than long clauses.

    A model's segmentation is evidence, not permission to shrink an entire
    paragraph into unreadable type. The reciprocal shortest fragment has no
    pixel scale or vocabulary dependency; complete atoms remain free breaks.
    """
    penalties=np.zeros(count+1,float)
    if boundaries is not None:
        ordered=sorted(boundaries|{0,count})
        for start,end in zip(ordered,ordered[1:]):
            for index in range(start+1,end):
                penalties[index]=1/min(index-start,end-index)
    return penalties


def _join_tokens(tokens: list[_Token], vertical: bool) -> str:
    parts: list[str] = []
    for k, tok in enumerate(tokens):
        if k > 0 and not vertical:
            parts.append(tok.leading)
        parts.append(tok.text)
    s = "".join(parts)
    return s.translate(_VERTICAL_PUNCT_MAP) if vertical else s


_TCY_FULLWIDTH_PAIRS = {
    "？？": "??",
    "！？": "!?",
    "？！": "?!",
    "！！": "!!",
}


def _tcy_draw_text(tok: _Token) -> str:
    return _TCY_FULLWIDTH_PAIRS.get(tok.text, tok.text)


def _is_tcy_token(tok: _Token, vertical: bool) -> bool:
    """JIS X 4051 Tate-chu-yoko (縦中横): short horizontal ASCII numbers/punct (e.g. '100', '!?')
    or 2-char fullwidth emphasis pairs ('？？', '！？', '？！', '！！') inside vertical columns."""
    if not vertical:
        return False
    if tok.text in _TCY_FULLWIDTH_PAIRS:
        return True
    return (
        (not tok.is_cjk)
        and (1 <= len(tok.text) <= 3)
        and all(ord(c) < 128 for c in tok.text)
    )


def _precompute_token_prefix(
    tokens: list[_Token],
    font: ImageFont.FreeTypeFont | ImageFont.ImageFont,
    font_size: float,
    char_spacing: float,
    vertical: bool,
) -> tuple[np.ndarray, np.ndarray]:
    """Precompute O(1) prefix-sum advances for token runs without internal newlines."""
    n_toks = len(tokens)
    pref_seg = np.zeros(n_toks + 1, dtype=np.float64)
    pref_gap = np.zeros(n_toks + 1, dtype=np.float64)
    for idx, tok in enumerate(tokens):
        if tok.text == "\n":
            seg = 0.0
            gap = 0.0
        else:
            seg = _measure_token_run([tok], font, font_size, char_spacing, vertical=vertical)
            gap = 0.0
            if idx + 1 < n_toks and tokens[idx + 1].text != "\n":
                gap = _token_gap(tok, tokens[idx+1], font, font_size, char_spacing, vertical)
        pref_seg[idx + 1] = pref_seg[idx] + seg
        pref_gap[idx + 1] = pref_gap[idx] + gap
    return pref_seg, pref_gap


def _token_gap(left, right, font, font_size, char_spacing, vertical):
    if not vertical and right.leading:
        return _text_advance(font, right.leading)
    return font_size * char_spacing if vertical or left.is_cjk or right.is_cjk else 0.


def _measure_token_run(
    tokens: list[_Token],
    font: ImageFont.FreeTypeFont | ImageFont.ImageFont,
    font_size: float,
    char_spacing: float,
    vertical: bool,
) -> float:
    if not tokens:
        return 0.0
    if vertical:
        total = 0.0
        n_toks = len(tokens)
        for ti, tok in enumerate(tokens):
            if _is_tcy_token(tok, True):
                total += font_size
                if ti + 1 < n_toks:
                    total += font_size * char_spacing
            else:
                seg = tok.text.translate(_VERTICAL_PUNCT_MAP)
                for idx, ch in enumerate(seg):
                    next_ch = seg[idx + 1] if idx + 1 < len(seg) else None
                    has_next = (idx + 1 < len(seg)) or (ti + 1 < n_toks)
                    _, ch_h, gap, _ = _vertical_char_metrics(ch, next_ch, font, font_size, char_spacing, has_next)
                    total += ch_h + gap
            if tok.ruby:
                ruby_len = len(tok.ruby) * (font_size * 0.48)
                base_len = len(tok.text) * font_size
                if ruby_len > base_len:
                    total += ruby_len - base_len
        return total
    else:
        if not tokens:
            return 0.0
        length = 0.0
        n_toks = len(tokens)
        for ti, tok in enumerate(tokens):
            if tok.is_cjk:
                seg_w = _text_advance(font,tok.text) + max(0, len(tok.text) - 1) * (font_size * char_spacing)
            else:
                seg_w = _text_advance(font,tok.text)
            if tok.ruby:
                ruby_w = len(tok.ruby) * (font_size * 0.50)
                if ruby_w > seg_w:
                    seg_w = ruby_w
            length += seg_w
            if ti + 1 < n_toks:
                nxt = tokens[ti + 1]
                length += _token_gap(tok, nxt, font, font_size, char_spacing, False)
        return length


def _ribbon_chord_bounds_at(
    sdf: np.ndarray,
    margin: float,
    cross_coord: float,
    half_thick: float,
    pole_along: float,
    vertical: bool,
    valid_mask: np.ndarray | None = None,
) -> tuple[float, float, float]:
    """
    Minkowski Ribbon SDF Chord Query:
    Returns the longest/pole-anchored contiguous interval [start, end] where ALL pixels across
    the glyph ribbon thickness [cross_coord - half_thick, cross_coord + half_thick] maintain SDF > margin!
    Eliminates curved wall clipping and pointer-tail corner protrusions.
    """
    h, w = sdf.shape[:2]
    c0 = int(np.floor(cross_coord - half_thick))
    c1 = int(np.ceil(cross_coord + half_thick)) + 1
    mask_src = valid_mask if valid_mask is not None else (sdf > margin)
    if vertical:
        if c0 < 0 or c1 > w or c1 <= c0:
            return 0.0, 0.0, 0.0
        valid_1d = np.all(mask_src[:, c0:c1], axis=1)
    else:
        if c0 < 0 or c1 > h or c1 <= c0:
            return 0.0, 0.0, 0.0
        valid_1d = np.all(mask_src[c0:c1, :], axis=0)

    if not np.any(valid_1d):
        return 0.0, 0.0, 0.0

    padded = np.concatenate([[False], valid_1d, [False]])
    starts = np.nonzero(padded[1:] & ~padded[:-1])[0]
    ends = np.nonzero(~padded[1:] & padded[:-1])[0]
    if starts.size == 0:
        return 0.0, 0.0, 0.0

    min_valid_len = max(4.0, 1.7 * half_thick)
    for s_i, e_i in zip(starts, ends):
        if s_i <= pole_along <= e_i and float(e_i - s_i) >= min_valid_len:
            return float(s_i), float(e_i), float(e_i - s_i)

    best_idx = int(np.argmax(ends - starts))
    s_b, e_b = float(starts[best_idx]), float(ends[best_idx])
    return s_b, e_b, max(0.0, e_b - s_b)


def _source_ribbon_plan(tokens, lines, style, vertical, char_spacing, required_text, allowed_breaks=None):
    """Partition translated text onto observed line tracks, preserving anchors.

    Source paragraph breaks are preferences: translation length can change, but
    a floating caption must retain its place in the drawing. Dynamic programming
    fits complete tokens with kinsoku constraints at the largest source scale.
    """
    # Detector boxes can split a column into several pieces. Merge overlapping
    # cross-axis intervals before fitting the translated sequence.
    cross = 0 if vertical else 1
    extent = 2 if vertical else 3
    ordered = sorted(lines, key=lambda b: b[cross])
    tracks = []
    for box in ordered:
        x, y, w, h = map(float, box)
        if w <= 0 or h <= 0:
            continue
        overlap = min(box[cross]+box[extent], tracks[-1][cross]+tracks[-1][extent]) - max(box[cross], tracks[-1][cross]) if tracks else 0
        if tracks and overlap > min(box[extent], tracks[-1][extent])/2:
            a = tracks[-1]
            x0, y0 = min(a[0], x), min(a[1], y)
            x1, y1 = max(a[0] + a[2], x + w), max(a[1] + a[3], y + h)
            tracks[-1] = [x0, y0, x1 - x0, y1 - y0]
        else:
            tracks.append([x, y, w, h])
    if vertical:
        tracks.reverse()
    breaks, flat = set(), []
    flat_allowed = {0} if allowed_breaks is not None else None
    for index, token in enumerate(tokens):
        if token.text == "\n":
            breaks.add(len(flat))
        else:
            flat.append(token)
        if flat_allowed is not None and index+1 in allowed_breaks:
            flat_allowed.add(len(flat))
    allowed_breaks = flat_allowed
    if not tracks or not flat:
        return None
    n, count = len(flat), len(tracks)
    semantic_penalties=_semantic_break_penalties(n,allowed_breaks)
    if vertical and allowed_breaks is not None:
        boundaries = sorted(allowed_breaks | {0, n})
        for start, end in zip(boundaries, boundaries[1:]):
            if any(any(c.isdecimal() for c in token.text) for token in flat[start:end]):
                # A numeric expression and its printed unit belong in one
                # vertical track when that is feasible near the source scale.
                semantic_penalties[start + 1:end] += 1.0
    widths = np.array([b[2] if vertical else b[3] for b in tracks])
    maximum = min(float(np.median(widths)), float(style.source_font_size_px) or float(np.median(widths)))
    source_scale = float(style.source_font_size_px) or float(np.median(widths))
    # Integer font sizes are FreeType's actual raster scales. Search them rather
    # than repeatedly rasterizing the same rounded fractional candidate.
    needs_cjk_rib = any(_is_cjk_char(ch) for ch in required_text)
    eff_w_rib = _resolve_style_weight(style, source_scale, needs_cjk=needs_cjk_rib, required_text=required_text)
    best=None
    for fs in range(max(1, int(np.floor(maximum))), 0, -1):
        scale_cost=float(np.log(fs/source_scale)**2)
        if best is not None and scale_cost>best[0]:
            break
        halo = float(style.outline_width_px)*fs/source_scale
        font = load_font(style.font_key, fs, needs_cjk=needs_cjk_rib, weight=eff_w_rib, required_text=required_text)
        seg, gap = _precompute_token_prefix(flat, font, fs, char_spacing, vertical)
        chords = [(b[1], b[1]+b[3], b[3]) if vertical else (b[0], b[0]+b[2], b[2]) for b in tracks]
        capacities = np.array([b[2] - 2 * halo for b in chords])
        total_advance = seg[-1] + gap[-2]
        fill = min(1., total_advance / max(float(capacities.sum()), np.finfo(float).eps))
        dp = np.full((count + 1, n + 1), np.inf)
        parents = np.full((count + 1, n + 1), -1, int)
        dp[0, 0] = 0
        for k, capacity in enumerate(capacities):
            usable = widths[k] >= fs + 2*halo and capacity > 0
            for i in range(n+1):
                if not np.isfinite(dp[k, i]):
                    continue
                # Translation can use fewer tracks than the original. A tiny
                # punctuation/ruby fragment cannot force the whole paragraph
                # into a one-pixel font; skipping a track never skips tokens.
                skip_cost = fill**2 if usable else 0
                if dp[k,i]+skip_cost < dp[k+1,i]:
                    dp[k+1,i],parents[k+1,i] = dp[k,i]+skip_cost,i
                if not usable:
                    continue
                for j in range(i + 1, n + 1):
                    advance = seg[j] - seg[i] + gap[j-1] - gap[i]
                    if advance > capacity:
                        break
                    if k and flat[i].text[0] in _LINE_START_FORBIDDEN:
                        continue
                    if j < n and flat[j-1].text[-1] in _LINE_END_FORBIDDEN:
                        continue
                    cost = (advance / capacity - fill) ** 2 + count*semantic_penalties[j]
                    # A natural paragraph boundary has zero break penalty.
                    if breaks and j < n and j not in breaks:
                        cost += 1 / n
                    value = dp[k, i] + cost
                    if value < dp[k+1, j]:
                        dp[k+1, j], parents[k+1, j] = value, i
        if np.isfinite(dp[count, n]):
            splits, used, j = [], [], n
            for k in range(count, 0, -1):
                i = parents[k, j]
                if i < j:
                    splits.append(flat[i:j]);used.append(k-1)
                j = i
            used.reverse()
            coords = [tracks[i][0]+tracks[i][2]/2 if vertical else tracks[i][1]+tracks[i][3]/2 for i in used]
            objective=float(dp[count,n])/count+scale_cost
            if best is None or objective<best[0]:
                best=(objective,float(fs),splits[::-1],coords,[chords[i] for i in used])
    if best is not None:
        return best
    raise ValueError("Translated text cannot fit source line geometry without clipping")


def _quadrilateral_layout(tokens, quads, shape, style, required_text, allowed_breaks=None):
    """Fit in each observed line's own coordinates, then map ink to the page."""
    vertical = style.orientation == "vertical"
    reference = np.array([0., 1.]) if vertical else np.array([1., 0.])
    # A detector can split one original row/column into punctuation and word
    # fragments. Weight orientation estimation by fragment span along the
    # reading direction and merge overlapping tracks across all groups.
    def _quad_axis_and_span(points: np.ndarray) -> tuple[np.ndarray, float, float]:
        edges = np.roll(points, -1, axis=0) - points
        lengths = np.linalg.norm(edges, axis=1)
        units = edges / np.maximum(lengths[:, None], np.finfo(float).eps)
        best_i = int(np.argmax(np.abs(units @ reference)))
        u = units[best_i].astype(np.float64)
        if u @ reference < 0:
            u = -u
        v = np.array([u[1], -u[0]]) if vertical else np.array([-u[1], u[0]])
        span_u = float(np.ptp(points @ u))
        span_v = float(np.ptp(points @ v))
        return u, span_u, span_v

    dir_vecs = []
    dir_weights = []
    for quad in quads:
        pts = np.asarray(quad, np.float32)
        u, span_u, _ = _quad_axis_and_span(pts)
        dir_vecs.append(u)
        dir_weights.append(max(span_u, 1.0))
    along_axis = np.sum(np.asarray(dir_vecs) * np.asarray(dir_weights)[:, None], axis=0)
    norm_a = float(np.linalg.norm(along_axis))
    along_axis = (along_axis / norm_a) if norm_a > np.finfo(float).eps else reference.copy()
    if along_axis @ reference < 0:
        along_axis = -along_axis
    # Snap near-horizontal/vertical blocks to canonical axis cleanly
    all_raw_pts = np.vstack([np.asarray(q, np.float32) for q in quads])
    cross_axis_tmp = np.array([along_axis[1], -along_axis[0]]) if vertical else np.array([-along_axis[1], along_axis[0]])
    a_perp = abs(float(along_axis @ np.array([reference[1], -reference[0]])))
    if a_perp <= 0.035 and float(np.ptp(all_raw_pts @ along_axis)) * a_perp <= max(2.5, 0.30 * float(np.ptp(all_raw_pts @ cross_axis_tmp))):
        along_axis = reference.copy()
    cross_axis = np.array([along_axis[1], -along_axis[0]]) if vertical else np.array([-along_axis[1], along_axis[0]])

    grouped: list[list[np.ndarray]] = []
    for quad in sorted(quads, key=lambda q: float(np.min(np.asarray(q, np.float32) @ cross_axis))):
        points = np.asarray(quad, np.float32)
        lo, hi = float((points @ cross_axis).min()), float((points @ cross_axis).max())
        best_grp_idx = -1
        best_overlap = 0.0
        for g_idx, grp in enumerate(grouped):
            prior = max(grp, key=lambda p: float(np.ptp(p @ along_axis)))
            a, b = float((prior @ cross_axis).min()), float((prior @ cross_axis).max())
            overlap = min(hi, b) - max(lo, a)
            min_w = max(min(hi - lo, b - a), 1e-3)
            if overlap > 0.45 * min_w and overlap > best_overlap:
                best_overlap = overlap
                best_grp_idx = g_idx
        if best_grp_idx >= 0:
            grouped[best_grp_idx].append(points)
        else:
            grouped.append([points])

    frames = []
    for group in grouped:
        member_stats = [_quad_axis_and_span(pts) for pts in group]
        max_span = max(sp_u for _, sp_u, _ in member_stats)
        dom_vecs = [u * max(sp_u, 1.0) for u, sp_u, _ in member_stats if sp_u >= 0.5 * max_span]
        u_grp = np.sum(dom_vecs, axis=0)
        u_norm = float(np.linalg.norm(u_grp))
        u_grp = (u_grp / u_norm) if u_norm > np.finfo(float).eps else along_axis.copy()
        if u_grp @ reference < 0:
            u_grp = -u_grp
        all_pts = np.vstack(group)
        # Share the block's consensus principal axis across parallel lines so rotated/diagonal
        # multi-line blocks never drift in angle or misorder across fragments.
        if float(u_grp @ along_axis) >= 0.96:
            u_grp = along_axis.copy()
            v_grp = cross_axis.copy()
        else:
            v_raw = np.array([u_grp[1], -u_grp[0]]) if vertical else np.array([-u_grp[1], u_grp[0]])
            grp_along = float(np.ptp(all_pts @ u_grp))
            grp_cross = float(np.ptp(all_pts @ v_raw))
            u_perp = abs(float(u_grp @ np.array([reference[1], -reference[0]])))
            if u_perp <= 0.035 and grp_along * u_perp <= max(2.5, 0.30 * grp_cross):
                u_grp = reference.copy()
            v_grp = np.array([u_grp[1], -u_grp[0]]) if vertical else np.array([-u_grp[1], u_grp[0]])
        pu = all_pts @ u_grp
        pv = all_pts @ v_grp
        u0, u1 = float(pu.min()), float(pu.max())
        v0, v1 = float(pv.min()), float(pv.max())
        origin = u_grp * u0 + v_grp * v0
        center = u_grp * (0.5 * (u0 + u1)) + v_grp * (0.5 * (v0 + v1))
        frames.append((origin, u_grp, v_grp, max(1.0, u1 - u0), max(1.0, v1 - v0), center))

    # Order frames strictly along the shared cross-axis (top-to-bottom for horizontal, RTL for vertical)
    frames.sort(key=lambda f: (-(f[5] @ cross_axis), f[5] @ along_axis) if vertical else (f[5] @ cross_axis, f[5] @ along_axis))

    # Infer horizontal alignment from substantial line anchors (ignoring short trailing fragments)
    # so a short final line or punctuation box never pulls a left-aligned block off-anchor!
    alignment = 0.5
    max_along_f = max(f[3] for f in frames)
    anchor_frames = [f for f in frames if f[3] >= 0.50 * max_along_f]
    if len(anchor_frames) < 2:
        anchor_frames = frames
    if not vertical and len(frames) > 1:
        anchors = np.array([[f[0] @ along_axis + t * f[3] for t in (0.0, 0.5, 1.0)] for f in anchor_frames])
        spread = np.std(anchors, axis=0)
        best = int(np.argmin(spread))
        # Equal-width rows do not distinguish edge alignment from centering.
        # Prefer the middle when their scatter differs by less than the
        # uncertainty of a sampled stroke edge.
        edge_uncertainty = max(1.0, float(style.stroke_width_px)) / 2
        if spread[1] > spread[best] + edge_uncertainty:
            alignment = (0.0, 0.5, 1.0)[best]
    if style.text_align != "auto":
        alignment = {"start": 0., "center": .5, "end": 1.}[style.text_align]
    if not vertical and len(frames) > 1:
        # Latin cap height is smaller than an em. Use observed baseline spacing
        # as available row height when fitting CJK, rather than treating a thin
        # strip of capital-letter ink as the complete typographic line box.
        locations = np.array([f[5] @ cross_axis for f in frames])
        pitches = np.abs(np.diff(locations))
        for i, frame in enumerate(frames):
            origin, u, v, along, cross, center = frame
            neighbors = [pitches[j] for j in (i - 1, i) if 0 <= j < len(pitches) and pitches[j] > 0]
            if neighbors and along >= cross:
                available = max(cross, min(neighbors))
                frames[i] = (origin - v * (available - cross) / 2, u, v, along, available, center)
        if not style.size_override_px:
            style = style.model_copy(update={"source_font_size_px": float(np.median([f[4] for f in anchor_frames]))})

    block_u_min = float(np.min(all_raw_pts @ along_axis))
    block_u_max = float(np.max(all_raw_pts @ along_axis))
    target_anchor = float(np.median([f[0] @ along_axis + alignment * f[3] for f in anchor_frames]))

    def _side_inset(along_len: float, cross_len: float) -> float:
        return (0.03 * along_len) if (not vertical and along_len >= 2.0 * cross_len) else 0.0

    stride = max(f[4] for f in frames) + 1
    # The ribbon planner reads vertical tracks from right to left. Match its
    # synthetic coordinates to frames already ordered in reading direction.
    tracks = []
    for i, f in enumerate(frames):
        inset = _side_inset(f[3], f[4])
        if vertical:
            tracks.append([(len(frames) - 1 - i) * stride, 0, f[4], f[3]])
        else:
            tracks.append([inset, i * stride, max(1.0, f[3] - 2.0 * inset), f[4]])
    tracking = .04 if style.tracking_em is None else style.tracking_em
    plan = _source_ribbon_plan(tokens, tracks, style, vertical, tracking, required_text, allowed_breaks)
    _, fs, splits, positions, _ = plan
    alpha = np.zeros(shape, np.float32)
    glyphs, rendered = [], []
    centers = np.array([b[0] + b[2] / 2 if vertical else b[1] + b[3] / 2 for b in tracks])
    for position, line_tokens in zip(positions, splits):
        frame = frames[int(np.argmin(np.abs(centers - position)))]
        origin, u, v, along, cross, _ = frame
        line_text = _join_tokens(line_tokens, vertical=vertical)
        ruby_pairs, cursor = [], 0
        for token in line_tokens:
            position = line_text.find(token.text, cursor)
            if token.ruby:
                ruby_pairs.append(RubyPair(base=token.text, ruby=token.ruby, char_start=position, char_end=position + len(token.text)))
            cursor = position + len(token.text)
        height, width = (int(np.ceil(along)), int(np.ceil(cross))) if vertical else (int(np.ceil(cross)), int(np.ceil(along)))
        source_scale = float(style.source_font_size_px) or fs
        local_style = style.model_copy(update={
            "source_font_size_px": fs, "size_override_px": 0.,
            "outline_width_px": float(style.outline_width_px) * fs / source_scale,
            "outer_outline_width_px": float(getattr(style, "outer_outline_width_px", 0.0) or 0.0) * fs / source_scale,
        })
        local_layout, ink = solve_sdf_knuth_plass_layout(
            line_text, ruby_pairs, np.ones((height, width), np.float32), (width / 2, height / 2), local_style,
            enclosed_bubble=False, source_lines=[[0, 0, width, height]],
        )
        if not vertical and np.any(ink > 0):
            _, columns = np.nonzero(ink > 0)
            ink_w = float(columns.max() - columns.min() + 1)
            inset = _side_inset(along, cross)
            frame_u0 = float(origin @ along_axis)
            if len(frames) > 1:
                desired_u_start = target_anchor - alignment * ink_w
                env_lo = block_u_min + inset
                env_hi = max(env_lo, block_u_max - inset - ink_w)
                desired_u_start = float(np.clip(desired_u_start, env_lo, env_hi))
                shift = (desired_u_start - frame_u0) - float(columns.min())
            else:
                shift = alignment * (along - ink_w) - float(columns.min())
            origin = origin + u * shift
        axes = np.column_stack((v, u)) if vertical else np.column_stack((u, v))
        transform = np.column_stack((axes, origin)).astype(np.float32)
        warped = cv2.warpAffine(ink, transform, (shape[1], shape[0]), flags=cv2.INTER_LINEAR)
        alpha = np.maximum(alpha, warped)
        rendered.extend(local_layout.lines)
        for glyph in local_layout.glyphs:
            corners = np.array([[glyph.x,glyph.y],[glyph.x+glyph.w,glyph.y],
                                [glyph.x+glyph.w,glyph.y+glyph.h],[glyph.x,glyph.y+glyph.h]]) @ axes.T + origin
            lo, hi = corners.min(axis=0), corners.max(axis=0)
            glyphs.append(glyph.model_copy(update={"x":float(lo[0]),"y":float(lo[1]),"w":float(hi[0]-lo[0]),"h":float(hi[1]-lo[1])}))
    return TypesetLayout(font_size=fs, reference_font_size_px=style.source_font_size_px, char_spacing=tracking, lines=rendered, glyphs=glyphs,
                         silhouette_score=float(1/(1+plan[0])), ink_density_rendered=float(alpha.mean())), alpha


def _consistent_tilted_enclosed_angle(
    quads: list[list[list[float]]], vertical: bool
) -> float | None:
    if not quads:
        return None
    ref = np.array([0.0, 1.0]) if vertical else np.array([1.0, 0.0])
    angles: list[float] = []
    weights: list[float] = []
    for q in quads:
        pts = np.asarray(q, dtype=np.float64)
        if pts.shape != (4, 2):
            continue
        edges = np.roll(pts, -1, axis=0) - pts
        lengths = np.linalg.norm(edges, axis=1)
        if float(np.max(lengths)) <= 2.0:
            continue
        units = edges / np.maximum(lengths[:, None], 1e-6)
        best_i = int(np.argmax(np.abs(units @ ref)))
        u = units[best_i]
        if float(u @ ref) < 0.0:
            u = -u
        ang = float(np.arctan2(u[1], u[0]) - np.arctan2(ref[1], ref[0]))
        ang = float((ang + np.pi) % (2.0 * np.pi) - np.pi)
        if abs(ang) > 0.5 * np.pi:
            ang -= float(np.sign(ang)) * np.pi
        span = float(np.ptp(pts @ u))
        if span >= 8.0:
            angles.append(ang)
            weights.append(span)
    if not angles:
        return None
    ang_arr = np.asarray(angles, dtype=np.float64)
    w_arr = np.maximum(np.asarray(weights, dtype=np.float64), 1.0)
    mean_ang = float(np.sum(ang_arr * w_arr) / np.sum(w_arr))
    std_deg = float(np.degrees(np.sqrt(np.sum(w_arr * (ang_arr - mean_ang) ** 2) / np.sum(w_arr))))
    deg = float(np.degrees(mean_ang))
    if 10.0 <= abs(deg) <= 45.0 and std_deg <= 8.0:
        return deg
    return None


def _paragraph_cut(text, tokens, segments, fraction):
    """Use only real break positions. Never bisect a ruby, word, or ellipsis."""
    breaks = _semantic_breaks(text, segments, tokens) or set()
    candidates = []
    offset = 0
    for i, token in enumerate(tokens[:-1], 1):
        offset += len(token.leading) + len(token.text)
        left, right = text[:offset].rstrip(), text[offset:].lstrip()
        if not left or not right or left[-1] in _LINE_END_FORBIDDEN or right[0] in _LINE_START_FORBIDDEN:
            continue
        if token.text == "\n":
            return offset
        if left[-1] == right[0] and left[-1] in "…—⋯":
            continue
        if i in breaks or left[-1] in "。！？!?；;…":
            # Prefer completed utterances, then the nearest compatible phrase.
            distance = abs(len(left) / len(text) - fraction)
            candidates.append((left[-1] not in "。！？!?；;…", distance, offset))
    return min(candidates)[-1] if candidates else None


def _split_dialogue_layout(text, tokens, segments, rubies, sdf, style, lines, quads, split, reading_rtl):
    vertical = style.orientation == "vertical"
    groups = split.groups(rtl=vertical if reading_rtl is None else reading_rtl)
    masses = [sum(lines[i][3 if vertical else 2] for i in group) for group in groups]
    cut = _paragraph_cut(text, tokens, segments, masses[0] / sum(masses))
    if cut is None or any(r.char_start < cut < r.char_end for r in rubies):
        return None
    if not vertical and split.axis == 0 and "\n" not in text and text[:cut].rstrip()[-1] not in "，。！？!?；;…,":
        return None
    if not 0 < split.cut < sdf.shape[1 - split.axis]:
        return None
    bounds = [0, cut, len(text)]
    ends = np.cumsum([len(s) for s in segments]) if segments and "".join(segments) == text else []
    ink = np.zeros_like(sdf, dtype=np.float32)
    plans = []
    for k, group in enumerate(groups):
        start, end = bounds[k:k+2]
        start += len(text[start:end]) - len(text[start:end].lstrip())
        end = start + len(text[start:end].rstrip())
        stops = [start, *(int(i) for i in ends if start < i < end), end]
        local_segments = [text[a:b] for a, b in zip(stops, stops[1:])]
        local_rubies = [r.model_copy(update={"char_start": r.char_start-start, "char_end": r.char_end-start})
                        for r in rubies if start <= r.char_start < r.char_end <= end]
        local_lines = [lines[i] for i in group]
        local_quads = [quads[i] for i in group] if quads and len(quads) == len(lines) else []
        region = sdf > 0
        low = group == split.low
        view = region if split.axis == 1 else region.T
        view[slice(split.cut, None) if low else slice(None, split.cut)] = False
        field = fast_edt(np.pad(region, 1))[1:-1, 1:-1]
        y, x = np.unravel_index(field.argmax(), field.shape)
        if not field[y, x]:
            return None
        plan, alpha = solve_sdf_knuth_plass_layout(
            text[start:end], local_rubies, field, (x, y), style, source_lines=local_lines,
            source_quadrilaterals=local_quads, target_segments=local_segments, split_dialogue=False,
        )
        if not np.any(alpha) or np.any((alpha > 0) & ~region):
            return None
        plans.append(plan)
        np.maximum(ink, alpha, out=ink)
    combined = min(plans, key=lambda plan: plan.font_size).model_copy(update={
        "lines": [line for plan in plans for line in plan.lines],
        "glyphs": [glyph for plan in plans for glyph in plan.glyphs],
        "ink_density_rendered": float(ink.mean()),
        "silhouette_score": min(p.silhouette_score for p in plans),
    })
    return combined, ink


def _source_block(lines, vertical, em, sdf):
    """Recover the printed block center and baseline pitch without using the tail."""
    if not lines or em <= 0:
        return None
    cross = 0 if vertical else 1
    main = np.asarray([b for b in lines if len(b) == 4 and b[3-cross] >= b[cross+2] > 0], float)
    if not len(main):
        return None
    thickness = main[:, cross+2]
    main = main[thickness >= np.median(thickness) / 2]
    centers = main[:, :2] + main[:, 2:] / 2
    x, y = np.median(centers, axis=0)
    if not (0 <= x < sdf.shape[1] and 0 <= y < sdf.shape[0] and sdf[int(y), int(x)] > 0):
        return None
    gaps = np.diff(np.sort(centers[:, cross]))
    pitches = gaps[(gaps > em/2) & (gaps < 2*em)]
    pitch = float(np.median(pitches)) / em if pitches.size else None
    return (float(x), float(y)), pitch, 1 + len(pitches)


def solve_sdf_knuth_plass_layout(
    target_text: str,
    ruby_pairs: list[RubyPair],
    sdf: np.ndarray,
    pole_xy: tuple[float, float],
    style: StyleSpec,
    enclosed_bubble: bool = True,
    source_lines: list[list[int]] | None = None,
    source_quadrilaterals: list[list[list[float]]] | None = None,
    target_segments: list[str] | None = None,
    split_dialogue: bool = True,
    reading_rtl: bool | None = None,
) -> tuple[TypesetLayout, np.ndarray]:
    """
    Exact Generalized Knuth-Plass Dynamic Programming Diamond/Ellipsoid Typesetting Solver
    constrained by the bubble's Euclidean Distance Field `sdf`, supporting:
      - Vertical RTL CJK columns (with Unicode Vertical Presentation Forms, Tate-chu-yoko & right-side Ruby)
      - Horizontal LTR/Webtoon rows (with top-side Ruby & word-boundary preservation)
      - Minkowski ribbon SDF clearance & source-scale anchoring
      - Strict JIS X 4051 / GB/T 15834 Kinsoku Shori line-start/line-end rules
    Returns:
      (TypesetLayout, rendered_grayscale_alpha_float32 [0..1] of shape sdf.shape)
    """
    h, w = sdf.shape[:2]
    clean_txt = target_text.strip()
    if not clean_txt:
        return TypesetLayout(lines=[]), np.zeros((h, w), dtype=np.float32)

    vertical = style.orientation == "vertical"
    tokens = _tokenize_with_ruby(clean_txt, ruby_pairs)
    allowed_breaks = _semantic_breaks(clean_txt, target_segments, tokens)
    semantic_penalties=_semantic_break_penalties(len(tokens),allowed_breaks)
    if not tokens:
        return TypesetLayout(lines=[]), np.zeros((h, w), dtype=np.float32)

    if split_dialogue and enclosed_bubble and source_lines and len(source_lines) > 1:
        split = dialogue_split(source_lines, vertical, sdf > 0)
        if split is not None:
            divided = _split_dialogue_layout(clean_txt, tokens, target_segments, ruby_pairs, sdf, style,
                                              source_lines, source_quadrilaterals, split, reading_rtl)
            if divided is not None:
                return divided

    if style.size_override_px:
        style = style.model_copy(update={"source_font_size_px": style.size_override_px})
    # Explicit line breaks and leading require a freely flowing block instead
    # of the single baseline of a detected sign or effect.
    if not enclosed_bubble and (style.leading_em or (style.manual_style and "\n" in clean_txt)):
        source_lines = source_quadrilaterals = None
    if not enclosed_bubble and source_quadrilaterals:
        required = clean_txt + "".join(r.ruby for r in ruby_pairs)
        if vertical:
            required = required.translate(_VERTICAL_PUNCT_MAP)
        try:
            return _quadrilateral_layout(tokens, source_quadrilaterals, (h, w), style, required, allowed_breaks)
        except ValueError:
            pass

    if enclosed_bubble and source_quadrilaterals:
        tilt_deg = _consistent_tilted_enclosed_angle(source_quadrilaterals, vertical=vertical)
        if tilt_deg is not None:
            pad = max(h, w) // 2
            cx_pad = float(pole_xy[0]) + float(pad)
            cy_pad = float(pole_xy[1]) + float(pad)
            sdf_pad = np.pad(sdf, ((pad, pad), (pad, pad)), mode="constant", constant_values=0.0)
            m_fwd = cv2.getRotationMatrix2D((cx_pad, cy_pad), tilt_deg, 1.0)
            sdf_rot = cv2.warpAffine(
                sdf_pad,
                m_fwd,
                (w + 2 * pad, h + 2 * pad),
                flags=cv2.INTER_LINEAR,
                borderMode=cv2.BORDER_CONSTANT,
                borderValue=0.0,
            )
            rot_layout, rot_alpha = solve_sdf_knuth_plass_layout(
                target_text=target_text,
                ruby_pairs=ruby_pairs,
                sdf=sdf_rot,
                pole_xy=(cx_pad, cy_pad),
                style=style,
                enclosed_bubble=True,
                source_lines=None,
                source_quadrilaterals=None,
                target_segments=target_segments,
            )
            m_back = cv2.getRotationMatrix2D((cx_pad, cy_pad), -tilt_deg, 1.0)
            m_back[0, 2] -= float(pad)
            m_back[1, 2] -= float(pad)
            glyph_alpha = cv2.warpAffine(
                rot_alpha,
                m_back,
                (w, h),
                flags=cv2.INTER_LINEAR,
                borderMode=cv2.BORDER_CONSTANT,
                borderValue=0.0,
            )
            glyph_alpha = np.where(sdf > 0.0, np.clip(glyph_alpha, 0.0, 1.0), 0.0).astype(np.float32)
            mapped_glyphs: list[GlyphBox] = []
            for g in rot_layout.glyphs:
                corners = np.array(
                    [
                        [g.x, g.y, 1.0],
                        [g.x + g.w, g.y, 1.0],
                        [g.x + g.w, g.y + g.h, 1.0],
                        [g.x, g.y + g.h, 1.0],
                    ],
                    dtype=np.float64,
                )
                pts = corners @ m_back.T
                lo, hi = pts.min(axis=0), pts.max(axis=0)
                mapped_glyphs.append(
                    g.model_copy(
                        update={
                            "x": float(lo[0]),
                            "y": float(lo[1]),
                            "w": float(hi[0] - lo[0]),
                            "h": float(hi[1] - lo[1]),
                        }
                    )
                )
            rot_layout.glyphs = mapped_glyphs
            rot_layout.ink_density_rendered = float(np.sum(glyph_alpha)) / max(float(h * w), 1.0)
            return rot_layout, glyph_alpha

    max_sdf = float(np.max(sdf))
    s0 = float(getattr(style, "source_font_size_px", 0.0) or 0.0)
    outline_pad = (float(style.outline_width_px) + 0.5) if float(style.outline_width_px) > 0.25 else 0.0
    source_block = _source_block(source_lines, vertical, s0, sdf) if enclosed_bubble else None
    if enclosed_bubble:
        base_margin = max(0.18 * max_sdf, 0.22 * s0)
        if source_block:
            # On a narrow paper strip an em-based margin on both sides can
            # consume the space for an entire row. Reserve the measured ink
            # radius, plus the outline, before considering additional padding.
            spare = max_sdf - s0 * source_block[2] / 2
            base_margin = min(base_margin, max(style.stroke_width_px / 2, spare))
        margin = min(base_margin + outline_pad, 0.34 * max_sdf)
    else:
        margin = min(max(0.08 * max_sdf, outline_pad), 0.18 * max_sdf)
    safe_mask = sdf > margin
    if np.count_nonzero(safe_mask) < 16:
        margin = 0.0
        safe_mask = sdf > 0.0

    geom_max_fs = max(11.0, min(float(min(h, w)) * 0.65, max(8.0, (max_sdf - margin) * 1.35)))
    if source_block:
        geom_max_fs = max(geom_max_fs, min(s0, 2 * (max_sdf - margin)))
    single_column_span = range(0)
    if enclosed_bubble and vertical and s0 > geom_max_fs and not ruby_pairs and "\n" not in clean_txt:
        px, py = pole_xy
        left, right, width_at_pole = _ribbon_chord_bounds_at(sdf, margin, py, 0.0, px, False, safe_mask)
        _, _, height_at_pole = _ribbon_chord_bounds_at(sdf, margin, px, 0.0, py, True, safe_mask)
        if geom_max_fs < width_at_pole < 2 * s0 and height_at_pole > width_at_pole:
            # A single column can use the measured interior width. Its actual
            # length and clearance are checked by the ribbon search below.
            geom_max_fs = width_at_pole
            single_column_span = range(int(left), int(right))
    if source_block and source_block[2] == 1 and not ruby_pairs and "\n" not in clean_txt:
        # A source anchor close to a curved wall can be just outside the
        # longest safe ribbon. Search the nearby interior before breaking it.
        along = source_block[0][1 if vertical else 0]
        cross = source_block[0][0 if vertical else 1]
        start, end, _ = _ribbon_chord_bounds_at(sdf, margin, along, 0, cross, not vertical, safe_mask)
        single_column_span = range(int(start), int(end))
    if s0 > 4.0 or style.size_override_px:
        scale_up = (0.96 if vertical else 0.92) if enclosed_bubble else 0.96
        max_up = 1.02
        raw_target = min(geom_max_fs, s0 if source_block else s0 * scale_up)
        max_fs = max(9.5, min(geom_max_fs, s0 * max_up))
        if style.size_override_px:
            raw_target = max_fs = min(s0, max(float(h), float(w)))
        min_fs = max(8.5, min(raw_target * 0.52, max_fs * 0.55))
        floor = 1 if style.size_override_px else 8
        hi_int = max(floor, int(round(max_fs)))
        lo_int = max(floor, min(hi_int, int(np.floor(min_fs))))
        target_fs = float(np.clip(round(raw_target), lo_int, hi_int))
        fs_candidates = np.arange(hi_int, lo_int - 1, -1, dtype=np.float64)
    else:
        max_fs = geom_max_fs
        target_fs = max_fs * 0.72
        min_fs = max(8.0, min(11.0, max_fs * 0.32))
        fs_candidates = np.linspace(max_fs, min_fs, 15)

    line_spacing = 1.22 if not ruby_pairs else 1.52
    char_spacing = .04 if style.tracking_em is None else style.tracking_em
    pole_x, pole_y = pole_xy
    if source_block:
        (pole_x, pole_y), pitch, source_count = source_block
        if pitch is not None:
            # Leave a full em for each line and reserve the ruby band.
            line_spacing = max(1.0 + char_spacing + (0.48 if ruby_pairs else 0.0), pitch)
    if style.leading_em:
        line_spacing = max(style.leading_em, 1.48 if ruby_pairs else .85)
    n_tok = len(tokens)

    best_plan = None  # (total_score, font_size, line_token_slices, line_coords, chords)

    has_cjk = any(_is_cjk_char(ch) for ch in clean_txt) or any(
        any(_is_cjk_char(ch) for ch in rp.ruby) for rp in (ruby_pairs or [])
    )
    required_text = (clean_txt + "".join(rp.ruby for rp in ruby_pairs)).translate(_VERTICAL_PUNCT_MAP) if vertical else clean_txt + "".join(rp.ruby for rp in ruby_pairs)
    eff_weight = _resolve_style_weight(style, target_fs, needs_cjk=has_cjk, required_text=required_text)
    if not enclosed_bubble and source_lines:
        try:
            best_plan = _source_ribbon_plan(tokens, source_lines, style, vertical, char_spacing, required_text, allowed_breaks)
        except ValueError:
            best_plan = None
    for fs in ([] if best_plan is not None else fs_candidates):
        fs_f = float(fs)
        if s0 > 4.0 and fs_f < target_fs and best_plan is not None:
            err_lb = fs_f - target_fs
            lb_obj = 3.5 * ((err_lb / max(target_fs, 1.0)) ** 2) - 0.12 * (fs_f / max(target_fs, 1.0))
            if lb_obj >= best_plan[0]:
                break
        font = load_font(style.font_key, fs_f, needs_cjk=has_cjk, weight=eff_weight, required_text=required_text)
        pref_seg, pref_gap = _precompute_token_prefix(tokens, font, fs_f, char_spacing, vertical=vertical)
        # Full-width punctuation has trailing white space. At the final edge
        # of a narrow caption, only its printed extent needs to fit the chord.
        if source_block and not vertical and not ruby_pairs and tokens[-1].text in "，。！？；：":
            right = _font_tight_bbox(font, tokens[-1].text)[2]
            pref_seg[-1] -= max(0, pref_seg[-1] - pref_seg[-2] - right)
        step_cross = fs_f * line_spacing

        cross_span_start, cross_span_end, cross_cap = _ribbon_chord_bounds_at(
            sdf,
            margin,
            pole_y if vertical else pole_x,
            half_thick=0.45 * fs_f,
            pole_along=pole_x if vertical else pole_y,
            vertical=(not vertical),
            valid_mask=safe_mask,
        )
        if cross_cap <= fs_f * 0.75:
            cross_cap = float(w if vertical else h)
            cross_span_start = 0.0
            cross_span_end = cross_cap

        max_lines = max(1, min(n_tok, int(np.floor((cross_cap + 0.20 * fs_f) / step_cross))))

        for K in range(1, max_lines + 1):
            ruby_headroom = (0.48 * fs_f) if (not vertical and ruby_pairs) else 0.0
            center_c = pole_x if vertical else pole_y
            c_min_allowed = cross_span_start + 0.5 * fs_f + ruby_headroom
            c_max_allowed = cross_span_end - 0.5 * fs_f
            half_span = 0.5 * (K - 1) * step_cross
            if c_max_allowed - half_span >= c_min_allowed + half_span:
                block_center = float(
                    np.clip(center_c, c_min_allowed + half_span, c_max_allowed - half_span)
                )
            else:
                block_center = 0.5 * (cross_span_start + ruby_headroom + cross_span_end)

            # When a caption shrinks, retain the observed baseline pitch if
            # both outer rows still have clearance at the original center.
            step = step_cross
            if source_block and K == source_count and K > 1 and pitch and not ruby_pairs and not style.leading_em:
                native_span = (K - 1) * pitch * s0 / 2
                if half_span <= native_span <= min(center_c - c_min_allowed, c_max_allowed - center_c):
                    step, block_center = pitch * s0, center_c
            line_coords: list[float] = []
            chords: list[tuple[float, float, float]] = []
            feasible_chords = True
            for k in range(K):
                offset = (k - 0.5 * (K - 1)) * step
                c_pos = (block_center - offset) if vertical else (block_center + offset)
                s_c, e_c, len_c = _ribbon_chord_bounds_at(
                    sdf,
                    margin,
                    c_pos - (0.5 * ruby_headroom if not vertical else 0.0),
                    half_thick=0.46 * fs_f + (0.5 * ruby_headroom if not vertical else 0.0),
                    pole_along=pole_y if vertical else pole_x,
                    vertical=vertical,
                    valid_mask=safe_mask,
                )
                if K == 1 and single_column_span:
                    required = pref_seg[-1] + pref_gap[-2]
                    if len_c < required <= (h if vertical else w):
                        # Sliding minimum over the glyph-height band finds every
                        # admissible cross coordinate in one raster pass.
                        radius = int(np.ceil(0.46 * fs_f))
                        band = 2 * radius + 1
                        span = int(np.ceil(required))
                        kernel = (band, span) if not vertical else (span, band)
                        fits = cv2.erode(safe_mask.astype(np.uint8), np.ones(kernel, np.uint8),
                                         borderType=cv2.BORDER_CONSTANT, borderValue=0)
                        candidates = np.flatnonzero(fits.any(axis=0 if vertical else 1))
                        candidates = candidates[(candidates >= single_column_span.start) &
                                                (candidates < single_column_span.stop)]
                        if candidates.size:
                            c_pos = float(candidates[np.argmin(np.abs(candidates - c_pos))])
                            s_c, e_c, len_c = _ribbon_chord_bounds_at(
                                sdf, margin, c_pos, 0.46 * fs_f, pole_y if vertical else pole_x, vertical, safe_mask,
                            )
                if len_c < fs_f * 0.90:
                    feasible_chords = False
                    break
                line_coords.append(c_pos)
                chords.append((s_c, e_c, len_c))
            if not feasible_chords:
                continue

            max_chord_k = max((c[2] for c in chords), default=1.0)
            nat_fill = min(0.84, max(0.16, (n_tok * fs_f) / max(float(K) * max_chord_k, 1.0)))
            taus = []
            for k in range(K):
                if K <= 2:
                    t_base = 0.84
                else:
                    u = (k - 0.5 * (K - 1)) / (0.5 * K + 0.25)
                    t_base = float(0.88 * np.sqrt(max(0.25, 1.0 - u * u)))
                taus.append((0.5 * t_base + 0.5 * nat_fill) if (s0 > 4.0 and enclosed_bubble) else t_base)

            INF = 1e18
            dp = np.full((K + 1, n_tok + 1), INF, dtype=np.float64)
            parent = np.full((K + 1, n_tok + 1), -1, dtype=np.int32)
            dp[0, 0] = 0.0

            for k in range(K):
                chord_len = chords[k][2]
                tau_k = taus[k]
                for i in range(k, n_tok):
                    if dp[k, i] >= INF * 0.5:
                        continue
                    start_i = i
                    while start_i < n_tok and tokens[start_i].text == "\n":
                        start_i += 1
                    for j in range(start_i + 1, n_tok + 1):
                        if (n_tok - j) < (K - 1 - k):
                            break
                        if tokens[j - 1].text == "\n" and j > start_i + 1:
                            break
                        if tokens[j - 1].text == "\n":
                            continue

                        adv = float(
                            (pref_seg[j] - pref_seg[start_i])
                            + (pref_gap[j - 1] - pref_gap[start_i])
                        )
                        if adv > chord_len * 1.00:
                            break
                        sub_toks = tokens[start_i:j]

                        fill_ratio = adv / max(chord_len, 1.0)
                        shape_cost = 4.0 * ((fill_ratio - tau_k) ** 2)

                        kinsoku_pen = 0.0
                        first_ch = sub_toks[0].text[0]
                        last_ch = sub_toks[-1].text[-1]
                        if k > 0 and first_ch in _LINE_START_FORBIDDEN:
                            kinsoku_pen += 25.0
                        if j < n_tok and last_ch in _LINE_END_FORBIDDEN:
                            kinsoku_pen += 25.0

                        orphan_pen = 0.0
                        if k == K - 1 and K >= 2 and len(sub_toks) == 1 and len(sub_toks[0].text) == 1 and n_tok >= 5:
                            orphan_pen += 2.2

                        # Visual badness is averaged over rows below; splitting
                        # a word must not become cheaper simply by adding rows.
                        cand_cost = dp[k, i] + shape_cost + kinsoku_pen + orphan_pen + K*semantic_penalties[j]
                        if cand_cost < dp[k + 1, j]:
                            dp[k + 1, j] = cand_cost
                            parent[k + 1, j] = i

            if dp[K, n_tok] < INF * 0.5:
                mean_badness = dp[K, n_tok] / float(K)
                if s0 > 4.0:
                    err_fs = fs_f - target_fs
                    w_scale = 16.0 if err_fs > 0.0 else 3.5
                    scale_pen = w_scale * ((err_fs / max(target_fs, 1.0)) ** 2)
                    size_bonus = 0.12 * (min(fs_f, target_fs) / max(target_fs, 1.0))
                    total_obj = mean_badness + scale_pen - size_bonus
                    if source_block:
                        # Match the printed line count when it fits. A longer
                        # translation may still add lines to maintain type size.
                        total_obj += np.log(K / source_count) ** 2
                else:
                    size_reward = 1.6 * (fs_f / max(max_fs, 1.0))
                    total_obj = mean_badness - size_reward
                if style.size_override_px and best_plan is not None and fs_f < best_plan[1]:
                    break
                if best_plan is None or total_obj < best_plan[0]:
                    splits: list[list[_Token]] = []
                    curr = n_tok
                    for k_rev in range(K, 0, -1):
                        prev = int(parent[k_rev, curr])
                        splits.append([t for t in tokens[prev:curr] if t.text != "\n"])
                        curr = prev
                    splits.reverse()
                    best_plan = (total_obj, fs_f, splits, line_coords, chords)

        if style.size_override_px and best_plan is not None:
            break
        if s0 <= 4.0 and best_plan is not None and best_plan[1] >= fs_f and best_plan[0] < -0.6:
            break

    # Fallback multi-line balanced shrink if text is slightly tighter than min_fs (never overflow 1 single line!)
    if best_plan is None:
        clean_toks = [t for t in tokens if t.text != "\n"]
        fallback_units = [[token] for token in clean_toks]
        cross_s, cross_e, cross_c = _ribbon_chord_bounds_at(
            sdf,
            0.0,
            pole_y if vertical else pole_x,
            half_thick=0.35 * min_fs,
            pole_along=pole_x if vertical else pole_y,
            vertical=(not vertical),
        )
        if cross_c <= min_fs * 0.75:
            cross_c = float(w if vertical else h)
            cross_s, cross_e = 0.0, cross_c
        k_fb = max(1, min(len(fallback_units), int(np.floor((cross_c + 0.25 * min_fs) / (min_fs * 1.12)))))
        splits_fb: list[list[_Token]] = []
        for k_i in range(k_fb):
            i0 = (k_i * len(fallback_units)) // k_fb
            i1 = ((k_i + 1) * len(fallback_units)) // k_fb
            if i1 > i0:
                splits_fb.append([token for unit in fallback_units[i0:i1] for token in unit])
        if "\n" in clean_txt:
            # Keep author-specified breaks even below the normal size search range.
            splits_fb = [[]]
            for token in tokens:
                if token.text == "\n":
                    splits_fb.append([])
                else:
                    splits_fb[-1].append(token)
        k_fb = len(splits_fb)
        center_c = 0.5 * (cross_s + cross_e)
        step_fb = min(min_fs * (style.leading_em or 1.12), cross_c / max(float(k_fb), 1.0))
        coords_fb: list[float] = []
        chords_fb: list[tuple[float, float, float]] = []
        min_chord_fb = float(h if vertical else w)
        for k_i in range(k_fb):
            off = (k_i - 0.5 * (k_fb - 1)) * step_fb
            cp = (center_c - off) if vertical else (center_c + off)
            sc, ec, lc = _ribbon_chord_bounds_at(
                sdf,
                0.0,
                cp,
                half_thick=0.35 * min_fs,
                pole_along=pole_y if vertical else pole_x,
                vertical=vertical,
            )
            if lc <= 1.0:
                sc, ec, lc = 0.0, float(h if vertical else w), float(h if vertical else w)
            coords_fb.append(cp)
            chords_fb.append((sc, ec, lc))
            min_chord_fb = min(min_chord_fb, lc)
        # Fit the actual glyph advances, including Latin kerning, spaces and
        # ruby. A fixed minimum font size could silently clip an unbreakable
        # proper name or model-supplied linguistic unit.
        max_fb = min(min_fs, step_fb, style.size_override_px or min_fs)
        for fs_fb in range(max(1, int(np.floor(max_fb))), 0, -1):
            font_fb = load_font(style.font_key, fs_fb, needs_cjk=has_cjk, weight=eff_weight, required_text=required_text)
            if all(_measure_token_run(line, font_fb, fs_fb, char_spacing, vertical)
                   <= chord[2] for line, chord in zip(splits_fb, chords_fb)):
                break
        else:
            raise ValueError("Complete translation cannot fit without clipping at the available raster resolution")
        best_plan = (0.0, fs_fb, splits_fb, coords_fb, chords_fb)

    _, opt_fs, opt_splits, opt_coords, opt_chords = best_plan
    if source_block and len(opt_coords) > 1:
        line_spacing = float(np.median(np.abs(np.diff(opt_coords)))) / opt_fs
    render_weight = _resolve_style_weight(style, opt_fs, needs_cjk=has_cjk, required_text=required_text)
    main_font = load_font(style.font_key, opt_fs, needs_cjk=has_cjk, weight=render_weight, required_text=required_text)
    ruby_fs = max(7.0, opt_fs * 0.46)
    ruby_font = load_font(style.font_key, ruby_fs, needs_cjk=has_cjk, weight=render_weight, required_text=required_text)

    # Render sharp 2x supersampled anti-aliased grayscale alpha canvas for sub-pixel typography fidelity!
    ss = 2
    canvas_img = Image.new("L", (w * ss, h * ss), 0)
    draw = ImageDraw.Draw(canvas_img)
    main_font_ss = load_font(style.font_key, opt_fs * ss, needs_cjk=has_cjk, weight=render_weight, required_text=required_text)
    ruby_font_ss = load_font(style.font_key, ruby_fs * ss, needs_cjk=has_cjk, weight=render_weight, required_text=required_text)

    glyph_boxes: list[GlyphBox] = []
    rendered_lines: list[str] = []

    for k, line_toks in enumerate(opt_splits):
        line_str = _join_tokens(line_toks, vertical=vertical)
        rendered_lines.append(line_str)
        c_pos = opt_coords[k]
        s_c, e_c, _ = opt_chords[k]
        adv = _measure_token_run(line_toks, main_font, opt_fs, char_spacing, vertical=vertical)
        cursor = s_c + style.outline_width_px if not enclosed_bubble else 0.5 * (s_c + e_c) - 0.5 * adv
        if source_block and e_c - s_c >= adv:
            anchor = pole_y if vertical else pole_x
            cursor = float(np.clip(anchor - adv/2, s_c, e_c - adv))
        elif source_block and not vertical and line_toks[-1].text in "，。！？；：":
            cursor = s_c
        if style.text_align != "auto" and e_c - s_c >= adv:
            align = {"start": 0., "center": .5, "end": 1.}[style.text_align]
            inset = 0. if enclosed_bubble else min(style.outline_width_px, (e_c - s_c - adv) / 2)
            cursor = s_c + inset + align * (e_c - s_c - adv - 2 * inset)
        if not vertical:
            # Keep punctuation and CJK on one font baseline. Per-character
            # top anchoring moved commas, periods and ellipses to cap height.
            line_bbox = _font_bbox(main_font_ss, line_str, anchor="ls")
            baseline = c_pos-(line_bbox[1]+line_bbox[3])/(2*ss)

        for token_index,tok in enumerate(line_toks):
            t_str = tok.text.translate(_VERTICAL_PUNCT_MAP) if vertical else tok.text
            seg_start = cursor
            if vertical:
                if _is_tcy_token(tok, True):
                    # Render short ASCII digits/punct or 2-char emphasis pairs horizontally (Tate-chu-yoko)
                    tcy_txt = _tcy_draw_text(tok)
                    if tok.text in _TCY_FULLWIDTH_PAIRS:
                        tcy_scale = 0.88
                    else:
                        tcy_scale = 1.0 if len(tcy_txt) == 1 else (0.78 if len(tcy_txt) == 2 else 0.60)
                    tcy_font_ss = load_font(
                        style.font_key,
                        opt_fs * tcy_scale * ss,
                        needs_cjk=has_cjk,
                        weight=render_weight,
                        required_text=tcy_txt,
                    )
                    bb = _font_bbox(tcy_font_ss, tcy_txt)
                    gw = float(bb[2] - bb[0]) / ss
                    if gw > opt_fs * 0.98:
                        tcy_scale *= (opt_fs * 0.96) / gw
                        tcy_font_ss = load_font(
                            style.font_key,
                            opt_fs * tcy_scale * ss,
                            needs_cjk=has_cjk,
                            weight=render_weight,
                            required_text=tcy_txt,
                        )
                        bb = _font_bbox(tcy_font_ss, tcy_txt)
                        gw = float(bb[2] - bb[0]) / ss
                    gh = float(bb[3] - bb[1]) / ss
                    gx = c_pos - 0.5 * gw - float(bb[0]) / ss
                    gy = cursor + 0.5 * (opt_fs - gh) - float(bb[1]) / ss
                    draw.text((gx * ss, gy * ss), tcy_txt, fill=255, font=tcy_font_ss)
                    glyph_boxes.append(GlyphBox(char=tok.text, x=float(c_pos - 0.5 * gw), y=float(cursor), w=gw, h=opt_fs, font_size=opt_fs, is_ruby=False))
                    cursor += opt_fs * (1.0 + char_spacing)
                else:
                    for ci, ch in enumerate(t_str):
                        next_ch = t_str[ci + 1] if ci + 1 < len(t_str) else None
                        draw_ch, ch_h, gap, is_corner = _vertical_char_metrics(
                            ch, next_ch, main_font, opt_fs, char_spacing, has_next=True
                        )
                        bb = _font_bbox(main_font_ss, draw_ch)
                        gw = float(bb[2] - bb[0]) / ss
                        gh = float(bb[3] - bb[1]) / ss
                        if is_corner:
                            target_cx = c_pos + opt_fs * (0.24 if draw_ch in ("︐", "︑", "︒") else 0.20)
                            gx = target_cx - 0.5 * gw - float(bb[0]) / ss
                            gy = cursor + 0.46 * ch_h - 0.5 * gh - float(bb[1]) / ss
                            box_x = float(target_cx - 0.5 * gw)
                        elif draw_ch in _VERTICAL_CENTERED_PUNCT:
                            tbb = _font_tight_bbox(main_font_ss, draw_ch)
                            tw_g = float(tbb[2] - tbb[0]) / ss
                            th_g = float(tbb[3] - tbb[1]) / ss
                            gx = c_pos - 0.5 * (tbb[0] + tbb[2]) / ss
                            gy = cursor + 0.5 * ch_h - 0.5 * (tbb[1] + tbb[3]) / ss
                            box_x = float(c_pos - 0.5 * tw_g)
                            gw = tw_g
                        elif draw_ch in _VERTICAL_CORNER_BRACKETS:
                            tbb = _font_tight_bbox(main_font_ss, draw_ch)
                            gx = c_pos - 0.5 * gw - float(bb[0]) / ss
                            gy = cursor + 0.5 * ch_h - 0.5 * (tbb[1] + tbb[3]) / ss
                            box_x = float(c_pos - 0.5 * gw)
                        else:
                            gx = c_pos - 0.5 * gw - float(bb[0]) / ss
                            gy = cursor + 0.5 * (ch_h - gh) - float(bb[1]) / ss
                            box_x = float(c_pos - 0.5 * gw)
                        draw.text((gx * ss, gy * ss), draw_ch, fill=255, font=main_font_ss)
                        glyph_boxes.append(GlyphBox(char=ch, x=box_x, y=float(cursor), w=gw, h=ch_h, font_size=opt_fs, is_ruby=False))
                        cursor += ch_h + gap

                if tok.ruby:
                    span_mid_y = 0.5 * (seg_start + cursor - opt_fs * char_spacing)
                    r_str = tok.ruby.translate(_VERTICAL_PUNCT_MAP)
                    r_total_h = len(r_str) * ruby_fs
                    ry = span_mid_y - 0.5 * r_total_h
                    rx_center = c_pos + 0.52 * opt_fs + 0.50 * ruby_fs
                    for rch in r_str:
                        rbb = _font_bbox(ruby_font_ss, rch)
                        rw = float(rbb[2] - rbb[0]) / ss
                        draw.text(((rx_center - 0.5 * rw - float(rbb[0]) / ss) * ss, (ry - float(rbb[1]) / ss) * ss), rch, fill=255, font=ruby_font_ss)
                        glyph_boxes.append(GlyphBox(char=rch, x=float(rx_center - 0.5 * rw), y=float(ry), w=rw, h=ruby_fs, font_size=ruby_fs, is_ruby=True))
                        ry += ruby_fs
            else:
                gy = c_pos - 0.5 * opt_fs
                if tok.is_cjk:
                    for ch in t_str:
                        adv_ch = _text_advance(main_font,ch)
                        draw.text((cursor * ss, baseline * ss), ch, fill=255, font=main_font_ss, anchor="ls")
                        glyph_boxes.append(GlyphBox(char=ch, x=float(cursor), y=float(gy), w=adv_ch, h=opt_fs, font_size=opt_fs, is_ruby=False))
                        cursor += adv_ch + opt_fs * char_spacing
                    cursor -= opt_fs * char_spacing
                else:
                    # Render non-CJK / Latin word runs atomically so native kerning & ligatures remain intact
                    run_adv = _text_advance(main_font,t_str)
                    draw.text((cursor * ss, baseline * ss), t_str, fill=255, font=main_font_ss, anchor="ls")
                    prev_prefix = 0.0
                    for idx_c, ch in enumerate(t_str):
                        next_prefix = _text_advance(main_font,t_str[: idx_c + 1])
                        ch_w = max(1.0, next_prefix - prev_prefix)
                        glyph_boxes.append(
                            GlyphBox(char=ch, x=float(cursor + prev_prefix), y=float(gy), w=ch_w, h=opt_fs, font_size=opt_fs, is_ruby=False)
                        )
                        prev_prefix = next_prefix
                    cursor += run_adv

                if tok.ruby:
                    span_mid_x = 0.5 * (seg_start + cursor)
                    r_total_w = _text_advance(ruby_font,tok.ruby)
                    rx = max(0.0, span_mid_x - 0.5 * r_total_w)
                    ry = max(0.0, c_pos - 0.55 * opt_fs - ruby_fs)
                    draw.text((rx * ss, ry * ss), tok.ruby, fill=255, font=ruby_font_ss)
                    glyph_boxes.append(GlyphBox(char=tok.ruby, x=float(rx), y=float(ry), w=r_total_w, h=ruby_fs, font_size=ruby_fs, is_ruby=True))
                if token_index+1 < len(line_toks):
                    cursor += _token_gap(tok, line_toks[token_index+1], main_font, opt_fs, char_spacing, False)

    downsampled = canvas_img.resize((w, h), resample=Image.Resampling.BOX)
    glyph_alpha = np.asarray(downsampled, dtype=np.float32) / 255.0

    sil_score = float(np.clip(1.0 / (1.0 + max(0.0, best_plan[0] + 1.6)), 0.0, 1.0))
    ink_rendered = float(np.sum(glyph_alpha)) / max(float(h * w), 1.0)
    layout = TypesetLayout(
        font_size=opt_fs,
        line_spacing=line_spacing,
        char_spacing=char_spacing,
        lines=rendered_lines,
        silhouette_score=sil_score,
        ink_density_rendered=ink_rendered,
        glyphs=glyph_boxes,
    )
    return layout, glyph_alpha


def conserve_optical_ink_mass(
    glyph_alpha: np.ndarray,
    style: StyleSpec,
    over_artwork: bool,
) -> tuple[np.ndarray, StyleSpec]:
    r"""
    Exact Optical Ink-Mass Conservation Law via Brent's Root-Finding (`scipy.optimize.brentq`)
    on the Euclidean Signed Distance Field of the rendered strokes!
    When sparse katakana SFX (`ドーン`) is localized into dense multi-stroke Hanzi (`轰隆隆`) over artwork,
    prevents black-brick visual crushing by solving for the exact hollow shell thickness t* (or halftone core)
    such that:
        (1 / |A|) * \int_A alpha_compensated(x; t*) dx == rho_orig
    """
    h, w = glyph_alpha.shape[:2]
    area = max(float(h * w), 1.0)
    rho_solid = float(np.sum(glyph_alpha)) / area
    rho_target = float(style.ink_density_orig)

    updated = style.model_copy(deep=True)
    explicit_hollow = updated.hollow_mode in ("double_outline_hollow", "halftone_core")
    needs_compensation = explicit_hollow or (
        over_artwork
        and float(updated.stroke_width_px) >= 4.2
        and rho_target > 0.015
        and rho_solid > 1.35 * rho_target
    )

    if not needs_compensation or rho_solid <= 1e-4:
        return glyph_alpha, updated
    if (not explicit_hollow) and abs(rho_solid - rho_target) <= max(1e-3, 0.05 * rho_target):
        return glyph_alpha, updated

    base_bin = glyph_alpha >= 0.45
    if not np.any(base_bin):
        return glyph_alpha, updated

    # Derive crop bounds from all nonzero ink support so faint disconnected components are preserved
    nz_y, nz_x = np.nonzero(glyph_alpha > 1e-4)
    if nz_y.size == 0:
        return glyph_alpha, updated
    y0 = max(0, int(nz_y.min()) - 2)
    y1 = min(h, int(nz_y.max()) + 3)
    x0 = max(0, int(nz_x.min()) - 2)
    x1 = min(w, int(nz_x.max()) + 3)
    ch, cw = y1 - y0, x1 - x0
    bin_c = base_bin[y0:y1, x0:x1]
    alpha_c = glyph_alpha[y0:y1, x0:x1]
    pad_bin = np.pad(bin_c, ((1, 1), (1, 1)), mode="constant", constant_values=False)
    d_in = fast_edt(pad_bin)[1:-1, 1:-1].astype(np.float32)
    max_depth = float(np.max(d_in))

    def _embed(crop_res: np.ndarray) -> np.ndarray:
        out = np.zeros_like(glyph_alpha)
        out[y0:y1, x0:x1] = crop_res
        return out

    if updated.hollow_mode == "halftone_core" or (
        (explicit_hollow or max_depth >= 4.0) and max_depth >= 2.2 and updated.hollow_mode != "stroke_thinned"
    ):
        if updated.hollow_mode == "halftone_core":
            # Periodic 45-degree halftone dot core inside thick strokes + crisp outer rim!
            yy, xx = np.meshgrid(
                np.arange(y0, y1, dtype=np.float32),
                np.arange(x0, x1, dtype=np.float32),
                indexing="ij",
            )
            u_rot = (xx + yy) / np.sqrt(2.0)
            v_rot = (xx - yy) / np.sqrt(2.0)
            dot_period = max(3.5, 0.85 * max_depth)
            carrier = 0.5 * (np.cos(2.0 * np.pi * u_rot / dot_period) * np.cos(2.0 * np.pi * v_rot / dot_period) + 1.0)
            rim = np.clip(2.0 - d_in, 0.0, 1.0) * alpha_c

            def mass_err_ht(thresh: float) -> float:
                dots = (carrier >= thresh).astype(np.float32) * alpha_c
                comb = np.maximum(rim, dots)
                return float(np.sum(comb)) / area - rho_target

            f_low, f_high = mass_err_ht(0.99), mass_err_ht(0.01)
            if f_low <= 0.0 <= f_high:
                t_opt = float(brentq(mass_err_ht, 0.01, 0.99, xtol=1e-3))
            else:
                t_opt = 0.55
            dots_opt = (carrier >= t_opt).astype(np.float32) * alpha_c
            return _embed(np.maximum(rim, dots_opt)), updated

        # Hollow double-outline shell: keep outer shell 0 < d_in <= t*, making core transparent (alpha=0)
        # so underlying character eyes/lines remain visible through the glyph!
        def shell_alpha(thickness: float) -> np.ndarray:
            # Smooth 1px anti-aliased inner wall at d_in == thickness
            inner_keep = np.clip(thickness + 0.5 - d_in, 0.0, 1.0)
            return alpha_c * inner_keep

        def mass_err(thickness: float) -> float:
            return float(np.sum(shell_alpha(thickness))) / area - rho_target

        t_min = 0.85
        err_min = mass_err(t_min)
        err_max = mass_err(max_depth + 1.0)
        if err_min <= 0.0 <= err_max:
            t_star = float(brentq(mass_err, t_min, max_depth + 1.0, xtol=1e-3))
        else:
            t_star = max(t_min, 1.35)

        updated.hollow_mode = "double_outline_hollow"
        return _embed(shell_alpha(t_star)), updated

    # Thin strokes (max_depth < 2.2): continuous sub-pixel SDF erosion to match exact ink density
    d_out = fast_edt(~pad_bin)[1:-1, 1:-1].astype(np.float32)
    sdf = d_in - d_out

    def erode_alpha(shift: float) -> np.ndarray:
        return np.clip(sdf - shift + 0.5, 0.0, 1.0)

    def erode_err(shift: float) -> float:
        return float(np.sum(erode_alpha(shift))) / area - rho_target

    e_0 = erode_err(0.0)
    e_hi = erode_err(max_depth)
    if e_hi <= 0.0 <= e_0:
        s_star = float(brentq(erode_err, 0.0, max_depth, xtol=1e-3))
        updated.hollow_mode = "stroke_thinned"
        return _embed(erode_alpha(s_star)), updated

    return glyph_alpha, updated
