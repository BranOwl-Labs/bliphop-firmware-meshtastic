#!/usr/bin/env python3
"""
Generates the PictoMesh Signal Buddy InkHUD boot-up logo (56x64 1-bit LSB-first XBM)
from the exact app/src/main/res/drawable/ic_launcher_foreground.xml vector geometry,
and writes firmware/meshpocket/meshtastic_overlay/userPrefs.pictomesh.json.

InkHUD's LogoApplet (src/graphics/niche/InkHUD/Applets/System/Logo/LogoApplet.cpp)
natively renders USERPREFS_OEM_IMAGE_DATA + USERPREFS_OEM_TEXT at startup via
GFX::drawXBitmap (LSB-first per byte, row-major, 7 bytes/row * 64 rows = 448 bytes),
requiring zero upstream C++ patches.
"""
import json
import math
from pathlib import Path

LOGO_W = 56
LOGO_H = 64
OEM_TEXT = "PictoMesh"
OEM_FONT_SIZE = "0"


def sd_round_rect(px: float, py: float, x0: float, y0: float, x1: float, y1: float, r: float) -> float:
    cx = (x0 + x1) * 0.5
    cy = (y0 + y1) * 0.5
    hx = (x1 - x0) * 0.5 - r
    hy = (y1 - y0) * 0.5 - r
    qx = abs(px - cx) - hx
    qy = abs(py - cy) - hy
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r


def dist_to_segment(px: float, py: float, x0: float, y0: float, x1: float, y1: float) -> float:
    dx, dy = x1 - x0, y1 - y0
    l2 = dx * dx + dy * dy
    if l2 == 0.0:
        return math.hypot(px - x0, py - y0)
    t = max(0.0, min(1.0, ((px - x0) * dx + (py - y0) * dy) / l2))
    return math.hypot(px - (x0 + t * dx), py - (y0 + t * dy))


def quad_bezier(p0, p1, p2, t: float):
    u = 1.0 - t
    return (
        u * u * p0[0] + 2.0 * u * t * p1[0] + t * t * p2[0],
        u * u * p0[1] + 2.0 * u * t * p1[1] + t * t * p2[1],
    )


def sample_quad_polyline(p0, p1, p2, steps: int = 40):
    return [quad_bezier(p0, p1, p2, i / steps) for i in range(steps + 1)]


SMILE_PTS = sample_quad_polyline((43.5, 61.5), (53.0, 67.5), (62.5, 61.5), 48)
TAIL_TIP_PTS = sample_quad_polyline((39.2, 80.4), (37.4, 81.6), (37.8, 79.4), 16)
TAIL_POLY = [(39.0, 72.0), (48.0, 72.0), (47.5, 74.0)] + TAIL_TIP_PTS + [(39.0, 74.0)]


def point_in_poly(px: float, py: float, poly) -> bool:
    inside = False
    n = len(poly)
    j = n - 1
    for i in range(n):
        xi, yi = poly[i]
        xj, yj = poly[j]
        if ((yi > py) != (yj > py)) and (px < (xj - xi) * (py - yi) / (yj - yi + 1e-12) + xi):
            inside = not inside
        j = i
    return inside


def dist_to_polyline(px: float, py: float, pts) -> float:
    best = 1e9
    for i in range(len(pts) - 1):
        d = dist_to_segment(px, py, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1])
        if d < best:
            best = d
    return best


def dist_to_arc(px: float, py: float, cx: float, cy: float, r: float, a_min_deg: float, a_max_deg: float) -> float:
    ang = math.degrees(math.atan2(py - cy, px - cx))
    if a_min_deg <= ang <= a_max_deg:
        return abs(math.hypot(px - cx, py - cy) - r)
    a0 = math.radians(a_min_deg)
    a1 = math.radians(a_max_deg)
    d0 = math.hypot(px - (cx + r * math.cos(a0)), py - (cy + r * math.sin(a0)))
    d1 = math.hypot(px - (cx + r * math.cos(a1)), py - (cy + r * math.sin(a1)))
    return min(d0, d1)


