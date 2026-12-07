"""Generate multi-resolution Prism-T application icons and embedded RGBA header."""
from __future__ import annotations

import math
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter

REPO_ROOT = Path(__file__).resolve().parents[1]
ASSETS_DIR = REPO_ROOT / "assets"
DESKTOP_SRC_DIR = REPO_ROOT / "desktop" / "src"


def _lerp(a: float, b: float, t: float) -> float:
    return a + (b - a) * t


def _lerp_rgb(c0: tuple[int, int, int], c1: tuple[int, int, int], t: float) -> tuple[int, int, int]:
    return (
        int(round(_lerp(c0[0], c1[0], t))),
        int(round(_lerp(c0[1], c1[1], t))),
        int(round(_lerp(c0[2], c1[2], t))),
    )


def render_master_icon(size: int = 1024) -> Image.Image:
    """Render a crisp geometric Prism-T squircle icon at `size`x`size`."""
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    px = img.load()

    pad = int(round(size * 0.045))
    radius = int(round(size * 0.22))
    box = (pad, pad, size - pad - 1, size - pad - 1)

    mask = Image.new("L", (size, size), 0)
    ImageDraw.Draw(mask).rounded_rectangle(box, radius=radius, fill=255)

    bg = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    bg_px = bg.load()
    c_top = (25, 21, 66)
    c_mid = (36, 30, 94)
    c_bot = (18, 15, 48)
    for y in range(size):
        fy = y / max(1, size - 1)
        if fy < 0.52:
            base = _lerp_rgb(c_top, c_mid, fy / 0.52)
        else:
            base = _lerp_rgb(c_mid, c_bot, (fy - 0.52) / 0.48)
        for x in range(size):
            fx = x / max(1, size - 1)
            dx = fx - 0.34
            dy = fy - 0.24
            glow = math.exp(-(dx * dx + dy * dy) * 5.2)
            dx2 = fx - 0.78
            dy2 = fy - 0.72
            glow_pink = math.exp(-(dx2 * dx2 + dy2 * dy2) * 4.5)
            r = min(255, int(base[0] + glow * 52 + glow_pink * 68))
            g = min(255, int(base[1] + glow * 44 + glow_pink * 16))
            b = min(255, int(base[2] + glow * 110 + glow_pink * 58))
            bg_px[x, y] = (r, g, b, 255)

    img.paste(bg, (0, 0), mask)

    # Subtle comic halftone accent corner inside the rounded card.
    dots = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    ddraw = ImageDraw.Draw(dots)
    step = max(14, size // 28)
    for y in range(pad + step, size - pad, step):
        for x in range(pad + step, size - pad, step):
            fx = x / size
            fy = y / size
            d_corner = math.hypot(fx - 0.88, fy - 0.14)
            if d_corner < 0.34:
                rad = max(1.0, (0.34 - d_corner) * (size * 0.022))
                alpha = int(min(70, (0.34 - d_corner) * 180))
                ddraw.ellipse((x - rad, y - rad, x + rad, y + rad), fill=(210, 204, 255, alpha))
    img = Image.alpha_composite(img, Image.composite(dots, Image.new("RGBA", (size, size), (0, 0, 0, 0)), mask))

    # Crisp optical beams: incoming clean white ray -> refracted cyan / indigo / magenta spectrum.
    beams = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    bdraw = ImageDraw.Draw(beams)

    in_poly = [
        (size * 0.06, size * 0.56),
        (size * 0.43, size * 0.455),
        (size * 0.43, size * 0.505),
        (size * 0.06, size * 0.625),
    ]
    bdraw.polygon(in_poly, fill=(248, 247, 255, 245))

    ray_cyan = [
        (size * 0.57, size * 0.43),
        (size * 0.94, size * 0.29),
        (size * 0.94, size * 0.405),
        (size * 0.59, size * 0.49),
    ]
    ray_violet = [
        (size * 0.59, size * 0.485),
        (size * 0.94, size * 0.425),
        (size * 0.94, size * 0.545),
        (size * 0.61, size * 0.545),
    ]
    ray_magenta = [
        (size * 0.61, size * 0.54),
        (size * 0.94, size * 0.565),
        (size * 0.94, size * 0.695),
        (size * 0.63, size * 0.605),
    ]
    bdraw.polygon(ray_cyan, fill=(0, 214, 242, 245))
    bdraw.polygon(ray_violet, fill=(134, 120, 255, 248))
    bdraw.polygon(ray_magenta, fill=(255, 95, 168, 250))

    beam_glow = beams.filter(ImageFilter.GaussianBlur(radius=size * 0.018))
    img = Image.alpha_composite(img, Image.composite(beam_glow, Image.new("RGBA", (size, size), (0, 0, 0, 0)), mask))
    img = Image.alpha_composite(img, Image.composite(beams, Image.new("RGBA", (size, size), (0, 0, 0, 0)), mask))

    # Central faceted triangular prism with offset comic drop shadow.
    apex = (size * 0.49, size * 0.175)
    bl = (size * 0.215, size * 0.775)
    br = (size * 0.765, size * 0.775)
    center = (size * 0.49, size * 0.555)

    shadow_layer = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    sh_off = size * 0.026
    ImageDraw.Draw(shadow_layer).polygon(
        [(apex[0] + sh_off, apex[1] + sh_off), (bl[0] + sh_off, bl[1] + sh_off), (br[0] + sh_off, br[1] + sh_off)],
        fill=(8, 6, 26, 170),
    )
    shadow_layer = shadow_layer.filter(ImageFilter.GaussianBlur(radius=size * 0.016))
    img = Image.alpha_composite(img, Image.composite(shadow_layer, Image.new("RGBA", (size, size), (0, 0, 0, 0)), mask))

    prism = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    pdraw = ImageDraw.Draw(prism)
    # Three facets give crisp 3D optical glass readability even at 16x16.
    pdraw.polygon([apex, bl, center], fill=(246, 245, 255, 252))
    pdraw.polygon([apex, center, br], fill=(176, 166, 255, 244))
    pdraw.polygon([bl, br, center], fill=(92, 80, 236, 248))

    # Luminous internal refracted light band (alpha-composited cleanly, never overwriting alpha).
    sheen = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    sdraw = ImageDraw.Draw(sheen)
    sdraw.polygon(
        [
            (size * 0.355, size * 0.475),
            (size * 0.615, size * 0.445),
            (size * 0.655, size * 0.565),
            (size * 0.320, size * 0.535),
        ],
        fill=(255, 255, 255, 92),
    )
    prism_mask = Image.new("L", (size, size), 0)
    ImageDraw.Draw(prism_mask).polygon([apex, bl, br], fill=255)
    prism = Image.alpha_composite(prism, Image.composite(sheen, Image.new("RGBA", (size, size), (0, 0, 0, 0)), prism_mask))

    # Crisp geometric edges & glass facet ridges.
    edges = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    edraw = ImageDraw.Draw(edges)
    stroke_w = max(4, int(round(size * 0.022)))
    edraw.line([bl, apex, br, bl, apex], fill=(255, 255, 255, 255), width=stroke_w, joint="curve")
    inner_w = max(3, int(round(size * 0.012)))
    edraw.line([apex, center], fill=(255, 255, 255, 225), width=inner_w)
    edraw.line([bl, center], fill=(224, 219, 255, 195), width=inner_w)
    edraw.line([br, center], fill=(255, 150, 206, 210), width=inner_w)
    prism = Image.alpha_composite(prism, edges)

    img = Image.alpha_composite(img, prism)

    # Outer crisp squircle rim border.
    rim = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    rdraw = ImageDraw.Draw(rim)
    rim_w = max(4, int(round(size * 0.016)))
    rdraw.rounded_rectangle(box, radius=radius, outline=(146, 136, 255, 190), width=rim_w)
    img = Image.alpha_composite(img, rim)
    return img


def write_embedded_icon_header(img64: Image.Image, out_path: Path) -> None:
    rgba = img64.convert("RGBA").tobytes()
    w, h = img64.size
    lines = [
        "#pragma once",
        "",
        "#include <cstdint>",
        "",
        "namespace prismt {",
        "",
        f"inline constexpr int kAppIconWidth = {w};",
        f"inline constexpr int kAppIconHeight = {h};",
        f"alignas(4) inline constexpr uint8_t kAppIconRgba[{len(rgba)}] = {{",
    ]
    for i in range(0, len(rgba), 16):
        chunk = ", ".join(f"0x{b:02X}u" for b in rgba[i : i + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("}")
    lines.append("")
    out_path.write_text("\n".join(lines), encoding="utf-8")


def main() -> None:
    ASSETS_DIR.mkdir(parents=True, exist_ok=True)
    DESKTOP_SRC_DIR.mkdir(parents=True, exist_ok=True)

    master = render_master_icon(1024)
    img512 = master.resize((512, 512), Image.Resampling.LANCZOS)
    img256 = master.resize((256, 256), Image.Resampling.LANCZOS)
    img64 = master.resize((64, 64), Image.Resampling.LANCZOS)

    img512.save(ASSETS_DIR / "prism-t-512.png", format="PNG")
    img256.save(ASSETS_DIR / "prism-t-256.png", format="PNG")

    ico_sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    master.save(ASSETS_DIR / "prism-t.ico", format="ICO", sizes=ico_sizes)

    write_embedded_icon_header(img64, DESKTOP_SRC_DIR / "app_icon_data.h")
    print(f"Generated {ASSETS_DIR / 'prism-t.ico'}, PNGs, and {DESKTOP_SRC_DIR / 'app_icon_data.h'}")


if __name__ == "__main__":
    main()
