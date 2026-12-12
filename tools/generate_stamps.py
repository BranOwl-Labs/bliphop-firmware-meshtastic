#!/usr/bin/env python3
"""
Generates firmware/meshpocket/lib/pictomesh_core/src/pm_stamps_24x24.h
containing all 24 built-in PictoMesh v1 stamps (IDs 0..23 matching StampCatalog.kt)
plus index 24 (unknown fallback glyph), packed as 24x24 1-bit MSB-first bitmaps
(3 bytes/row * 24 rows = 72 bytes/stamp; 1,800 bytes total in Flash .rodata).

Also emits a 5x5 contact sheet PBM at test/stamps_contact_sheet.pbm for visual inspection.
"""
import math
import os
from pathlib import Path

SIZE = 24
ROW_BYTES = 3

def new_grid():
    return [[0] * SIZE for _ in range(SIZE)]

def set_px(g, x, y, v=1):
    if 0 <= x < SIZE and 0 <= y < SIZE:
        g[y][x] = 1 if v else 0

def fill_circle(g, cx, cy, r, v=1):
    r2 = r * r
    for y in range(SIZE):
        for x in range(SIZE):
            dx = (x + 0.5) - cx
            dy = (y + 0.5) - cy
            if dx * dx + dy * dy <= r2:
                g[y][x] = v

def draw_circle(g, cx, cy, r, thick=1.8, v=1):
    r_in = max(0.0, r - thick / 2.0)
    r_out = r + thick / 2.0
    for y in range(SIZE):
        for x in range(SIZE):
            d = math.hypot((x + 0.5) - cx, (y + 0.5) - cy)
            if r_in <= d <= r_out:
                g[y][x] = v

def draw_line(g, x0, y0, x1, y1, thick=1.8, v=1):
    dx = x1 - x0
    dy = y1 - y0
    l2 = dx * dx + dy * dy
    rad = thick / 2.0
    for y in range(SIZE):
        for x in range(SIZE):
            px, py = x + 0.5, y + 0.5
            if l2 == 0:
                d = math.hypot(px - x0, py - y0)
            else:
                t = max(0.0, min(1.0, ((px - x0) * dx + (py - y0) * dy) / l2))
                d = math.hypot(px - (x0 + t * dx), py - (y0 + t * dy))
            if d <= rad:
                g[y][x] = v

def fill_poly(g, pts, v=1):
    n = len(pts)
    for y in range(SIZE):
        py = y + 0.5
        for x in range(SIZE):
            px = x + 0.5
            inside = False
            j = n - 1
            for i in range(n):
                xi, yi = pts[i]
                xj, yj = pts[j]
                if ((yi > py) != (yj > py)) and (px < (xj - xi) * (py - yi) / (yj - yi + 1e-12) + xi):
                    inside = not inside
                j = i
            if inside:
                g[y][x] = v

def from_ascii(rows):
    g = new_grid()
    assert len(rows) == SIZE, f"Expected {SIZE} rows, got {len(rows)}"
    for y, row in enumerate(rows):
        assert len(row) == SIZE, f"Row {y} len {len(row)} != {SIZE}"
        for x, ch in enumerate(row):
            g[y][x] = 1 if ch == '#' else 0
    return g

