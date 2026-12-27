#!/usr/bin/env python3
"""
Generates lib/bliphop_core/src/pm_emoji_16x16_data.h from the open-licensed
1x monochrome sprite sheet tools/emoji_16x16_atlas.png (320x160 = 20x10 tiles).

Provenance & Licensing:
  - Derived from Google Noto Emoji (SIL Open Font License 1.1) and original
    BranOwl Labs hand-crafted 16x16 1-bit pixel art.
  - Zero external Python dependencies (pure stdlib PNG decoder) and zero
    platform/OS font dependencies — runs identically on Linux, macOS & Windows.

Output tables (0 B RAM, Flash .rodata only):
  - 200 unique 16x16 1-bit monochrome sprites (32 B/glyph, row-major MSB-first)
  - Compact 16-bit codepoint keys (bit 15 = 0 -> U+2000..U+2FFF; bit 15 = 1 -> U+1F000..U+1FFFF)
  - Sorted alias table (common synonyms & colored variants -> canonical glyph indices)
  - Category fallback indices in pm_emoji.c (unknown smileys->😐, foods->🍔, flags->🚩, nature->🌲, animals->🐶)
"""
from __future__ import annotations

import argparse
import struct
import zlib
from pathlib import Path

SIZE = 16
PACKED_BYTES = (SIZE * SIZE + 7) // 8  # 32 bytes
ATLAS_COLS = 20

