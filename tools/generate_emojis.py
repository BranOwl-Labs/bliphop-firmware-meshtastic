#!/usr/bin/env python3
"""
Generates lib/bliphop_core/src/pm_emoji_12x12_data.h containing:
  - 190 unique 12x12 1-bit monochrome emoji sprites, tightly bit-packed (144 bits = 18 B/glyph)
  - Compact 16-bit codepoint keys (bit 15 = 0 -> U+2000..U+2FFF; bit 15 = 1 -> U+1F000..U+1FFFF)
  - Sorted 3-byte alias table (~80 common synonyms & colored variants -> existing glyph indices)

Uses Windows Segoe UI Emoji (seguiemj.ttf) monochrome outline glyphs (via GDI GetGlyphOutlineW
with TTF cmap Format 4/12 lookup) scaled into crisp 12x12 1-bit bitmaps, with optional
hand-tuned pixel overrides for maximum e-ink legibility.

Also writes a visual contact sheet (PBM + 4x scaled PNG) for inspection.
"""
from __future__ import annotations

import ctypes
import ctypes.wintypes as wt
import struct
import zlib
from pathlib import Path

SIZE = 12
PACKED_BYTES = (SIZE * SIZE + 7) // 8  # 18 bytes

FONT_PATH = Path(r"C:\Windows\Fonts\seguiemj.ttf")
FONT_FAMILY = "Segoe UI Emoji"

# 190 unique single-codepoint emojis (with peach kept distinct, black/white/crossed flags cut,
# snowman + full-moon-face added, and monochrome-redundant pairs collapsed into ALIASES below).
UNIQUE_EMOJIS: list[tuple[int, str]] = [
    # 1. Faces & Characters (40)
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
    (0x1F608, "smiling devil"),
    (0x1F47B, "ghost"),
    (0x1F480, "skull"),
    (0x1F47D, "alien"),
    (0x1F916, "robot"),
    (0x1F4A9, "pile of poo"),

    # 2. Gestures & People (19)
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
    (0x1F4AA, "flexed biceps"),
    (0x1F440, "eyes"),
    (0x1F9E0, "brain"),

    # 3. Hearts, Reactions & Symbols (20)
    (0x2764,  "heart"),
    (0x1F90D, "white heart"),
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
    (0x267B,  "recycling"),
    (0x1F4A4, "zzz"),
    (0x1F3B5, "musical note"),
    (0x1F514, "bell"),
    (0x1F4AC, "speech balloon"),
    (0x1F4A1, "light bulb"),

    # 4. Animals (26)
    (0x1F436, "dog"),
    (0x1F431, "cat"),
    (0x1F430, "rabbit"),
    (0x1F98A, "fox"),
    (0x1F43B, "bear"),
    (0x1F43C, "panda"),
    (0x1F428, "koala"),
    (0x1F42F, "tiger"),
    (0x1F981, "lion"),
    (0x1F42E, "cow"),
    (0x1F437, "pig"),
    (0x1F438, "frog"),
    (0x1F435, "monkey"),
    (0x1F414, "chicken"),
    (0x1F427, "penguin"),
    (0x1F989, "owl"),
    (0x1F985, "eagle"),
    (0x1F41D, "honeybee"),
    (0x1F98B, "butterfly"),
    (0x1F422, "turtle"),
    (0x1F40D, "snake"),
    (0x1F419, "octopus"),
    (0x1F433, "whale"),
    (0x1F988, "shark"),
    (0x1F980, "crab"),
    (0x1F43E, "paw prints"),

    # 5. Nature, Weather & Sky (23)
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
    (0x1F315, "full moon"),
    (0x1F31D, "full moon face"),
    (0x1F30D, "globe"),
    (0x1F332, "evergreen tree"),
    (0x1F334, "palm tree"),
    (0x1F335, "cactus"),
    (0x1F340, "four leaf clover"),
    (0x1F341, "maple leaf"),
    (0x1F338, "cherry blossom"),
    (0x1F339, "rose"),
    (0x1F344, "mushroom"),
    (0x1F30A, "water wave"),
    (0x26F0,  "mountain"),

    # 6. Food & Drink (24 — peach kept distinct!)
    (0x1F34E, "apple"),
    (0x1F34C, "banana"),
    (0x1F349, "watermelon"),
    (0x1F353, "strawberry"),
    (0x1F352, "cherries"),
    (0x1F351, "peach"),
    (0x1F951, "avocado"),
    (0x1F33D, "ear of corn"),
    (0x1F955, "carrot"),
    (0x1F35E, "bread"),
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

    # 7. Travel, Outdoors, Radio & Tech (20)
    (0x1F697, "car"),
    (0x1F68C, "bus"),
    (0x1F691, "ambulance"),
    (0x1F6B2, "bicycle"),
    (0x1F682, "locomotive"),
    (0x2708,  "airplane"),
    (0x1F680, "rocket"),
    (0x26F5,  "sailboat"),
    (0x2693,  "anchor"),
    (0x26FA,  "tent"),
    (0x1F3E0, "house"),
    (0x1F5FA, "world map"),
    (0x1F9ED, "compass"),
    (0x1F4E1, "satellite antenna"),
    (0x1F4FB, "radio"),
    (0x1F4F1, "mobile phone"),
    (0x1F4BB, "laptop"),
    (0x1F50B, "battery"),
    (0x26A1,  "high voltage"),
    (0x1F526, "flashlight"),

    # 8. Activities, Objects & BlipHop Favorites (15)
    (0x1F58D, "crayon"),
    (0x1F3A8, "artist palette"),
    (0x1F4F7, "camera"),
    (0x1F3A4, "microphone"),
    (0x1F3A7, "headphone"),
    (0x1F3AE, "video game"),
    (0x1F3B2, "game die"),
    (0x1F3AF, "direct hit"),
    (0x26BD,  "soccer ball"),
    (0x1F3C0, "basketball"),
    (0x1F3B8, "guitar"),
    (0x1F389, "party popper"),
    (0x1F381, "wrapped gift"),
    (0x1F511, "key"),
    (0x1F6E0, "hammer and wrench"),

    # 9. Flags (3 — checkered, pennant, golf)
    (0x1F3C1, "chequered flag"),
    (0x1F6A9, "triangular flag"),
    (0x26F3,  "flag in hole"),
]