def eval_signal_buddy(ux: float, uy: float) -> bool:
    """Evaluate 1-bit Signal Buddy double-bezel geometry in 108x108 launcher viewport."""
    in_shell = (sd_round_rect(ux, uy, 28.0, 37.5, 78.0, 74.0, 7.5) <= 0.0) or point_in_poly(ux, uy, TAIL_POLY)
    in_lcd = sd_round_rect(ux, uy, 33.5, 42.5, 72.5, 69.0, 5.2) <= 0.0

    in_left_eye = sd_round_rect(ux, uy, 42.0, 48.5, 48.0, 57.0, 2.6) <= 0.0
    in_right_eye = sd_round_rect(ux, uy, 58.0, 48.5, 64.0, 57.0, 2.6) <= 0.0
    in_smile = dist_to_polyline(ux, uy, SMILE_PTS) <= (3.8 * 0.5)
    in_face = in_left_eye or in_right_eye or in_smile

    in_stem = dist_to_segment(ux, uy, 60.0, 38.5, 60.0, 31.0) <= (4.2 * 0.5)
    in_ball = math.hypot(ux - 60.0, uy - 29.5) <= 3.2
    in_arc1 = dist_to_arc(ux, uy, 60.0, 29.5, 6.8, -30.0, 30.0) <= (2.7 * 0.5)
    in_arc2 = dist_to_arc(ux, uy, 60.0, 29.5, 11.2, -30.0, 30.0) <= (2.4 * 0.5)
    in_antenna = in_stem or in_ball or in_arc1 or in_arc2

    return in_antenna or (in_shell and not in_lcd) or in_face


def rasterize_logo(w: int = LOGO_W, h: int = LOGO_H, ss: int = 8):
    ux0, ux1 = 28.0, 78.0
    uy0, uy1 = 22.6, 81.2
    scale = min((w - 2.0) / (ux1 - ux0), (h - 2.0) / (uy1 - uy0))
    ucx = (ux0 + ux1) * 0.5
    ucy = (uy0 + uy1) * 0.5
    grid = [[0] * w for _ in range(h)]
    half_ss = ss * ss * 0.5
    for y in range(h):
        for x in range(w):
            hits = 0
            for sy in range(ss):
                py = y + (sy + 0.5) / ss
                uy = ucy + (py - h * 0.5) / scale
                for sx in range(ss):
                    px = x + (sx + 0.5) / ss
                    ux = ucx + (px - w * 0.5) / scale
                    if eval_signal_buddy(ux, uy):
                        hits += 1
            grid[y][x] = 1 if hits >= half_ss else 0
    return grid


def pack_xbm_lsb_first(grid) -> list[int]:
    """Pack 1-bit pixel grid into XBM byte array (LSB = leftmost pixel in each byte)."""
    h = len(grid)
    w = len(grid[0])
    byte_w = (w + 7) // 8
    out = []
    for y in range(h):
        for bx in range(byte_w):
            val = 0
            for bit in range(8):
                x = bx * 8 + bit
                if x < w and grid[y][x]:
                    val |= (1 << bit)
            out.append(val)
    return out


def main():
    grid = rasterize_logo(LOGO_W, LOGO_H)
    xbm_bytes = pack_xbm_lsb_first(grid)
    # Compact C initializer with no spaces so PlatformIO -D macro passing is shell-safe on Windows
    c_init = "{" + ",".join(f"0x{b:02X}" for b in xbm_bytes) + "}"

    prefs = {
        "USERPREFS_OEM_TEXT": OEM_TEXT,
        "USERPREFS_OEM_FONT_SIZE": OEM_FONT_SIZE,
        "USERPREFS_OEM_IMAGE_WIDTH": str(LOGO_W),
        "USERPREFS_OEM_IMAGE_HEIGHT": str(LOGO_H),
        "USERPREFS_OEM_IMAGE_DATA": c_init,
    }

    root = Path(__file__).resolve().parent.parent
    out_json = root / "meshtastic_overlay" / "userPrefs.pictomesh.json"
    out_json.write_text(json.dumps(prefs, indent=2) + "\n", encoding="utf-8")
    print(f"Wrote {out_json} ({LOGO_W}x{LOGO_H}, {len(xbm_bytes)} bytes, {len(c_init)} chars)")


if __name__ == "__main__":
    main()