def make_stamps():
    stamps = []

    # 0: Star (exact 5-point star, inner=0.44)
    g = new_grid()
    cx, cy, r = 12.0, 12.2, 10.6
    pts = []
    for i in range(10):
        ang = -math.pi / 2.0 + i * math.pi / 5.0
        rad = r if i % 2 == 0 else r * 0.44
        pts.append((cx + math.cos(ang) * rad, cy + math.sin(ang) * rad))
    fill_poly(g, pts)
    stamps.append(("Star", g))

    # 1: Heart
    g = new_grid()
    for y in range(SIZE):
        ny = -((y + 0.5) - 11.2) / 8.8
        for x in range(SIZE):
            nx = ((x + 0.5) - 12.0) / 9.2
            val = (nx * nx + ny * ny - 1.0) ** 3 - (nx * nx) * (ny ** 3)
            if val <= 0.0:
                g[y][x] = 1
    stamps.append(("Heart", g))

    # 2: Arrow
    g = new_grid()
    fill_poly(g, [
        (2.0, 8.8), (12.5, 8.8), (12.5, 4.2), (22.2, 12.0),
        (12.5, 19.8), (12.5, 15.2), (2.0, 15.2)
    ])
    stamps.append(("Arrow", g))

    # 3: Map Pin
    g = new_grid()
    fill_circle(g, 12.0, 9.2, 7.2, 1)
    fill_poly(g, [(5.5, 12.2), (18.5, 12.2), (12.0, 22.5)], 1)
    fill_circle(g, 12.0, 9.2, 3.0, 0)
    stamps.append(("Map Pin", g))

    # 4: Check
    g = new_grid()
    draw_line(g, 3.8, 12.5, 9.8, 18.6, thick=3.2)
    draw_line(g, 9.8, 18.6, 20.4, 5.6, thick=3.2)
    stamps.append(("Check", g))

    # 5: Alert
    g = new_grid()
    fill_poly(g, [(12.0, 2.5), (22.0, 20.5), (2.0, 20.5)], 1)
    draw_line(g, 12.0, 8.2, 12.0, 14.2, thick=2.3, v=0)
    fill_circle(g, 12.0, 17.4, 1.4, 0)
    stamps.append(("Alert", g))

    # 6: Camp Tent
    g = new_grid()
    draw_line(g, 2.5, 19.8, 12.0, 3.8, thick=2.4)
    draw_line(g, 12.0, 3.8, 21.5, 19.8, thick=2.4)
    draw_line(g, 2.5, 19.8, 21.5, 19.8, thick=2.4)
    draw_line(g, 8.8, 19.8, 12.0, 13.0, thick=2.0)
    draw_line(g, 12.0, 13.0, 15.2, 19.8, thick=2.0)
    stamps.append(("Camp", g))

    # 7: Target
    g = new_grid()
    draw_circle(g, 12.0, 12.0, 9.5, thick=2.2)
    draw_circle(g, 12.0, 12.0, 5.4, thick=2.1)
    fill_circle(g, 12.0, 12.0, 2.3)
    stamps.append(("Target", g))

    # 8: Owl
    stamps.append(("Owl", from_ascii([
        "....##............##....",
        "....###..........###....",
        "....################....",
        "...##################...",
        "..###....######....###..",
        "..##..##..####..##..##..",
        "..##..##..####..##..##..",
        "..###....######....###..",
        "..########.##.########..",
        "..#########..#########..",
        "...##################...",
        "..###.############.###..",
        "..##..##.##..##.##..##..",
        "..##..############..##..",
        "..##..#.##.##.##.#..##..",
        "..###.############.###..",
        "...##..##########..##...",
        "....#..##########..#....",
        ".......##########.......",
        "........########........",
        ".......##..##..##.......",
        "......###..##..###......",
        "......#.#......#.#......",
        "........................",
    ])))

    # 9: Smile
    g = new_grid()
    draw_circle(g, 12.0, 12.0, 10.0, thick=2.2)
    fill_circle(g, 8.5, 9.2, 1.6)
    fill_circle(g, 15.5, 9.2, 1.6)
    for deg in range(25, 156, 4):
        rad = math.radians(deg)
        fill_circle(g, 12.0 + math.cos(rad) * 5.2, 12.5 + math.sin(rad) * 4.5, 1.1)
    stamps.append(("Smile", g))

    # 10: Laugh
    g = new_grid()
    draw_circle(g, 12.0, 12.0, 10.0, thick=2.2)
    # Squinting > < eyes
    draw_line(g, 6.2, 7.8, 9.6, 9.6, thick=1.8)
    draw_line(g, 9.6, 9.6, 6.2, 11.4, thick=1.8)
    draw_line(g, 17.8, 7.8, 14.4, 9.6, thick=1.8)
    draw_line(g, 14.4, 9.6, 17.8, 11.4, thick=1.8)
    # Open laughing D-mouth
    for y in range(13, 19):
        for x in range(7, 17):
            dx = (x + 0.5) - 12.0
            dy = (y + 0.5) - 13.5
            if dx * dx / 25.0 + dy * dy / 22.0 <= 1.0:
                g[y][x] = 1
    stamps.append(("Laugh", g))

    # 11: Cool (sunglasses)
    g = new_grid()
    draw_circle(g, 12.0, 12.0, 10.0, thick=2.2)
    # Sunglasses frame
    for y in range(7, 13):
        for x in range(4, 11):
            g[y][x] = 1
        for x in range(13, 20):
            g[y][x] = 1
    draw_line(g, 10.0, 8.8, 14.0, 8.8, thick=2.0)
    # Smirk
    draw_line(g, 8.5, 16.5, 15.2, 15.2, thick=2.0)
    stamps.append(("Cool", g))

    # 12: Wave
    stamps.append(("Wave", from_ascii([
        ".........##.............",
        "..#.....####..##........",
        ".#...##.####.####.......",
        ".#..###.####.####.##....",
        "....###.####.####.###...",
        "....###.####.####.###...",
        "....###.####.####.###...",
        "....################....",
        "..##.###############....",
        ".###.###############....",
        ".####.##############....",
        "..##################....",
        "...#################....",
        "....###############.....",
        "....###############.....",
        ".....#############......",
        "......###########....#..",
        ".......#########.....#..",
        "........#######.....#...",
        ".........#####..........",
        "........................",
        "........................",
        "........................",
        "........................",
    ])))

    # 13: Thumbs Up
    stamps.append(("Thumbs Up", from_ascii([
        "...........###..........",
        "..........####..........",
        "..........####..........",
        ".........#####..........",
        ".........####...........",
        "........#####...........",
        ".......######...........",
        "..####.###########......",
        "..####.############.....",
        "..####.############.....",
        "..####.###########......",
        "..####.############.....",
        "..####.############.....",
        "..####.###########......",
        "..####.############.....",
        "..####.############.....",
        "..####.###########......",
        "..####.###########......",
        "..####.##########.......",
        "..####.#########........",
        "..####..................".ljust(24, '.'),
        "........................",
        "........................",
        "........................",
    ])))

    # 14: Fire
    stamps.append(("Fire", from_ascii([
        "............##..........",
        "...........###..........",
        "..........####..........",
        ".........#####..........",
        "........######..........",
        ".......#######....#.....",
        "......########...##.....",
        ".....#########..###.....",
        ".....##############.....",
        "....###############.....",
        "...#######..########....",
        "...######....#######....",
        "..#######....########...",
        "..######......#######...",
        "..######..##..#######...",
        "..######..##..#######...",
        "..#######....########...",
        "...######....#######....",
        "...#######..########....",
        "....###############.....",
        ".....#############......",
        "......###########.......",
        "........#######.........",
        "........................",
    ])))

    # 15: Dog
    stamps.append(("Dog", from_ascii([
        "....###..........###....",
        "...#####........#####...",
        "..######........######..",
        "..#####.########.#####..",
        "..####################..",
        "..###.############.###..",
        "..##..##..####..##..##..",
        "..##..##..####..##..##..",
        "..###.############.###..",
        "...##..##########..##...",
        "...##..###.##.###..##...",
        ".......##.####.##.......",
        ".......##..##..##.......",
        "........########........",
        "........##.##.##........",
        ".........######.........",
        ".........##..##.........",
        "........########........",
        ".......##########.......",
        "......###.####.###......",
        "......##..####..##......",
        "......##..#..#..##......",
        "........................",
        "........................",
    ])))

    # 16: Mountain
    g = new_grid()
    fill_poly(g, [(1.5, 20.5), (9.2, 5.2), (16.8, 20.5)], 1)
    fill_poly(g, [(9.5, 20.5), (16.5, 8.8), (22.5, 20.5)], 1)
    # Snow cap cutout on main peak
    fill_poly(g, [(9.2, 6.8), (6.8, 11.4), (8.6, 10.6), (9.6, 12.0), (11.5, 11.0)], 0)
    stamps.append(("Mountain", g))

    # 17: Pine Tree
    g = new_grid()
    fill_poly(g, [(12.0, 2.0), (6.5, 9.0), (17.5, 9.0)], 1)
    fill_poly(g, [(12.0, 6.2), (4.8, 13.8), (19.2, 13.8)], 1)
    fill_poly(g, [(12.0, 10.8), (3.2, 18.6), (20.8, 18.6)], 1)
    for y in range(18, 22):
        for x in range(10, 14):
            g[y][x] = 1
    stamps.append(("Pine", g))

    # 18: Sun
    g = new_grid()
    fill_circle(g, 12.0, 12.0, 5.0)
    for i in range(8):
        ang = i * math.pi / 4.0
        draw_line(
            g,
            12.0 + math.cos(ang) * 7.2, 12.0 + math.sin(ang) * 7.2,
            12.0 + math.cos(ang) * 10.5, 12.0 + math.sin(ang) * 10.5,
            thick=2.0,
        )
    stamps.append(("Sun", g))

    # 19: Rain
    g = new_grid()
    fill_circle(g, 8.0, 9.5, 4.2)
    fill_circle(g, 12.5, 7.5, 4.8)
    fill_circle(g, 16.8, 10.0, 3.8)
    for y in range(9, 14):
        for x in range(6, 19):
            g[y][x] = 1
    draw_line(g, 7.5, 16.0, 6.2, 20.5, thick=1.8)
    draw_line(g, 12.5, 16.0, 11.2, 20.5, thick=1.8)
    draw_line(g, 17.5, 16.0, 16.2, 20.5, thick=1.8)
    stamps.append(("Rain", g))

    # 20: Coffee
    g = new_grid()
    # Steam lines
    draw_line(g, 8.5, 3.0, 8.5, 6.5, thick=1.6)
    draw_line(g, 12.5, 2.5, 12.5, 6.5, thick=1.6)
    # Mug body
    for y in range(9, 20):
        for x in range(4, 17):
            g[y][x] = 1
    # Handle
    draw_circle(g, 17.0, 14.0, 3.4, thick=2.0)
    for y in range(11, 17):
        for x in range(13, 17):
            g[y][x] = 1
    # Saucer
    draw_line(g, 3.0, 21.0, 19.0, 21.0, thick=2.0)
    stamps.append(("Coffee", g))

    # 21: Radio
    g = new_grid()
    # Antenna mast
    draw_line(g, 12.0, 7.0, 12.0, 21.0, thick=2.4)
    draw_line(g, 8.0, 21.0, 12.0, 15.0, thick=2.0)
    draw_line(g, 16.0, 21.0, 12.0, 15.0, thick=2.0)
    fill_circle(g, 12.0, 6.5, 2.0)
    # Waves left & right
    for r_arc in (5.0, 8.6):
        for deg in range(-40, 41, 4):
            rad = math.radians(deg)
            fill_circle(g, 12.0 + math.cos(rad) * r_arc, 6.5 + math.sin(rad) * r_arc, 0.9)
            fill_circle(g, 12.0 - math.cos(rad) * r_arc, 6.5 + math.sin(rad) * r_arc, 0.9)
    stamps.append(("Radio", g))

    # 22: Battery
    g = new_grid()
    # Outer shell
    draw_line(g, 2.5, 7.0, 19.0, 7.0, thick=2.0)
    draw_line(g, 2.5, 17.0, 19.0, 17.0, thick=2.0)
    draw_line(g, 2.5, 7.0, 2.5, 17.0, thick=2.0)
    draw_line(g, 19.0, 7.0, 19.0, 17.0, thick=2.0)
    # Terminal
    for y in range(9, 15):
        for x in range(20, 23):
            g[y][x] = 1
    # 3 charge bars
    for bx in (5, 9, 13):
        for y in range(9, 15):
            for x in range(bx, bx + 3):
                g[y][x] = 1
    stamps.append(("Battery", g))

    # 23: Sparkles
    g = new_grid()
    # Big 4-point star at (10, 13)
    fill_poly(g, [(10, 4), (12.2, 10.8), (19, 13), (12.2, 15.2), (10, 22), (7.8, 15.2), (1, 13), (7.8, 10.8)])
    # Small 4-point star at (18.5, 5.5)
    fill_poly(g, [(18.5, 1.8), (19.6, 4.4), (22.2, 5.5), (19.6, 6.6), (18.5, 9.2), (17.4, 6.6), (14.8, 5.5), (17.4, 4.4)])
    stamps.append(("Sparkles", g))

    # 24: Unknown Fallback (4-diamond ornament)
    g = new_grid()
    for (cx, cy) in [(12, 6), (12, 18), (6, 12), (18, 12)]:
        fill_poly(g, [(cx, cy - 4.2), (cx + 4.2, cy), (cx, cy + 4.2), (cx - 4.2, cy)])
    stamps.append(("Unknown Fallback", g))

    return stamps