# 200 unique single-codepoint emojis (sorted at generation time by compact 16-bit key;
# tile index in tools/emoji_16x16_atlas.png matches the sorted order).
UNIQUE_EMOJIS: list[tuple[int, str]] = [
    # 1. Faces & Characters (42)
    (0x1F600, "grinning face"),
    (0x1F602, "face with tears of joy"),
    (0x1F605, "grinning face with sweat"),
    (0x1F609, "winking face"),
    (0x1F60A, "smiling face"),
    (0x1F60E, "smiling face with sunglasses"),
    (0x1F60D, "heart eyes"),
    (0x1F618, "face blowing a kiss"),
    (0x1F642, "slightly smiling face"),
    (0x1F917, "hugging face"),
    (0x1F914, "thinking face"),
    (0x1F610, "neutral face"),
    (0x1F644, "rolling eyes"),
    (0x1F60F, "smirking face"),
    (0x1F62E, "open mouth"),
    (0x1F634, "sleeping face"),
    (0x1F61C, "winking tongue"),
    (0x1F612, "unamused face"),
    (0x1F614, "pensive face"),
    (0x1F615, "confused face"),
    (0x1F643, "upside-down face"),
    (0x1F622, "crying face"),
    (0x1F62D, "loudly crying face"),
    (0x1F631, "screaming in fear"),
    (0x1F621, "pouting angry face"),
    (0x1F92F, "exploding head"),
    (0x1F633, "flushed face"),
    (0x1F975, "hot face"),
    (0x1F976, "cold face"),
    (0x1F922, "nauseated face"),
    (0x1F973, "partying face"),
    (0x1F97A, "pleading face"),
    (0x1F913, "nerd face"),
    (0x1F92B, "shushing face"),
    (0x1FAE0, "melting face"),
    (0x1FAE1, "saluting face"),
    (0x1F608, "smiling devil"),
    (0x1F47B, "ghost"),
    (0x1F480, "skull"),
    (0x1F47D, "alien"),
    (0x1F916, "robot"),
    (0x1F4A9, "pile of poo"),

    # 2. Gestures & People (21)
    (0x1F44D, "thumbs up"),
    (0x1F44E, "thumbs down"),
    (0x1F44B, "waving hand"),
    (0x1F44C, "OK hand"),
    (0x270C,  "victory hand"),
    (0x1F91E, "crossed fingers"),
    (0x1F91F, "love-you gesture"),
    (0x1F919, "call me hand"),
    (0x1F448, "pointing left"),
    (0x1F449, "pointing right"),
    (0x1F446, "pointing up"),
    (0x1F447, "pointing down"),
    (0x270B,  "raised hand"),
    (0x1F44F, "clapping hands"),
    (0x1F64C, "raising hands"),
    (0x1F64F, "folded hands"),
    (0x1F91D, "handshake"),
    (0x1F4AA, "flexed biceps"),
    (0x1F926, "facepalm"),
    (0x1F937, "shrug"),
    (0x1F440, "eyes"),

    # 3. Hearts, Reactions & Symbols (26)
    (0x2764,  "heart"),
    (0x1F494, "broken heart"),
    (0x1F495, "two hearts"),
    (0x2728,  "sparkles"),
    (0x2B50,  "star"),
    (0x1F4A5, "collision"),
    (0x1F525, "fire"),
    (0x1F4AF, "hundred points"),
    (0x2705,  "check mark"),
    (0x274C,  "cross mark"),
    (0x2753,  "question mark"),
    (0x2757,  "exclamation mark"),
    (0x26A0,  "warning"),
    (0x1F198, "SOS"),
    (0x1F6A8, "rotating light"),
    (0x1F4A4, "zzz"),
    (0x1F3B5, "musical note"),
    (0x1F514, "bell"),
    (0x1F4AC, "speech balloon"),
    (0x1F4E2, "loudspeaker"),
    (0x1F4A1, "light bulb"),
    (0x1F512, "locked"),
    (0x1F513, "unlocked"),
    (0x1F451, "crown"),
    (0x1F3C6, "trophy"),
    (0x1F48E, "gem stone"),

    # 4. Animals (25)
    (0x1F436, "dog"),
    (0x1F431, "cat"),
    (0x1F430, "rabbit"),
    (0x1F98A, "fox"),
    (0x1F43A, "wolf"),
    (0x1F43B, "bear"),
    (0x1F43C, "panda"),
    (0x1F428, "koala"),
    (0x1F42F, "tiger"),
    (0x1F42E, "cow"),
    (0x1F437, "pig"),
    (0x1F438, "frog"),
    (0x1F435, "monkey"),
    (0x1F414, "chicken"),
    (0x1F427, "penguin"),
    (0x1F986, "duck"),
    (0x1F989, "owl"),
    (0x1F985, "eagle"),
    (0x1F41D, "honeybee"),
    (0x1F98B, "butterfly"),
    (0x1F422, "turtle"),
    (0x1F40D, "snake"),
    (0x1F988, "shark"),
    (0x1F980, "crab"),
    (0x1F43E, "paw prints"),

    # 5. Nature, Weather & Sky (21)
    (0x2600,  "sun"),
    (0x26C5,  "sun behind cloud"),
    (0x2601,  "cloud"),
    (0x1F327, "cloud with rain"),
    (0x26C8,  "cloud with lightning and rain"),
    (0x2744,  "snowflake"),
    (0x2603,  "snowman"),
    (0x1F32C, "wind face"),
    (0x1F308, "rainbow"),
    (0x1F319, "crescent moon"),
    (0x1F31D, "full moon face"),
    (0x1F30D, "globe"),
    (0x1F332, "evergreen tree"),
    (0x1F334, "palm tree"),
    (0x1F335, "cactus"),
    (0x1F340, "four leaf clover"),
    (0x1F341, "maple leaf"),
    (0x1F338, "cherry blossom"),
    (0x1F344, "mushroom"),
    (0x1F30A, "water wave"),
    (0x26F0,  "mountain"),

    # 6. Food & Drink (22)
    (0x1F34E, "apple"),
    (0x1F34C, "banana"),
    (0x1F349, "watermelon"),
    (0x1F353, "strawberry"),
    (0x1F352, "cherries"),
    (0x1F351, "peach"),
    (0x1F951, "avocado"),
    (0x1F955, "carrot"),
    (0x1F9C0, "cheese"),
    (0x1F355, "pizza"),
    (0x1F354, "hamburger"),
    (0x1F35F, "french fries"),
    (0x1F32D, "hot dog"),
    (0x1F32E, "taco"),
    (0x1F363, "sushi"),
    (0x1F369, "doughnut"),
    (0x1F36A, "cookie"),
    (0x1F382, "birthday cake"),
    (0x2615,  "hot beverage"),
    (0x1F37A, "beer mug"),
    (0x1F377, "wine glass"),
    (0x1F4A7, "droplet"),

    # 7. Travel, Outdoors, Radio & Tech (29)
    (0x1F697, "car"),
    (0x1F68C, "bus"),
    (0x1F691, "ambulance"),
    (0x1F6B2, "bicycle"),
    (0x1F682, "locomotive"),
    (0x2708,  "airplane"),
    (0x1F681, "helicopter"),
    (0x1F680, "rocket"),
    (0x1F6F8, "flying saucer"),
    (0x26F5,  "sailboat"),
    (0x2693,  "anchor"),
    (0x26FA,  "tent"),
    (0x1F392, "backpack"),
    (0x1F97E, "hiking boot"),
    (0x1F3E0, "house"),
    (0x1F5FA, "world map"),
    (0x1F4CD, "round pushpin"),
    (0x1F9ED, "compass"),
    (0x1F4E1, "satellite antenna"),
    (0x1F6F0, "satellite"),
    (0x1F5FC, "radio tower"),
    (0x1F4F6, "antenna bars"),
    (0x1F4FB, "radio"),
    (0x1F4F1, "mobile phone"),
    (0x1F4BB, "laptop"),
    (0x1F50B, "battery"),
    (0x1F50C, "electric plug"),
    (0x26A1,  "high voltage"),
    (0x1F526, "flashlight"),

    # 8. Activities, Objects & Flags (14)
    (0x1F58D, "crayon"),
    (0x1F4F7, "camera"),
    (0x1F3A4, "microphone"),
    (0x1F3A7, "headphone"),
    (0x1F3AE, "video game"),
    (0x1F3B2, "game die"),
    (0x1F3AF, "direct hit"),
    (0x26BD,  "soccer ball"),
    (0x1F3B8, "guitar"),
    (0x1F389, "party popper"),
    (0x1F381, "wrapped gift"),
    (0x1F511, "key"),
    (0x1F6E0, "hammer and wrench"),
    (0x1F6A9, "triangular flag"),
]