# Aliases: (alias_codepoint, canonical_codepoint)
ALIASES: list[tuple[int, int]] = [
    # Collapsed redundancies from original 200 list
    (0x1F923, 0x1F602),  # 🤣 -> 😂
    (0x1F970, 0x1F60D),  # 🥰 -> 😍
    (0x1F918, 0x1F91F),  # 🤘 -> 🤟
    (0x1F496, 0x2764),   # 💖 -> ❤️
    (0x1F31F, 0x2B50),   # 🌟 -> ⭐
    (0x1F3D4, 0x26F0),   # 🏔️ -> ⛰️
    (0x1F33B, 0x1F338),  # 🌻 -> 🌸
    (0x270F,  0x1F58D),  # ✏️ -> 🖍️
    (0x1F692, 0x1F691),  # 🚒 -> 🚑

    # Colored hearts & heart variants -> ❤️
    (0x1F9E1, 0x2764),   # 🧡
    (0x1F49B, 0x2764),   # 💛
    (0x1F49A, 0x2764),   # 💚
    (0x1F499, 0x2764),   # 💙
    (0x1F49C, 0x2764),   # 💜
    (0x1F5A4, 0x2764),   # 🖤
    (0x1F90E, 0x2764),   # 🤎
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


# Hand-tuned 12x12 pixel overrides for hero emojis where Segoe's monochrome outline
# hatches, fills in, or loses thin rays at 12x12. Each row is 12 chars ('#' = ink, '.' = bg).
HAND_TUNED_12X12: dict[int, list[str]] = {
    0x2600: [  # ☀️ sun with 8 crisp rays
        ".....##.....",
        ".#...##...#.",
        "..#......#..",
        "....####....",
        "...######...",
        "##.######.##",
        "##.######.##",
        "...######...",
        "....####....",
        "..#......#..",
        ".#...##...#.",
        ".....##.....",
    ],
    0x2601: [  # ☁️ outlined fluffy cloud
        "............",
        "............",
        "....####....",
        "...#....#...",
        "..#......##.",
        ".##........#",
        "#..........#",
        "#..........#",
        ".##########.",
        "............",
        "............",
        "............",
    ],
    0x2603: [  # ☃️ snowman with top hat & arms
        "....####....",
        "....####....",
        "..########..",
        "...#....#...",
        "...#.##.#...",
        "#...####...#",
        ".#.#....#.#.",
        "..#..##..#..",
        "..#......#..",
        "..#..##..#..",
        "...#....#...",
        "....####....",
    ],
    0x2764: [  # ❤️ crisp solid black heart (contrasts 🤍 outline heart)
        "............",
        "..###..###..",
        ".##########.",
        "############",
        "############",
        "############",
        ".##########.",
        "..########..",
        "...######...",
        "....####....",
        ".....##.....",
        "............",
    ],
    0x1F525: [  # 🔥 crisp flame with hollow inner core
        "......#.....",
        ".....##.....",
        "....###.....",
        "...####..#..",
        "..#####.##..",
        "..###.###...",
        ".###..####..",
        ".###..####..",
        ".###...###..",
        "..##...###..",
        "...######...",
        "....####....",
    ],
    0x1F351: [  # 🍑 peach with leaf & unmistakable cleft
        ".....###....",
        "......#.##..",
        "..###.#.....",
        ".#####.###..",
        "#####.#####.",
        "####..#####.",
        "####...####.",
        "#####..####.",
        ".####.####..",
        "..#######...",
        "...#####....",
        ".....#......",
    ],
    0x2744: [  # ❄️ crisp 6-point snowflake
        ".....##.....",
        ".#..#..#..#.",
        "..#..##..#..",
        "...#.###.#..",
        ".###.##.###.",
        "##..####..##",
        "##..####..##",
        ".###.##.###.",
        "...#.###.#..",
        "..#..##..#..",
        ".#..#..#..#.",
        ".....##.....",
    ],
    0x1F327: [  # 🌧️ cloud with crisp diagonal rain drops
        "....####....",
        "...#....#...",
        "..#......##.",
        ".##........#",
        "#..........#",
        ".##########.",
        "............",
        "..#..#..#...",
        ".#..#..#....",
        "............",
        "...#..#..#..",
        "..#..#..#...",
    ],
    0x26C8: [  # ⛈️ cloud with lightning bolt
        "....####....",
        "...#....#...",
        "..#......##.",
        ".##........#",
        ".##########.",
        "......##....",
        ".....##.....",
        "....#####...",
        "......##....",
        ".....##.....",
        "....##......",
        "....#.......",
    ],
    0x1F4E1: [  # 📡 satellite dish with signal arcs
        ".......##...",
        ".....##..#..",
        "........#.#.",
        ".#....##..#.",
        ".##.....#...",
        ".###.#......",
        "..#####.....",
        "...#####....",
        "....####....",
        "....##......",
        "...####.....",
        "..######....",
    ],
    0x1F50B: [  # 🔋 battery with terminal & charge bars
        "....####....",
        "..########..",
        "..#......#..",
        "..#.####.#..",
        "..#.####.#..",
        "..#......#..",
        "..#.####.#..",
        "..#.####.#..",
        "..#......#..",
        "..#.####.#..",
        "..#......#..",
        "..########..",
    ],
    0x1F989: [  # 🦉 cute owl with big eyes & beak
        "..##....##..",
        "..########..",
        ".##..##..##.",
        ".#.#.##.#.#.",
        ".##..##..##.",
        ".####..####.",
        ".#..####..#.",
        ".#.#.##.#.#.",
        ".#..####..#.",
        "..#......#..",
        "...######...",
        "...##..##...",
    ],
    0x1F58D: [  # 🖍️ crisp diagonal crayon (for Scribble Wall names!)
        "........##..",
        ".......####.",
        "......##..##",
        ".....##..##.",
        "....######..",
        "...##..##...",
        "..######....",
        ".##..##.....",
        ".#####......",
        "#####.......",
        "###.........",
        "##..........",
    ],
    0x1F60D: [  # 😍 clear heart-eyes smiley
        "...######...",
        "..#......#..",
        ".#........#.",
        "#.##.##.#..#",
        "#.#####.##.#",
        "#..###..##.#",
        "#...#....#.#",
        "#..#....#..#",
        ".#..####..#.",
        ".#........#.",
        "..#......#..",
        "...######...",
    ],
}


def parse_ascii_grid(rows: list[str]) -> list[list[int]]:
    assert len(rows) == SIZE and all(len(r) == SIZE for r in rows)
    return [[1 if ch == "#" else 0 for ch in r] for r in rows]


def encode_compact_key(cp: int) -> int:
    """Packs U+2000..U+2FFF into 0x0000..0x0FFF and U+1F000..U+1FFFF into 0x8000..0x8FFF."""
    if 0x2000 <= cp <= 0x2FFF:
        return cp - 0x2000
    if 0x1F000 <= cp <= 0x1FFFF:
        return 0x8000 | (cp - 0x1F000)
    raise ValueError(f"Codepoint U+{cp:04X} outside compact key planes U+2000..U+2FFF / U+1F000..U+1FFFF")


def parse_ttf_cmap(ttf_bytes: bytes) -> dict[int, int]:
    """Parses TrueType cmap Format 4 & Format 12 subtables into {codepoint: glyph_id}."""
    num_tables = struct.unpack_from(">H", ttf_bytes, 4)[0]
    cmap_off = None
    for i in range(num_tables):
        tag = ttf_bytes[12 + i * 16 : 16 + i * 16]
        if tag == b"cmap":
            cmap_off = struct.unpack_from(">I", ttf_bytes, 12 + i * 16 + 8)[0]
            break
    if cmap_off is None:
        raise RuntimeError("No cmap table found in font")

    num_subtables = struct.unpack_from(">H", ttf_bytes, cmap_off + 2)[0]
    mapping: dict[int, int] = {}

    for i in range(num_subtables):
        plat, enc, sub_rel = struct.unpack_from(">HHI", ttf_bytes, cmap_off + 4 + i * 8)
        sub_off = cmap_off + sub_rel
        fmt = struct.unpack_from(">H", ttf_bytes, sub_off)[0]
        if fmt == 12:
            n_groups = struct.unpack_from(">I", ttf_bytes, sub_off + 12)[0]
            for g in range(n_groups):
                start_cp, end_cp, start_gid = struct.unpack_from(">III", ttf_bytes, sub_off + 16 + g * 12)
                if end_cp > 0x20000:
                    continue
                for cp in range(start_cp, end_cp + 1):
                    mapping[cp] = start_gid + (cp - start_cp)
        elif fmt == 4 and (plat == 3 and enc == 1 or plat == 0):
            seg_count = struct.unpack_from(">H", ttf_bytes, sub_off + 6)[0] // 2
            end_codes_off = sub_off + 14
            start_codes_off = end_codes_off + seg_count * 2 + 2
            id_delta_off = start_codes_off + seg_count * 2
            id_range_off = id_delta_off + seg_count * 2
            for s in range(seg_count):
                end_c = struct.unpack_from(">H", ttf_bytes, end_codes_off + s * 2)[0]
                start_c = struct.unpack_from(">H", ttf_bytes, start_codes_off + s * 2)[0]
                delta = struct.unpack_from(">h", ttf_bytes, id_delta_off + s * 2)[0]
                ro_pos = id_range_off + s * 2
                ro = struct.unpack_from(">H", ttf_bytes, ro_pos)[0]
                if start_c == 0xFFFF:
                    continue
                for cp in range(start_c, end_c + 1):
                    if cp in mapping:
                        continue
                    if ro == 0:
                        gid = (cp + delta) & 0xFFFF
                    else:
                        gid_off = ro_pos + ro + (cp - start_c) * 2
                        gid = struct.unpack_from(">H", ttf_bytes, gid_off)[0]
                        if gid != 0:
                            gid = (gid + delta) & 0xFFFF
                    if gid != 0:
                        mapping[cp] = gid
    return mapping


# --- Windows GDI Monochrome Glyph Outline Rasterizer ---
class GLYPHMETRICS(ctypes.Structure):
    _fields_ = [
        ("gmBlackBoxX", wt.UINT),
        ("gmBlackBoxY", wt.UINT),
        ("gmptGlyphOrigin", wt.POINT),
        ("gmCellIncX", ctypes.c_short),
        ("gmCellIncY", ctypes.c_short),
    ]


class FIXED(ctypes.Structure):
    _fields_ = [("fract", wt.WORD), ("value", ctypes.c_short)]


class MAT2(ctypes.Structure):
    _fields_ = [("eM11", FIXED), ("eM12", FIXED), ("eM21", FIXED), ("eM22", FIXED)]


GGO_GRAY8_BITMAP = 6
GGO_GLYPH_INDEX = 0x0080


class GdiGlyphRasterizer:
    def __init__(self, family: str, height_px: int = 48):
        self.gdi32 = ctypes.windll.gdi32
        self.hdc = self.gdi32.CreateCompatibleDC(None)
        self.hfont = self.gdi32.CreateFontW(
            -height_px, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 4, 0, family
        )
        self.old_font = self.gdi32.SelectObject(self.hdc, self.hfont)
        self.mat = MAT2(
            FIXED(0, 1), FIXED(0, 0),
            FIXED(0, 0), FIXED(0, 1),
        )

    def close(self) -> None:
        if self.old_font:
            self.gdi32.SelectObject(self.hdc, self.old_font)
        if self.hfont:
            self.gdi32.DeleteObject(self.hfont)
        if self.hdc:
            self.gdi32.DeleteDC(self.hdc)

    def rasterize_glyph_12x12(self, gid: int) -> list[list[int]]:
        gm = GLYPHMETRICS()
        flags = GGO_GLYPH_INDEX | GGO_GRAY8_BITMAP
        buf_size = self.gdi32.GetGlyphOutlineW(
            self.hdc, gid, flags, ctypes.byref(gm), 0, None, ctypes.byref(self.mat)
        )
        if buf_size == 0 or buf_size == 0xFFFFFFFF or gm.gmBlackBoxX == 0 or gm.gmBlackBoxY == 0:
            return [[0] * SIZE for _ in range(SIZE)]

        buf = (ctypes.c_ubyte * buf_size)()
        res = self.gdi32.GetGlyphOutlineW(
            self.hdc, gid, flags, ctypes.byref(gm), buf_size, buf, ctypes.byref(self.mat)
        )
        if res == 0xFFFFFFFF:
            return [[0] * SIZE for _ in range(SIZE)]

        w = gm.gmBlackBoxX
        h = gm.gmBlackBoxY
        stride = (w + 3) & ~3

        # Build normalized float coverage grid [0.0..1.0] (GGO_GRAY8 uses 0..64)
        src = [[buf[y * stride + x] / 64.0 for x in range(w)] for y in range(h)]

        # Fit aspect-preserving into 12x12 with tight centering
        scale = min(SIZE / float(w), SIZE / float(h))
        dst_w = max(1, min(SIZE, round(w * scale)))
        dst_h = max(1, min(SIZE, round(h * scale)))
        ox = (SIZE - dst_w) / 2.0
        oy = (SIZE - dst_h) / 2.0

        # Area-average downsample + slight max-pooling boost so 1-px outline strokes survive 4x reduction
        cov = [[0.0] * SIZE for _ in range(SIZE)]
        for dy in range(SIZE):
            sy0 = (dy - oy) / scale
            sy1 = (dy + 1.0 - oy) / scale
            if sy1 <= 0.0 or sy0 >= h:
                continue
            iy0 = max(0, int(sy0))
            iy1 = min(h, int(sy1) + (1 if sy1 > int(sy1) else 0))
            for dx in range(SIZE):
                sx0 = (dx - ox) / scale
                sx1 = (dx + 1.0 - ox) / scale
                if sx1 <= 0.0 or sx0 >= w:
                    continue
                ix0 = max(0, int(sx0))
                ix1 = min(w, int(sx1) + (1 if sx1 > int(sx1) else 0))
                total = 0.0
                peak = 0.0
                cnt = 0
                for sy in range(iy0, iy1):
                    row = src[sy]
                    for sx in range(ix0, ix1):
                        v = row[sx]
                        total += v
                        if v > peak:
                            peak = v
                        cnt += 1
                if cnt > 0:
                    avg = total / cnt
                    # Blend area average (0.72) + peak (0.28) to preserve crisp thin outlines
                    cov[dy][dx] = 0.72 * avg + 0.28 * peak

        # Adaptive threshold targeting crisp 28%..52% ink fill on 12x12 monochrome e-ink
        best_grid = [[1 if cov[y][x] >= 0.38 else 0 for x in range(SIZE)] for y in range(SIZE)]
        ink = sum(sum(r) for r in best_grid)
        if ink < 20:
            best_grid = [[1 if cov[y][x] >= 0.26 else 0 for x in range(SIZE)] for y in range(SIZE)]
        elif ink > 88:
            best_grid = [[1 if cov[y][x] >= 0.52 else 0 for x in range(SIZE)] for y in range(SIZE)]
        return best_grid


def pack_12x12(grid: list[list[int]]) -> bytes:
    """Tightly bit-packs 12x12 (144 bits, row-major MSB-first) into exactly 18 bytes."""
    out = bytearray(PACKED_BYTES)
    bit_idx = 0
    for y in range(SIZE):
        for x in range(SIZE):
            if grid[y][x]:
                out[bit_idx >> 3] |= (0x80 >> (bit_idx & 7))
            bit_idx += 1
    return bytes(out)


def write_png_gray(path: Path, width: int, height: int, pixels: bytearray) -> None:
    """Minimal zero-dependency 8-bit grayscale PNG writer."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    for y in range(height):
        raw.append(0)  # filter type 0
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
    png_path: Path,
) -> None:
    cols = 19
    rows = (len(grids) + cols - 1) // cols
    pad = 3
    cell = SIZE + pad * 2
    img_w = cols * cell
    img_h = rows * cell

    # 1. PBM (1x native 1-bit)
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

    # 2. 4x zoomed grayscale PNG with subtle cell borders for easy visual inspection
    scale = 4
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
            # subtle light gray frame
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
    repo_root = Path(__file__).resolve().parent.parent
    out_header = repo_root / "lib" / "bliphop_core" / "src" / "pm_emoji_12x12_data.h"
    out_pbm = repo_root / "lib" / "bliphop_core" / "test" / "emoji_contact_sheet.pbm"
    out_png = Path(
        r"C:\Users\Brandon\.gemini\antigravity\brain\8ea730ac-f258-4715-8066-04cca604ae48\emoji_12x12_contact_sheet.png"
    )

    # Validate uniqueness & sort primary table by compact key for O(log N) binary search
    seen_cps: set[int] = set()
    primary_sorted: list[tuple[int, int, str]] = []
    for cp, desc in UNIQUE_EMOJIS:
        if cp in seen_cps:
            raise RuntimeError(f"Duplicate unique emoji U+{cp:04X}")
        seen_cps.add(cp)
        primary_sorted.append((encode_compact_key(cp), cp, desc))
    primary_sorted.sort(key=lambda t: t[0])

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

    # Load font cmap & rasterize
    cmap = parse_ttf_cmap(FONT_PATH.read_bytes())
    rast = GdiGlyphRasterizer(FONT_FAMILY, height_px=48)
    grids: list[list[list[int]]] = []
    packed_list: list[bytes] = []
    missing_in_font: list[tuple[int, str]] = []

    try:
        for _, cp, desc in primary_sorted:
            if cp in HAND_TUNED_12X12:
                grid = parse_ascii_grid(HAND_TUNED_12X12[cp])
            else:
                gid = cmap.get(cp, 0)
                if gid == 0:
                    missing_in_font.append((cp, desc))
                    grid = [[0] * SIZE for _ in range(SIZE)]
                else:
                    grid = rast.rasterize_glyph_12x12(gid)
                    ink = sum(sum(r) for r in grid)
                    if ink == 0:
                        missing_in_font.append((cp, desc))
            grids.append(grid)
            packed_list.append(pack_12x12(grid))
    finally:
        rast.close()

    if missing_in_font:
        print("WARNING: missing/empty glyphs in font:")
        for cp, desc in missing_in_font:
            print(f"  U+{cp:04X} ({desc})")

    # Emit compact C99 header
    lines = [
        "/* AUTO-GENERATED by tools/generate_emojis.py -- DO NOT EDIT BY HAND */",
        "#ifndef PM_EMOJI_12X12_DATA_H",
        "#define PM_EMOJI_12X12_DATA_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define PM_EMOJI_SIZE {SIZE}u",
        f"#define PM_EMOJI_PACKED_BYTES {PACKED_BYTES}u",
        f"#define PM_EMOJI_GLYPH_COUNT {len(primary_sorted)}u",
        f"#define PM_EMOJI_ALIAS_COUNT {len(alias_sorted)}u",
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
    lines.append("/* Tightly bit-packed 12x12 1-bit sprites (18 bytes each, row-major MSB-first) */")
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
    lines.append("#endif /* PM_EMOJI_12X12_DATA_H */")
    lines.append("")

    out_header.write_text("\n".join(lines), encoding="ascii")
    write_contact_sheets(grids, out_pbm, out_png)

    rodata_bytes = (
        len(primary_sorted) * 2
        + len(primary_sorted) * PACKED_BYTES
        + len(alias_sorted) * 4  # struct aligned to 4B (or 3B packed)
    )
    print(f"Generated {len(primary_sorted)} unique 12x12 glyphs + {len(alias_sorted)} aliases "
          f"= {len(primary_sorted) + len(alias_sorted)} recognized emojis")
    print(f"Estimated Flash .rodata: {rodata_bytes} bytes ({rodata_bytes / 1024.0:.2f} KB), 0 B RAM")
    print(f"Header: {out_header}")
    print(f"Preview PNG: {out_png}")


if __name__ == "__main__":
    main()