def pack_bitmap(grid):
    out = []
    for y in range(SIZE):
        for b in range(ROW_BYTES):
            byte = 0
            for bit in range(8):
                x = b * 8 + bit
                if grid[y][x]:
                    byte |= (0x80 >> bit)
            out.append(byte)
    return out

def main():
    root = Path(__file__).resolve().parent.parent
    hdr_path = root / "lib" / "pictomesh_core" / "src" / "pm_stamps_24x24.h"
    pbm_path = root / "lib" / "pictomesh_core" / "test" / "stamps_contact_sheet.pbm"
    hdr_path.parent.mkdir(parents=True, exist_ok=True)
    pbm_path.parent.mkdir(parents=True, exist_ok=True)

    stamps = make_stamps()
    assert len(stamps) == 25

    lines = [
        "/* Auto-generated by firmware/meshpocket/tools/generate_stamps.py — DO NOT EDIT */",
        "#ifndef PM_STAMPS_24X24_H",
        "#define PM_STAMPS_24X24_H",
        "",
        "#include <stdint.h>",
        "",
        "#define PM_STAMP_COUNT        24u",
        "#define PM_STAMP_FALLBACK_IDX 24u",
        "#define PM_STAMP_W            24u",
        "#define PM_STAMP_H            24u",
        "#define PM_STAMP_ROW_BYTES    3u",
        "#define PM_STAMP_BYTES        72u",
        "",
        "/* 25 x 72 B = 1,800 B in Flash .rodata (0 B RAM) */",
        "static const uint8_t pm_stamps_24x24[25][72] = {",
    ]
    for idx, (name, grid) in enumerate(stamps):
        packed = pack_bitmap(grid)
        lines.append(f"    /* {idx:2d}: {name} */")
        lines.append("    {")
        for r in range(0, len(packed), 12):
            chunk = ", ".join(f"0x{b:02X}" for b in packed[r:r + 12])
            lines.append(f"        {chunk},")
        lines.append("    },")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* PM_STAMPS_24X24_H */")
    hdr_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    # Write 5x5 contact sheet PBM (ASCII P1 for easy debugging)
    pad = 4
    cell = SIZE + pad
    cw, ch = 5 * cell + pad, 5 * cell + pad
    canvas = [[0] * cw for _ in range(ch)]
    for idx, (_, grid) in enumerate(stamps):
        gx = (idx % 5) * cell + pad
        gy = (idx // 5) * cell + pad
        for y in range(SIZE):
            for x in range(SIZE):
                canvas[gy + y][gx + x] = grid[y][x]
    pbm_lines = [f"P1\n{cw} {ch}"]
    for row in canvas:
        pbm_lines.append(" ".join(str(v) for v in row))
    pbm_path.write_text("\n".join(pbm_lines) + "\n", encoding="utf-8")
    print(f"Generated {hdr_path} ({len(stamps)} stamps, {len(stamps)*72} B) and {pbm_path}")

if __name__ == "__main__":
    main()