# Aliases: (alias_codepoint, canonical_codepoint)
ALIASES: list[tuple[int, int]] = [
    # Collapsed semantic & monochrome equivalents
    (0x1F923, 0x1F602),  # 🤣 -> 😂
    (0x1F970, 0x1F60D),  # 🥰 -> 😍
    (0x1F918, 0x1F91F),  # 🤘 -> 🤟
    (0x1F496, 0x2764),   # 💖 -> ❤️
    (0x1F31F, 0x2B50),   # 🌟 -> ⭐
    (0x1F3D4, 0x26F0),   # 🏔️ -> ⛰️
    (0x1F33B, 0x1F338),  # 🌻 -> 🌸
    (0x1F339, 0x1F338),  # 🌹 -> 🌸
    (0x1F315, 0x1F31D),  # 🌕 -> 🌝
    (0x1F3C1, 0x1F6A9),  # 🏁 -> 🚩
    (0x1F981, 0x1F42F),  # 🦁 -> 🐯
    (0x1F3C0, 0x26BD),   # 🏀 -> ⚽
    (0x1F648, 0x1F435),  # 🙈 -> 🐵
    (0x1F649, 0x1F435),  # 🙉 -> 🐵
    (0x1F64A, 0x1F435),  # 🙊 -> 🐵
    (0x1F4CC, 0x1F4CD),  # 📌 -> 📍
    (0x1F4E3, 0x1F4E2),  # 📣 -> 📢
    (0x1F3D5, 0x26FA),   # 🏕️ -> ⛺
    (0x270F,  0x1F58D),  # ✏️ -> 🖍️
    (0x1F692, 0x1F691),  # 🚒 -> 🚑

    # Colored hearts & heart variants -> ❤️
    (0x1F90D, 0x2764),   # 🤍
    (0x1F9E1, 0x2764),   # 🧡
    (0x1F49B, 0x2764),   # 💛
    (0x1F49A, 0x2764),   # 💚
    (0x1F499, 0x2764),   # 💙
    (0x1F49C, 0x2764),   # 💜
    (0x1F5A4, 0x2764),   # 🖤
    (0x1F90E, 0x2764),   # 🤎
    (0x1FA75, 0x2764),   # 🩵
    (0x1FA76, 0x2764),   # 🩶
    (0x1FA77, 0x2764),   # 🩷
    (0x1F497, 0x2764),   # 💗
    (0x1F493, 0x2764),   # 💓
    (0x1F49E, 0x2764),   # 💞
    (0x1F49D, 0x2764),   # 💝

    # Common smile & face variants
    (0x1F603, 0x1F600),  # 😃 -> 😀
    (0x1F604, 0x1F600),  # 😄 -> 😀
    (0x1F601, 0x1F600),  # 😁 -> 😀
    (0x1F606, 0x1F600),  # 😆 -> 😀
    (0x263A,  0x1F60A),  # ☺️ -> 😊
    (0x1F619, 0x1F618),  # 😙 -> 😘
    (0x1F61A, 0x1F618),  # 😚 -> 😘
    (0x1F611, 0x1F610),  # 😑 -> 😐
    (0x1F636, 0x1F610),  # 😶 -> 😐
    (0x1F620, 0x1F621),  # 😠 -> 😡
    (0x1F92C, 0x1F621),  # 🤬 -> 😡
    (0x1F628, 0x1F631),  # 😨 -> 😱
    (0x1F630, 0x1F631),  # 😰 -> 😱
    (0x1F625, 0x1F622),  # 😥 -> 😢
    (0x1F613, 0x1F605),  # 😓 -> 😅
    (0x1F62A, 0x1F634),  # 😪 -> 😴
    (0x1F61B, 0x1F61C),  # 😛 -> 😜
    (0x1F61D, 0x1F61C),  # 😝 -> 😜
    (0x1F92D, 0x1F92B),  # 🤭 -> 🤫

    # Gestures
    (0x1F91A, 0x270B),   # 🤚 -> ✋
    (0x261D,  0x1F446),  # ☝️ -> 👆

    # Weather & Nature
    (0x1F324, 0x26C5),   # 🌤️ -> ⛅
    (0x1F325, 0x26C5),   # 🌥️ -> ⛅
    (0x1F326, 0x1F327),  # 🌦️ -> 🌧️
    (0x1F329, 0x26C8),   # 🌩️ -> ⛈️
    (0x26C4,  0x2603),   # ⛄ -> ☃️
    (0x1F31E, 0x2600),   # 🌞 -> ☀️
    (0x1F333, 0x1F332),  # 🌳 -> 🌲
    (0x1F342, 0x1F341),  # 🍂 -> 🍁
    (0x1F33C, 0x1F338),  # 🌼 -> 🌸
    (0x1F33A, 0x1F338),  # 🌺 -> 🌸
    (0x1F337, 0x1F338),  # 🌷 -> 🌸
    (0x1F30E, 0x1F30D),  # 🌎 -> 🌍
    (0x1F30F, 0x1F30D),  # 🌏 -> 🌍

    # Symbols, Food & Everyday objects
    (0x2754,  0x2753),   # ❔ -> ❓
    (0x2755,  0x2757),   # ❕ -> ❗
    (0x203C,  0x2757),   # ‼️ -> ❗
    (0x2714,  0x2705),   # ✔️ -> ✅
    (0x2611,  0x2705),   # ☑️ -> ✅
    (0x2716,  0x274C),   # ✖️ -> ❌
    (0x274E,  0x274C),   # ❎ -> ❌
    (0x1F3B6, 0x1F3B5),  # 🎶 -> 🎵
    (0x1F58A, 0x1F58D),  # 🖊️ -> 🖍️
    (0x1F58B, 0x1F58D),  # 🖋️ -> 🖍️
    (0x1F695, 0x1F697),  # 🚕 -> 🚗
    (0x1F699, 0x1F697),  # 🚙 -> 🚗
    (0x1F3E1, 0x1F3E0),  # 🏡 -> 🏠
    (0x1F37B, 0x1F37A),  # 🍻 -> 🍺
    (0x1F942, 0x1F377),  # 🥂 -> 🍷
    (0x1F34F, 0x1F34E),  # 🍏 -> 🍎
    (0x1F4F8, 0x1F4F7),  # 📸 -> 📷
]


