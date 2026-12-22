/**
 * PictoMesh v1 Bit-Packed Mini-JBIG (codec = 2) Decoder
 *
 * Bit-exact C99 port of MiniJbigCodec.kt using the shared 10.2 KB pm_scratch_t union
 * (zero malloc, strictly bounded RAM for Nordic nRF52840):
 *  - 1-bit Thermal up to 256x256: full 1bpp packed buffer (8 KB) + probs[1024] (2 KB)
 *  - 2-bit & 3-bit Retro Film up to 128x128: up to 3 packed bitplanes (6 KB) + probs[2048] (4 KB)
 *  - Oversized (>128px) 2/3-bit: Gray-code Plane-0 MSB streaming fallback (2.2 KB)
 */
#ifndef PM_JBIG_H
#define PM_JBIG_H

#include "pm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_JBIG_MAGIC       0x4Cu /* 'L' */
#define PM_JBIG_ALGO        2u    /* Spatial I-frame */
#define PM_JBIG_ALGO_PFRAME 3u    /* Temporal P-frame */

/**
 * Parses and validates the Mini-JBIG header without decoding pixel data.
 * Sets *bitstream_offset_out to the byte offset where the arithmetic bitstream starts.
 */
pm_status_t pm_jbig_parse_header(
    const uint8_t *wire,
    size_t wire_len,
    pm_jbig_info_t *info_out,
    size_t *bitstream_offset_out
);

/**
 * Decodes a complete Mini-JBIG payload into [scratch].
 *
 * After PM_OK:
 *  - Query individual pixel palette indices (0..7) via pm_jbig_get_index(scratch, info, x, y)
 *  - Query 1-bit dithered E-Ink pixel (true = black ink, false = white paper) via
 *    pm_jbig_get_eink_ink(scratch, info, x, y)
 *
 * NOTE: The decoded pixel buffers reside inside [scratch]; do not reuse [scratch]
 * for another inflate/decode until rendering of this raster completes.
 */
pm_status_t pm_jbig_decode(
    const uint8_t *wire,
    size_t wire_len,
    pm_scratch_t *scratch,
    pm_jbig_info_t *info_out
);

/**
 * Decodes a Mini-JBIG Temporal P-Frame (algo = 3) into [scratch] using an already-decoded
 * reference frame in [ref_scratch] / [ref_info] of matching (width, height, bpp).
 * Supports both lossless and Tidy 8x8 Tile-Skip (use_tile_skip = 1) streams with zero malloc.
 */
pm_status_t pm_jbig_decode_pframe(
    const uint8_t *wire,
    size_t wire_len,
    const pm_scratch_t *ref_scratch,
    const pm_jbig_info_t *ref_info,
    pm_scratch_t *scratch,
    pm_jbig_info_t *info_out
);

/**
 * Returns the decoded palette index (0 .. (1<<bpp)-1) at pixel (x, y)
 * from a previously decoded scratch workspace.
 */
uint8_t pm_jbig_get_index(
    const pm_scratch_t *scratch,
    const pm_jbig_info_t *info,
    uint16_t x,
    uint16_t y
);

/**
 * Returns true if pixel (x, y) should render as DARK INK on a 1-bit E-Ink display
 * (false = light paper), applying 2x2 ordered Bayer dithering on luminance for
 * 2-bit / 3-bit Retro Film styles and crisp 1-bit threshold for Thermal.
 */
bool pm_jbig_get_eink_ink(
    const pm_scratch_t *scratch,
    const pm_jbig_info_t *info,
    uint16_t x,
    uint16_t y
);

#ifdef __cplusplus
}
#endif

#endif /* PM_JBIG_H */
