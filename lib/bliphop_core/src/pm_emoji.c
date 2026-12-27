/**
 * BlipHop / PictoMesh 16x16 1-Bit Monochrome Emoji Atlas Implementation
 *
 * Pure C99, zero malloc, zero mutable static state.
 */
#include "pm_emoji.h"
#include "pm_emoji_16x16_data.h"

static bool encode_compact_key(uint32_t cp, uint16_t *out_key) {
    if (cp >= 0x2000u && cp <= 0x2FFFu) {
        *out_key = (uint16_t)(cp - 0x2000u);
        return true;
    }
    if (cp >= 0x1F000u && cp <= 0x1FFFFu) {
        *out_key = (uint16_t)(0x8000u | (cp - 0x1F000u));
        return true;
    }
    return false;
}

uint16_t pm_emoji_glyph_count(void) {
    return (uint16_t)PM_EMOJI_GLYPH_COUNT;
}

uint16_t pm_emoji_alias_count(void) {
    return (uint16_t)PM_EMOJI_ALIAS_COUNT;
}

static int16_t pm_emoji_category_fallback(uint32_t cp) {
    /* Unknown flags (country Regional Indicators + white/black/crossed/misc flags) -> triangular flag */
    if ((cp >= 0x1F1E6u && cp <= 0x1F1FFu) ||
        cp == 0x1F38Cu || cp == 0x1F3F3u || cp == 0x1F3F4u ||
        cp == 0x2690u || cp == 0x2691u) {
        return (int16_t)PM_EMOJI_IDX_FALLBACK_FLAG;
    }

    /* Unknown smileys / expressive faces -> neutral face */
    if ((cp >= 0x1F600u && cp <= 0x1F644u) ||
        (cp >= 0x1F910u && cp <= 0x1F917u) ||
        (cp >= 0x1F920u && cp <= 0x1F92Fu) ||
        (cp >= 0x1F970u && cp <= 0x1F976u) ||
        (cp >= 0x1F978u && cp <= 0x1F97Au) ||
        cp == 0x1F9D0u ||
        (cp >= 0x1FAE0u && cp <= 0x1FAE5u) ||
        (cp >= 0x1FAE8u && cp <= 0x1FAE9u) ||
        (cp >= 0x2639u && cp <= 0x263Bu)) {
        return (int16_t)PM_EMOJI_IDX_FALLBACK_SMILEY;
    }

    /* Unknown foods & drinks -> hamburger */
    if ((cp >= 0x1F32Du && cp <= 0x1F32Fu) ||
        cp == 0x1F336u || cp == 0x1F33Du ||
        (cp >= 0x1F345u && cp <= 0x1F37Fu) ||
        (cp >= 0x1F942u && cp <= 0x1F944u) ||
        (cp >= 0x1F950u && cp <= 0x1F96Fu) ||
        (cp >= 0x1F9C0u && cp <= 0x1F9CBu) ||
        (cp >= 0x1FAD0u && cp <= 0x1FADCu)) {
        return (int16_t)PM_EMOJI_IDX_FALLBACK_FOOD;
    }

    /* Unknown nature / plants / foliage -> evergreen tree */
    if ((cp >= 0x1F330u && cp <= 0x1F344u) ||
        cp == 0x2618u || cp == 0x1F30Bu || cp == 0x1F3DEu ||
        cp == 0x1F490u || cp == 0x1F940u ||
        (cp >= 0x1FAB4u && cp <= 0x1FABBu) || cp == 0x1FABEu) {
        return (int16_t)PM_EMOJI_IDX_FALLBACK_NATURE;
    }

    /* Unknown animals -> dog */
    if ((cp >= 0x1F400u && cp <= 0x1F43Fu) ||
        cp == 0x1F54Au || cp == 0x1F577u ||
        (cp >= 0x1F980u && cp <= 0x1F9AEu) ||
        (cp >= 0x1FAB0u && cp <= 0x1FAB3u) ||
        cp == 0x1FABCu || cp == 0x1FACEu || cp == 0x1FACFu) {
        return (int16_t)PM_EMOJI_IDX_FALLBACK_ANIMAL;
    }

    return -1;
}