def encode_compact_key(cp: int) -> int:
    if 0x2000 <= cp <= 0x2FFF:
        return cp - 0x2000
    if 0x1F000 <= cp <= 0x1FFFF:
        return 0x8000 | (cp - 0x1F000)
    raise ValueError(f"Codepoint U+{cp:04X} outside compact key planes U+2000..U+2FFF / U+1F000..U+1FFFF")


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png_binary(path: Path) -> tuple[int, int, list[list[int]]]:
    """Pure-stdlib PNG reader returning (width, height, 0/1 ink bitmap)."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a valid PNG file")

    pos = 8
    ihdr = None
    plte = None
    trns = None
    idat = bytearray()
    while pos < len(data):
        length, tag = struct.unpack_from(">I4s", data, pos)
        chunk = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if tag == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", chunk)
        elif tag == b"PLTE":
            plte = [tuple(chunk[i : i + 3]) for i in range(0, len(chunk), 3)]
        elif tag == b"tRNS":
            trns = chunk
        elif tag == b"IDAT":
            idat.extend(chunk)
        elif tag == b"IEND":
            break

    if ihdr is None:
        raise ValueError(f"{path} missing IHDR chunk")
    w, h, bit_depth, color_type, _comp, _filt, interlace = ihdr
    if interlace != 0 or bit_depth != 8:
        raise ValueError(f"Unsupported PNG format (interlace={interlace}, bit_depth={bit_depth})")

    bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
    raw = zlib.decompress(bytes(idat))
    stride = w * bpp
    recon = bytearray(h * stride)
    for y in range(h):
        ftype = raw[y * (stride + 1)]
        row_in = raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)]
        row_off = y * stride
        prev_off = (y - 1) * stride
        for i in range(stride):
            x = row_in[i]
            a = recon[row_off + i - bpp] if i >= bpp else 0
            b = recon[prev_off + i] if y > 0 else 0
            c = recon[prev_off + i - bpp] if (y > 0 and i >= bpp) else 0
            if ftype == 0:
                v = x
            elif ftype == 1:
                v = (x + a) & 0xFF
            elif ftype == 2:
                v = (x + b) & 0xFF
            elif ftype == 3:
                v = (x + ((a + b) >> 1)) & 0xFF
            elif ftype == 4:
                v = (x + _paeth(a, b, c)) & 0xFF
            else:
                raise ValueError(f"Unknown PNG filter type {ftype}")
            recon[row_off + i] = v

    img: list[list[int]] = []
    for y in range(h):
        row: list[int] = []
        off = y * stride
        for x in range(w):
            p = off + x * bpp
            if color_type == 6:
                r, g, b, a = recon[p], recon[p + 1], recon[p + 2], recon[p + 3]
            elif color_type == 2:
                r, g, b, a = recon[p], recon[p + 1], recon[p + 2], 255
            elif color_type == 0:
                v = recon[p]
                r, g, b, a = v, v, v, 255
            elif color_type == 4:
                v, a = recon[p], recon[p + 1]
                r, g, b = v, v, v
            elif color_type == 3:
                idx = recon[p]
                r, g, b = plte[idx]
                a = trns[idx] if (trns and idx < len(trns)) else 255
            if a < 255:
                r = (r * a + 255 * (255 - a)) // 255
                g = (g * a + 255 * (255 - a)) // 255
                b = (b * a + 255 * (255 - a)) // 255
            row.append(1 if (r + g + b) < 384 else 0)
        img.append(row)
    return w, h, img


def pack_16x16(grid: list[list[int]]) -> bytes:
    """Tightly bit-packs 16x16 (256 bits, row-major MSB-first) into exactly 32 bytes."""
    out = bytearray(PACKED_BYTES)
    bit_idx = 0
    for y in range(SIZE):
        for x in range(SIZE):
            if grid[y][x]:
                out[bit_idx >> 3] |= (0x80 >> (bit_idx & 7))
            bit_idx += 1
    return bytes(out)


def write_png_gray(path: Path, width: int, height: int, pixels: bytearray) -> None:
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw.extend(pixels[y * width : (y + 1) * width])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
        + chunk(b"IEND", b"")
    )
    path.write_bytes(png)


def write_contact_sheets(
    grids: list[list[list[int]]],
    pbm_path: Path,
    png_path: Path | None = None,
) -> None:
    cols = ATLAS_COLS
    rows = (len(grids) + cols - 1) // cols
    pad = 3
    cell = SIZE + pad * 2
    img_w = cols * cell
    img_h = rows * cell

    pbm_lines = [f"P1\n{img_w} {img_h}"]
    for y in range(img_h):
        r_idx = y // cell
        ly = (y % cell) - pad
        row_bits = []
        for x in range(img_w):
            c_idx = x // cell
            lx = (x % cell) - pad
            g_idx = r_idx * cols + c_idx
            bit = 0
            if g_idx < len(grids) and 0 <= lx < SIZE and 0 <= ly < SIZE:
                bit = grids[g_idx][ly][lx]
            row_bits.append("1" if bit else "0")
        pbm_lines.append("".join(row_bits))
    pbm_path.write_text("\n".join(pbm_lines) + "\n", encoding="ascii")

    if png_path is not None:
        scale = 3
        pw = img_w * scale
        ph = img_h * scale
        pix = bytearray([248] * (pw * ph))
        for r_idx in range(rows):
            for c_idx in range(cols):
                g_idx = r_idx * cols + c_idx
                if g_idx >= len(grids):
                    continue
                bx = c_idx * cell * scale
                by = r_idx * cell * scale
                for i in range(cell * scale):
                    pix[by * pw + (bx + i)] = 220
                    pix[(by + i) * pw + bx] = 220
                g = grids[g_idx]
                for ly in range(SIZE):
                    for lx in range(SIZE):
                        if g[ly][lx]:
                            px0 = (c_idx * cell + pad + lx) * scale
                            py0 = (r_idx * cell + pad + ly) * scale
                            for sy in range(scale):
                                row_off = (py0 + sy) * pw + px0
                                for sx in range(scale):
                                    pix[row_off + sx] = 15
        write_png_gray(png_path, pw, ph, pix)


def main() -> None:
    parser = argparse.ArgumentParser(description="Compile tools/emoji_16x16_atlas.png into pm_emoji_16x16_data.h")
    parser.add_argument(
        "--atlas",
        type=Path,
        default=None,
        help="Path to 1x monochrome PNG sprite sheet (default: tools/emoji_16x16_atlas.png)",
    )
    parser.add_argument(
        "--preview",
        type=Path,
        default=None,
        help="Optional path to write a 3x zoomed grayscale preview PNG",
    )
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    atlas_path = args.atlas or (repo_root / "tools" / "emoji_16x16_atlas.png")
    out_header = repo_root / "lib" / "bliphop_core" / "src" / "pm_emoji_16x16_data.h"
    out_pbm = repo_root / "lib" / "bliphop_core" / "test" / "emoji_contact_sheet.pbm"

    # Validate uniqueness & sort primary table by compact key for O(log N) binary search
    seen_cps: set[int] = set()
    primary_sorted: list[tuple[int, int, str]] = []
    for cp, desc in UNIQUE_EMOJIS:
        if cp in seen_cps:
            raise RuntimeError(f"Duplicate unique emoji U+{cp:04X}")
        seen_cps.add(cp)
        primary_sorted.append((encode_compact_key(cp), cp, desc))
    primary_sorted.sort(key=lambda t: t[0])

    if len(primary_sorted) > 256:
        raise RuntimeError(f"Too many unique emojis ({len(primary_sorted)} > 256 token limit)")

    cp_to_glyph_idx = {cp: idx for idx, (_, cp, _) in enumerate(primary_sorted)}

    # Validate and sort alias table by compact key
    alias_sorted: list[tuple[int, int, int]] = []
    seen_aliases: set[int] = set()
    for alias_cp, target_cp in ALIASES:
        if alias_cp in seen_cps:
            raise RuntimeError(f"Alias U+{alias_cp:04X} collides with unique emoji")
        if alias_cp in seen_aliases:
            raise RuntimeError(f"Duplicate alias U+{alias_cp:04X}")
        if target_cp not in cp_to_glyph_idx:
            raise RuntimeError(f"Alias U+{alias_cp:04X} points to missing canonical U+{target_cp:04X}")
        seen_aliases.add(alias_cp)
        alias_sorted.append((encode_compact_key(alias_cp), alias_cp, cp_to_glyph_idx[target_cp]))
    alias_sorted.sort(key=lambda t: t[0])

    # Load 1x PNG atlas
    w, h, img = read_png_binary(atlas_path)
    if w % SIZE != 0 or h % SIZE != 0:
        raise RuntimeError(f"Atlas {atlas_path} dimensions {w}x{h} must be multiples of {SIZE}")
    cols = w // SIZE
    rows = h // SIZE
    if cols * rows < len(primary_sorted):
        raise RuntimeError(f"Atlas {atlas_path} only has {cols * rows} tiles, need {len(primary_sorted)}")

    grids: list[list[list[int]]] = []
    packed_list: list[bytes] = []
    for idx, (_, cp, desc) in enumerate(primary_sorted):
        tr, tc = divmod(idx, cols)
        grid = [img[tr * SIZE + y][tc * SIZE : tc * SIZE + SIZE] for y in range(SIZE)]
        ink = sum(sum(r) for r in grid)
        if ink == 0:
            raise RuntimeError(f"Empty glyph at tile [{idx}] U+{cp:04X} ({desc})")
        grids.append(grid)
        packed_list.append(pack_16x16(grid))

    # Emit compact C99 header
    lines = [
        "/* AUTO-GENERATED by tools/generate_emojis.py from tools/emoji_16x16_atlas.png -- DO NOT EDIT BY HAND */",
        "/* Derived from Google Noto Emoji (SIL OFL-1.1) and original BranOwl Labs 16x16 1-bit pixel art. */",
        "#ifndef PM_EMOJI_16X16_DATA_H",
        "#define PM_EMOJI_16X16_DATA_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define PM_EMOJI_SIZE {SIZE}u",
        f"#define PM_EMOJI_PACKED_BYTES {PACKED_BYTES}u",
        f"#define PM_EMOJI_GLYPH_COUNT {len(primary_sorted)}u",
        f"#define PM_EMOJI_ALIAS_COUNT {len(alias_sorted)}u",
        "",
        "/* Canonical glyph indices for Unicode category fallbacks */",
        f"#define PM_EMOJI_IDX_FALLBACK_SMILEY {cp_to_glyph_idx[0x1F610]}u /* U+1F610 neutral face */",
        f"#define PM_EMOJI_IDX_FALLBACK_FOOD   {cp_to_glyph_idx[0x1F354]}u /* U+1F354 hamburger */",
        f"#define PM_EMOJI_IDX_FALLBACK_FLAG   {cp_to_glyph_idx[0x1F6A9]}u /* U+1F6A9 triangular flag */",
        f"#define PM_EMOJI_IDX_FALLBACK_NATURE {cp_to_glyph_idx[0x1F332]}u /* U+1F332 evergreen tree */",
        f"#define PM_EMOJI_IDX_FALLBACK_ANIMAL {cp_to_glyph_idx[0x1F436]}u /* U+1F436 dog */",
        "",
        "/* Compact 16-bit codepoint key:",
        " *   bit15 == 0 -> U+2000..U+2FFF (key = cp - 0x2000)",
        " *   bit15 == 1 -> U+1F000..U+1FFFF (key = 0x8000 | (cp - 0x1F000))",
        " */",
        "static const uint16_t pm_emoji_keys[PM_EMOJI_GLYPH_COUNT] = {",
    ]
    row_items = []
    for idx, (key, cp, desc) in enumerate(primary_sorted):
        row_items.append(f"0x{key:04X}u")
        if len(row_items) == 10 or idx == len(primary_sorted) - 1:
            lines.append("    " + ", ".join(row_items) + ",")
            row_items = []
    lines.append("};")
    lines.append("")
    lines.append("/* Tightly bit-packed 16x16 1-bit sprites (32 bytes each, row-major MSB-first) */")
    lines.append("static const uint8_t pm_emoji_bitmaps[PM_EMOJI_GLYPH_COUNT][PM_EMOJI_PACKED_BYTES] = {")
    for idx, ((key, cp, desc), pbytes) in enumerate(zip(primary_sorted, packed_list)):
        hex_bytes = ", ".join(f"0x{b:02X}u" for b in pbytes)
        lines.append(f"    {{ {hex_bytes} }}, /* [{idx:3d}] U+{cp:04X} {desc} */")
    lines.append("};")
    lines.append("")
    lines.append("typedef struct {")
    lines.append("    uint16_t key;")
    lines.append("    uint8_t glyph_idx;")
    lines.append("} pm_emoji_alias_t;")
    lines.append("")
    lines.append("static const pm_emoji_alias_t pm_emoji_aliases[PM_EMOJI_ALIAS_COUNT] = {")
    for key, cp, g_idx in alias_sorted:
        lines.append(f"    {{ 0x{key:04X}u, {g_idx:3d}u }}, /* U+{cp:04X} */")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* PM_EMOJI_16X16_DATA_H */")
    lines.append("")

    out_header.write_text("\n".join(lines), encoding="ascii", newline="\n")
    write_contact_sheets(grids, out_pbm, args.preview)

    rodata_bytes = (
        len(primary_sorted) * 2
        + len(primary_sorted) * PACKED_BYTES
        + len(alias_sorted) * 4
    )
    print(f"Generated {len(primary_sorted)} unique 16x16 glyphs + {len(alias_sorted)} aliases "
          f"= {len(primary_sorted) + len(alias_sorted)} recognized emojis")
    print(f"Estimated Flash .rodata: {rodata_bytes} bytes ({rodata_bytes / 1024.0:.2f} KB), 0 B RAM")
    print(f"Header: {out_header}")


if __name__ == "__main__":
    main()
