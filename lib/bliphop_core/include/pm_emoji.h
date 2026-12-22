/**
 * BlipHop / PictoMesh 12x12 1-Bit Monochrome Emoji Atlas
 *
 * Pure C99, zero heap allocation, zero static RAM (all tables in .rodata Flash).
 * Shared between:
 *  - bliphop_core OP_TEXT drawing renderer (pm_render.c)
 *  - Meshtastic InkHUD text pipeline (AppletFont.cpp + Applet.cpp)
 */
#ifndef PM_EMOJI_H
#define PM_EMOJI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_EMOJI_WIDTH     12u
#define PM_EMOJI_HEIGHT    12u
#define PM_EMOJI_ADVANCE   13u  /* 12 px sprite + 1 px inter-glyph gap */

/*
 * 7-bit-clean 2-byte inline escape token for InkHUD single-byte font strings.
 *   b0 = 0x1C + (glyph_idx >> 6)     -> 0x1C..0x1F (ASCII FS/GS/RS/US, MSB == 0)
 *   b1 = 0x30 + (glyph_idx & 0x3F)   -> 0x30..0x6F ('0'..'o', printable ASCII, MSB == 0)
 *
 * Properties:
 *  - Supports up to 256 glyphs (0..255).
 *  - Never contains 0x00, ' ', '\n', '\r', 0x1A (InkHUD SUB), or any byte >= 0x80.
 *  - Idempotent when passed through AppletFont::decodeUTF8() multiple times
 *    (e.g. NotificationApplet::parse() wrapping parseShortName()).
 */
#define PM_EMOJI_ESC_FIRST 0x1Cu
#define PM_EMOJI_ESC_LAST  0x1Fu
#define PM_EMOJI_ESC_BASE  0x30u

/** Number of unique 12x12 monochrome emoji sprites stored in Flash. */
uint16_t pm_emoji_glyph_count(void);

/** Number of additional codepoint aliases mapped onto canonical sprites. */
uint16_t pm_emoji_alias_count(void);

/**
 * Look up a Unicode scalar codepoint in the emoji atlas (canonical + aliases).
 * Returns glyph index (0 .. pm_emoji_glyph_count() - 1) on match, or -1 if unsupported.
 */
int16_t pm_emoji_lookup(uint32_t codepoint);

/**
 * Returns true for non-spacing emoji modifiers that should be dropped silently
 * rather than rendered as an unprintable fallback (U+FE0E, U+FE0F, Fitzpatrick
 * skin-tone modifiers U+1F3FB..U+1F3FF).
 */
bool pm_emoji_is_ignorable_modifier(uint32_t codepoint);

/**
 * Query a single 1-bit pixel of a 12x12 emoji sprite.
 * Returns true if the pixel is ink (foreground), false if background/out-of-bounds.
 */
bool pm_emoji_get_pixel(uint8_t glyph_idx, uint8_t x, uint8_t y);

/**
 * Safely decode one UTF-8 scalar from s[0..len-1] without out-of-bounds reads.
 * Writes the decoded Unicode codepoint (or 0xFFFD on malformed sequence) to *out_cp
 * and returns the number of input bytes consumed (1..4, or 0 if len == 0).
 */
uint8_t pm_emoji_decode_utf8(const uint8_t *s, size_t len, uint32_t *out_cp);

/**
 * Encode a valid glyph index into a 2-byte 7-bit-clean InkHUD escape token.
 * Returns 2 on success, or 0 if glyph_idx is out of range.
 */
uint8_t pm_emoji_encode_token(uint8_t glyph_idx, uint8_t out[2]);

/**
 * Decode a 2-byte InkHUD escape token back to a glyph index.
 * Returns glyph index (0 .. pm_emoji_glyph_count() - 1) if valid, or -1 otherwise.
 */
int16_t pm_emoji_decode_token(uint8_t b0, uint8_t b1);

#ifdef __cplusplus
}
#endif

#endif /* PM_EMOJI_H */