int16_t pm_emoji_lookup(uint32_t codepoint) {
    uint16_t key = 0;
    if (!encode_compact_key(codepoint, &key)) {
        return -1;
    }

    /* Binary search canonical keys (sorted ascending) */
    uint16_t lo = 0;
    uint16_t hi = (uint16_t)PM_EMOJI_GLYPH_COUNT;
    while (lo < hi) {
        uint16_t mid = (uint16_t)(lo + ((hi - lo) >> 1));
        uint16_t mk = pm_emoji_keys[mid];
        if (mk == key) {
            return (int16_t)mid;
        }
        if (mk < key) {
            lo = (uint16_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }

    /* Binary search aliases (sorted ascending by key) */
    lo = 0;
    hi = (uint16_t)PM_EMOJI_ALIAS_COUNT;
    while (lo < hi) {
        uint16_t mid = (uint16_t)(lo + ((hi - lo) >> 1));
        uint16_t mk = pm_emoji_aliases[mid].key;
        if (mk == key) {
            return (int16_t)pm_emoji_aliases[mid].glyph_idx;
        }
        if (mk < key) {
            lo = (uint16_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }

    return pm_emoji_category_fallback(codepoint);
}

bool pm_emoji_is_ignorable_modifier(uint32_t codepoint) {
    if (codepoint == 0xFE0Eu || codepoint == 0xFE0Fu) {
        return true;
    }
    if (codepoint >= 0x1F3FBu && codepoint <= 0x1F3FFu) {
        return true;
    }
    if (codepoint >= 0xE0020u && codepoint <= 0xE007Fu) {
        return true;
    }
    return false;
}

bool pm_emoji_is_regional_indicator(uint32_t codepoint) {
    return (codepoint >= 0x1F1E6u && codepoint <= 0x1F1FFu);
}

bool pm_emoji_get_pixel(uint8_t glyph_idx, uint8_t x, uint8_t y) {
    if (glyph_idx >= PM_EMOJI_GLYPH_COUNT || x >= PM_EMOJI_WIDTH || y >= PM_EMOJI_HEIGHT) {
        return false;
    }
    uint16_t bit = (uint16_t)((uint16_t)y * PM_EMOJI_WIDTH + (uint16_t)x);
    uint8_t byte = pm_emoji_bitmaps[glyph_idx][bit >> 3];
    return ((byte >> (7u - (bit & 7u))) & 1u) != 0u;
}

uint8_t pm_emoji_decode_utf8(const uint8_t *s, size_t len, uint32_t *out_cp) {
    if (!s || len == 0) {
        if (out_cp) *out_cp = 0u;
        return 0u;
    }

    uint8_t b0 = s[0];
    if (b0 < 0x80u) {
        if (out_cp) *out_cp = (uint32_t)b0;
        return 1u;
    }

    if ((b0 & 0xE0u) == 0xC0u) {
        if (len >= 2u && (s[1] & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
            if (cp >= 0x80u) {
                if (out_cp) *out_cp = cp;
                return 2u;
            }
        }
        if (out_cp) *out_cp = 0xFFFDu;
        return 1u;
    }

    if ((b0 & 0xF0u) == 0xE0u) {
        if (len >= 3u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                          ((uint32_t)(s[1] & 0x3Fu) << 6) |
                          (uint32_t)(s[2] & 0x3Fu);
            if (cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu)) {
                if (out_cp) *out_cp = cp;
                return 3u;
            }
        }
        if (out_cp) *out_cp = 0xFFFDu;
        return 1u;
    }

    if ((b0 & 0xF8u) == 0xF0u) {
        if (len >= 4u &&
            (s[1] & 0xC0u) == 0x80u &&
            (s[2] & 0xC0u) == 0x80u &&
            (s[3] & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                          ((uint32_t)(s[1] & 0x3Fu) << 12) |
                          ((uint32_t)(s[2] & 0x3Fu) << 6) |
                          (uint32_t)(s[3] & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                if (out_cp) *out_cp = cp;
                return 4u;
            }
        }
        if (out_cp) *out_cp = 0xFFFDu;
        return 1u;
    }

    if (out_cp) *out_cp = 0xFFFDu;
    return 1u;
}

uint8_t pm_emoji_encode_token(uint8_t glyph_idx, uint8_t out[2]) {
    if (!out || glyph_idx >= PM_EMOJI_GLYPH_COUNT) {
        return 0u;
    }
    out[0] = (uint8_t)(PM_EMOJI_ESC_FIRST + (glyph_idx >> 6));
    out[1] = (uint8_t)(PM_EMOJI_ESC_BASE + (glyph_idx & 0x3Fu));
    return 2u;
}

int16_t pm_emoji_decode_token(uint8_t b0, uint8_t b1) {
    if (b0 < PM_EMOJI_ESC_FIRST || b0 > PM_EMOJI_ESC_LAST) {
        return -1;
    }
    if (b1 < PM_EMOJI_ESC_BASE || b1 > (uint8_t)(PM_EMOJI_ESC_BASE + 0x3Fu)) {
        return -1;
    }
    uint16_t idx = (uint16_t)(((uint16_t)(b0 - PM_EMOJI_ESC_FIRST) << 6) |
                              (uint16_t)(b1 - PM_EMOJI_ESC_BASE));
    if (idx >= PM_EMOJI_GLYPH_COUNT) {
        return -1;
    }
    return (int16_t)idx;
}
