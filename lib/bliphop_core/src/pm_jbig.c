/**
 * PictoMesh v1 Bit-Packed Mini-JBIG (codec = 2) Decoder Implementation
 *
 * Exact match with app/src/main/java/com/pictomesh/app/media/MiniJbigCodec.kt
 */
#include "pm_jbig.h"
#include <string.h>

#define JBIG_PROB_BITS   12u
#define JBIG_PROB_SCALE  4096u
#define JBIG_PROB_HALF   2048u

#define JBIG_CODE_BITS   32u
#define JBIG_TOP_VALUE   0xFFFFFFFFULL
#define JBIG_HALF        0x80000000ULL
#define JBIG_FIRST_QTR   0x40000000ULL
#define JBIG_THIRD_QTR   0xC0000000ULL

/* Preset palettes converted from MiniJbigCodec.kt ARGB -> RGB565 */
static uint16_t argb_to_rgb565(uint32_t argb) {
    uint32_t r = (argb >> 16) & 0xFFu;
    uint32_t g = (argb >> 8)  & 0xFFu;
    uint32_t b =  argb        & 0xFFu;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void resolve_preset_palette(uint8_t preset_id, uint8_t bpp, uint16_t out[8], uint8_t *count_out) {
    static const uint32_t pal_thermal[2]    = { 0xFF141414u, 0xFFF4F3EEu };
    static const uint32_t pal_gameboy[4]    = { 0xFF0F380Fu, 0xFF306230u, 0xFF8BAC0Fu, 0xFF9BBC0Fu };
    static const uint32_t pal_sunset[4]     = { 0xFF2B1B6Eu, 0xFF7A288Au, 0xFFF25C54u, 0xFFFFD86Bu };
    static const uint32_t pal_woodblock[4]  = { 0xFF1A345Eu, 0xFF347A9Eu, 0xFFE88D5Au, 0xFFF7D89Cu };
    static const uint32_t pal_vaporwave[4]  = { 0xFF2D146Bu, 0xFFC4248Eu, 0xFF2CE8D8u, 0xFFB8FFF4u };
    /* Bonus Film Roll Palettes (5..9, exact match with MiniJbigCodec.kt) */
    static const uint32_t pal_amber_crt[2]  = { 0xFF1C1004u, 0xFFFFB000u };
    static const uint32_t pal_aerochrome[4] = { 0xFF1B282Cu, 0xFF6D214Fu, 0xFFE84363u, 0xFFF6E5D6u };
    static const uint32_t pal_riso_2ink[4]  = { 0xFF18293Au, 0xFF24A89Bu, 0xFFFF6B6Bu, 0xFFFAF3E3u };
    static const uint32_t pal_cyanotype[4]  = { 0xFF0D1F3Cu, 0xFF1E4D8Cu, 0xFF5B9BD5u, 0xFFEFF4F9u };
    static const uint32_t pal_campfire[4]   = { 0xFF2B1410u, 0xFF8F2D1Eu, 0xFFED7D31u, 0xFFFCE49Cu };

    const uint32_t *src = NULL;
    uint8_t src_len = 0;
    switch (preset_id) {
        case 0: src = pal_thermal;    src_len = 2; break;
        case 1: src = pal_gameboy;    src_len = 4; break;
        case 2: src = pal_sunset;     src_len = 4; break;
        case 3: src = pal_woodblock;  src_len = 4; break;
        case 4: src = pal_vaporwave;  src_len = 4; break;
        case 5: src = pal_amber_crt;  src_len = 2; break;
        case 6: src = pal_aerochrome; src_len = 4; break;
        case 7: src = pal_riso_2ink;  src_len = 4; break;
        case 8: src = pal_cyanotype;  src_len = 4; break;
        case 9: src = pal_campfire;   src_len = 4; break;
        default: break;
    }

    uint8_t needed = (uint8_t)(1u << bpp);
    *count_out = needed;
    if (src && src_len >= needed) {
        for (uint8_t i = 0; i < needed; i++) {
            out[i] = argb_to_rgb565(src[i]);
        }
    } else {
        for (uint8_t i = 0; i < needed; i++) {
            uint32_t v = (needed <= 1u) ? 0u : ((uint32_t)i * 255u) / (uint32_t)(needed - 1u);
            uint32_t argb = 0xFF000000u | (v << 16) | (v << 8) | v;
            out[i] = argb_to_rgb565(argb);
        }
    }
}

pm_status_t pm_jbig_parse_header(
    const uint8_t *wire,
    size_t wire_len,
    pm_jbig_info_t *info_out,
    size_t *bitstream_offset_out
) {
    if (!wire || !info_out || wire_len < 5) return PM_ERR_TRUNCATED;
    if (wire[0] != PM_JBIG_MAGIC) return PM_ERR_INVALID;

    uint8_t flags = wire[1];
    uint8_t algo = (uint8_t)((flags >> 6) & 0x03u);
    uint8_t bpp = (uint8_t)(((flags >> 4) & 0x03u) + 1u);
    if ((algo != PM_JBIG_ALGO && algo != PM_JBIG_ALGO_PFRAME) || bpp < 1u || bpp > 3u) {
        return PM_ERR_INVALID;
    }

    memset(info_out, 0, sizeof(*info_out));
    info_out->bpp = bpp;
    info_out->is_ordered_bayer = ((flags >> 3) & 0x01u) != 0;
    info_out->has_preset_palette = ((flags >> 2) & 0x01u) != 0;
    info_out->is_temporal_pframe = (algo == PM_JBIG_ALGO_PFRAME);
    if (info_out->is_temporal_pframe) {
        info_out->use_tile_skip = ((flags >> 1) & 0x01u) != 0;
    } else {
        info_out->is_circle_masked = ((flags >> 1) & 0x01u) != 0;
    }
    info_out->width = (uint16_t)wire[2] + 1u;
    info_out->height = (uint16_t)wire[3] + 1u;

    size_t pos = 4;
    if (info_out->has_preset_palette) {
        if (pos >= wire_len) return PM_ERR_TRUNCATED;
        info_out->preset_id = wire[pos++];
        resolve_preset_palette(info_out->preset_id, bpp, info_out->palette_rgb565, &info_out->palette_count);
    } else {
        if (pos >= wire_len) return PM_ERR_TRUNCATED;
        uint8_t count = wire[pos++];
        if (count < 2u || count > 8u) return PM_ERR_INVALID;
        if (pos + (size_t)count * 2u > wire_len) return PM_ERR_TRUNCATED;
        info_out->palette_count = count;
        for (uint8_t i = 0; i < count; i++) {
            info_out->palette_rgb565[i] = pm_read_be16(wire + pos);
            pos += 2;
        }
    }

    if (info_out->is_temporal_pframe) {
        if (pos >= wire_len) return PM_ERR_TRUNCATED;
        info_out->ref_raster_id = wire[pos++];
    }

    if (bitstream_offset_out) {
        *bitstream_offset_out = pos;
    }
    return PM_OK;
}

/* --- 32-bit Witten-Neal-Cleary Binary Arithmetic Decoder --- */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t byte_pos;
    uint8_t bit_mask;
    uint8_t cur_byte;
    uint64_t low;
    uint64_t high;
    uint64_t value;
} jbig_dec_t;

static inline uint32_t jbig_read_bit(jbig_dec_t *d) {
    if (d->bit_mask == 0) {
        d->cur_byte = (d->byte_pos < d->len) ? d->data[d->byte_pos++] : 0u;
        d->bit_mask = 0x80u;
    }
    uint32_t bit = (d->cur_byte & d->bit_mask) ? 1u : 0u;
    d->bit_mask >>= 1;
    return bit;
}

static void jbig_dec_init(jbig_dec_t *d, const uint8_t *data, size_t len) {
    d->data = data;
    d->len = len;
    d->byte_pos = 0;
    d->bit_mask = 0;
    d->cur_byte = 0;
    d->low = 0ULL;
    d->high = JBIG_TOP_VALUE;
    d->value = 0ULL;
    for (uint32_t i = 0; i < JBIG_CODE_BITS; i++) {
        d->value = (d->value << 1) | (uint64_t)jbig_read_bit(d);
    }
}

static inline uint8_t jbig_decode_bit(jbig_dec_t *d, uint16_t prob_one) {
    uint64_t range = d->high - d->low + 1ULL;
    uint64_t split = d->low + ((range * (uint64_t)(JBIG_PROB_SCALE - prob_one)) >> JBIG_PROB_BITS) - 1ULL;
    uint8_t bit;
    if (d->value <= split) {
        d->high = split;
        bit = 0u;
    } else {
        d->low = split + 1ULL;
        bit = 1u;
    }
    for (;;) {
        if (d->high < JBIG_HALF) {
            /* E1 */
        } else if (d->low >= JBIG_HALF) {
            /* E2 */
            d->value -= JBIG_HALF;
            d->low   -= JBIG_HALF;
            d->high  -= JBIG_HALF;
        } else if (d->low >= JBIG_FIRST_QTR && d->high < JBIG_THIRD_QTR) {
            /* E3 */
            d->value -= JBIG_FIRST_QTR;
            d->low   -= JBIG_FIRST_QTR;
            d->high  -= JBIG_FIRST_QTR;
        } else {
            break;
        }
        d->low   = (d->low << 1);
        d->high  = (d->high << 1) | 1ULL;
        d->value = (d->value << 1) | (uint64_t)jbig_read_bit(d);
    }
    return bit;
}

static inline uint16_t jbig_update_prob(uint16_t prob, uint8_t bit) {
    if (bit) {
        uint16_t next = (uint16_t)(prob + ((JBIG_PROB_SCALE - prob) >> 4));
        return (next >= JBIG_PROB_SCALE) ? (uint16_t)(JBIG_PROB_SCALE - 1u) : next;
    } else {
        uint16_t next = (uint16_t)(prob - (prob >> 4));
        return (next < 1u) ? 1u : next;
    }
}

/* --- Bit-Packed Plane Helpers --- */

static inline uint8_t plane_get_bit(const uint8_t *plane, int w, int h, int x, int y) {
    if (x < 0 || y < 0 || x >= w || y >= h) return 0u;
    uint32_t idx = (uint32_t)(y * w + x);
    return (plane[idx >> 3] >> (idx & 7u)) & 1u;
}

static inline void plane_set_bit(uint8_t *plane, int w, int x, int y, uint8_t bit) {
    if (!bit) return;
    uint32_t idx = (uint32_t)(y * w + x);
    plane[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
}

static inline void plane_write_bit(uint8_t *plane, int w, int x, int y, uint8_t bit) {
    uint32_t idx = (uint32_t)(y * w + x);
    uint8_t mask = (uint8_t)(1u << (idx & 7u));
    if (bit) {
        plane[idx >> 3] |= mask;
    } else {
        plane[idx >> 3] &= (uint8_t)(~mask);
    }
}

static uint16_t ctx_temporal_msb(
    const uint8_t *cur,
    const uint8_t *ref,
    int w,
    int h,
    int x,
    int y
) {
    uint16_t c = 0;
    c = (uint16_t)((c << 1) | plane_get_bit(cur, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(cur, w, h, x - 2, y));
    c = (uint16_t)((c << 1) | plane_get_bit(cur, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(cur, w, h, x - 1, y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(cur, w, h, x + 1, y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(cur, w, h, x,     y - 2));
    c = (uint16_t)((c << 1) | plane_get_bit(ref, w, h, x,     y));
    c = (uint16_t)((c << 1) | plane_get_bit(ref, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(ref, w, h, x + 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(ref, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(ref, w, h, x,     y + 1));
    return c;
}

static uint16_t ctx_temporal_child(
    const uint8_t *cur,
    const uint8_t *parent,
    const uint8_t *ref,
    int w,
    int h,
    int x,
    int y
) {
    uint16_t c = 0;
    c = (uint16_t)((c << 1) | plane_get_bit(cur,    w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(cur,    w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(cur,    w, h, x - 1, y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(cur,    w, h, x + 1, y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x,     y));
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(ref,    w, h, x,     y));
    c = (uint16_t)((c << 1) | plane_get_bit(ref,    w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(ref,    w, h, x + 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(ref,    w, h, x,     y - 1));
    return c;
}

static uint16_t ctx_msb(const uint8_t *plane, int w, int h, int x, int y, bool is_bayer) {
    uint16_t c = 0;
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 2, y));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 1, y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x + 1, y - 1));
    if (is_bayer) {
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 4, y));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 4));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 4, y - 4));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x + 4, y - 4));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 2));
    } else {
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 2, y - 1));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x + 2, y - 1));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 1, y - 2));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 2));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x + 1, y - 2));
    }
    return c;
}

static uint16_t ctx_child(
    const uint8_t *plane,
    const uint8_t *parent,
    int w,
    int h,
    int x,
    int y,
    bool is_bayer
) {
    uint16_t c = 0;
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 1, y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x + 1, y - 1));
    if (is_bayer) {
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 4, y));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 4));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 2, y));
    } else {
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 2, y));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x,     y - 2));
        c = (uint16_t)((c << 1) | plane_get_bit(plane, w, h, x - 2, y - 1));
    }
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x,     y));
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | plane_get_bit(parent, w, h, x + 1, y));
    return c;
}

pm_status_t pm_jbig_decode(
    const uint8_t *wire,
    size_t wire_len,
    pm_scratch_t *scratch,
    pm_jbig_info_t *info_out
) {
    if (!wire || !scratch || !info_out) return PM_ERR_INVALID;

    size_t body_off = 0;
    pm_status_t st = pm_jbig_parse_header(wire, wire_len, info_out, &body_off);
    if (st != PM_OK) return st;
    if (info_out->is_temporal_pframe) return PM_ERR_UNSUPPORTED;

    const uint8_t *body = wire + body_off;
    size_t body_len = wire_len - body_off;
    int w = (int)info_out->width;
    int h = (int)info_out->height;
    uint32_t npix = (uint32_t)w * (uint32_t)h;
    bool is_bayer = info_out->is_ordered_bayer;

    jbig_dec_t dec;
    jbig_dec_init(&dec, body, body_len);

    if (info_out->bpp == 1u) {
        /* Mode B: 1-bit Thermal up to 256x256 (plane0 = 8 KB + probs[1024] = 2 KB) */
        size_t plane_bytes = (size_t)((npix + 7u) >> 3);
        memset(scratch->jbig_1bpp.plane0, 0, plane_bytes);
        for (uint32_t i = 0; i < 1024u; i++) {
            scratch->jbig_1bpp.probs[i] = JBIG_PROB_HALF;
        }
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint16_t c = ctx_msb(scratch->jbig_1bpp.plane0, w, h, x, y, is_bayer);
                uint8_t bit = jbig_decode_bit(&dec, scratch->jbig_1bpp.probs[c]);
                plane_set_bit(scratch->jbig_1bpp.plane0, w, x, y, bit);
                scratch->jbig_1bpp.probs[c] = jbig_update_prob(scratch->jbig_1bpp.probs[c], bit);
            }
        }
        return PM_OK;
    }

    if (npix <= (uint32_t)PM_JBIG_MULTI_BIT_MAX_DIM * (uint32_t)PM_JBIG_MULTI_BIT_MAX_DIM) {
        /* Mode C: 2-bit or 3-bit Retro Film up to 128x128 (3x2 KB planes + 4 KB probs) */
        size_t plane_bytes = (size_t)((npix + 7u) >> 3);
        for (uint8_t p = 0; p < info_out->bpp; p++) {
            uint8_t *plane = scratch->jbig_multi.planes[p];
            const uint8_t *prev = (p > 0) ? scratch->jbig_multi.planes[p - 1] : NULL;
            uint32_t nctx = (prev == NULL) ? 1024u : 2048u;
            memset(plane, 0, plane_bytes);
            for (uint32_t i = 0; i < nctx; i++) {
                scratch->jbig_multi.probs[i] = JBIG_PROB_HALF;
            }
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    uint16_t c = (prev == NULL)
                        ? ctx_msb(plane, w, h, x, y, is_bayer)
                        : ctx_child(plane, prev, w, h, x, y, is_bayer);
                    uint8_t bit = jbig_decode_bit(&dec, scratch->jbig_multi.probs[c]);
                    plane_set_bit(plane, w, x, y, bit);
                    scratch->jbig_multi.probs[c] = jbig_update_prob(scratch->jbig_multi.probs[c], bit);
                }
            }
        }
        return PM_OK;
    }

    /* Mode D: Oversized (>128px) multi-bit fallback — decode Plane 0 (Gray MSB) only!
     * Uses scratch->jbig_1bpp (8 KB packed plane0 + 2 KB probs) so arbitrary affine blit still works. */
    info_out->msb_only_fallback = true;
    size_t plane_bytes = (size_t)((npix + 7u) >> 3);
    memset(scratch->jbig_1bpp.plane0, 0, plane_bytes);
    for (uint32_t i = 0; i < 1024u; i++) {
        scratch->jbig_1bpp.probs[i] = JBIG_PROB_HALF;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t c = ctx_msb(scratch->jbig_1bpp.plane0, w, h, x, y, is_bayer);
            uint8_t bit = jbig_decode_bit(&dec, scratch->jbig_1bpp.probs[c]);
            plane_set_bit(scratch->jbig_1bpp.plane0, w, x, y, bit);
            scratch->jbig_1bpp.probs[c] = jbig_update_prob(scratch->jbig_1bpp.probs[c], bit);
        }
    }
    return PM_OK;
}

pm_status_t pm_jbig_decode_pframe(
    const uint8_t *wire,
    size_t wire_len,
    const pm_scratch_t *ref_scratch,
    const pm_jbig_info_t *ref_info,
    pm_scratch_t *scratch,
    pm_jbig_info_t *info_out
) {
    if (!wire || !ref_scratch || !ref_info || !scratch || !info_out) return PM_ERR_INVALID;
    if (ref_scratch == scratch) return PM_ERR_INVALID;

    size_t body_off = 0;
    pm_status_t st = pm_jbig_parse_header(wire, wire_len, info_out, &body_off);
    if (st != PM_OK) return st;
    if (!info_out->is_temporal_pframe) return PM_ERR_INVALID;

    if (info_out->width != ref_info->width ||
        info_out->height != ref_info->height ||
        info_out->bpp != ref_info->bpp ||
        ref_info->msb_only_fallback) {
        return PM_ERR_MISMATCH;
    }

    int w = (int)info_out->width;
    int h = (int)info_out->height;
    uint32_t npix = (uint32_t)w * (uint32_t)h;
    if (npix > (uint32_t)PM_JBIG_MULTI_BIT_MAX_DIM * (uint32_t)PM_JBIG_MULTI_BIT_MAX_DIM) {
        return PM_ERR_TOO_LARGE;
    }

    const uint8_t *body = wire + body_off;
    size_t body_len = wire_len - body_off;
    jbig_dec_t dec;
    jbig_dec_init(&dec, body, body_len);

    int tiles_w = (w + 7) / 8;
    int tiles_h = (h + 7) / 8;
    uint8_t tile_active_bits[32]; /* Up to 256 8x8 tiles (128x128) */
    memset(tile_active_bits, 0, sizeof(tile_active_bits));

    if (info_out->use_tile_skip) {
        uint16_t tile_probs[4] = { JBIG_PROB_HALF, JBIG_PROB_HALF, JBIG_PROB_HALF, JBIG_PROB_HALF };
        for (int ty = 0; ty < tiles_h; ty++) {
            for (int tx = 0; tx < tiles_w; tx++) {
                int ti = ty * tiles_w + tx;
                int left = (tx > 0 && ((tile_active_bits[(ti - 1) >> 3] >> ((ti - 1) & 7)) & 1u)) ? 1 : 0;
                int top  = (ty > 0 && ((tile_active_bits[(ti - tiles_w) >> 3] >> ((ti - tiles_w) & 7)) & 1u)) ? 1 : 0;
                uint8_t tctx = (uint8_t)((left << 1) | top);
                uint8_t bit = jbig_decode_bit(&dec, tile_probs[tctx]);
                tile_probs[tctx] = jbig_update_prob(tile_probs[tctx], bit);
                if (bit) {
                    tile_active_bits[ti >> 3] |= (uint8_t)(1u << (ti & 7));
                }
            }
        }
    }

    size_t plane_bytes = (size_t)((npix + 7u) >> 3);
    for (uint8_t p = 0; p < info_out->bpp; p++) {
        /* Note: jbig_multi.planes[0] shares offset 0 with jbig_1bpp.plane0 in pm_scratch_t */
        uint8_t *plane = scratch->jbig_multi.planes[p];
        const uint8_t *parent = (p > 0) ? scratch->jbig_multi.planes[p - 1] : NULL;
        const uint8_t *ref_same = (info_out->bpp == 1u)
            ? ref_scratch->jbig_1bpp.plane0
            : ref_scratch->jbig_multi.planes[p];

        if (info_out->use_tile_skip) {
            memcpy(plane, ref_same, plane_bytes);
        } else {
            memset(plane, 0, plane_bytes);
        }

        for (uint32_t i = 0; i < 2048u; i++) {
            scratch->jbig_multi.probs[i] = JBIG_PROB_HALF;
        }
        for (int y = 0; y < h; y++) {
            int ty_row = (y >> 3) * tiles_w;
            for (int x = 0; x < w; x++) {
                if (info_out->use_tile_skip) {
                    int ti = ty_row + (x >> 3);
                    if (((tile_active_bits[ti >> 3] >> (ti & 7)) & 1u) == 0u) {
                        continue; /* Unchanged 8x8 tile retains exact ref_same pixels */
                    }
                }
                uint16_t c = (parent == NULL)
                    ? ctx_temporal_msb(plane, ref_same, w, h, x, y)
                    : ctx_temporal_child(plane, parent, ref_same, w, h, x, y);
                uint8_t bit = jbig_decode_bit(&dec, scratch->jbig_multi.probs[c]);
                plane_write_bit(plane, w, x, y, bit);
                scratch->jbig_multi.probs[c] = jbig_update_prob(scratch->jbig_multi.probs[c], bit);
            }
        }
    }
    return PM_OK;
}

uint8_t pm_jbig_get_index(
    const pm_scratch_t *scratch,
    const pm_jbig_info_t *info,
    uint16_t x,
    uint16_t y
) {
    if (!scratch || !info || x >= info->width || y >= info->height) return 0u;
    int w = (int)info->width;
    int h = (int)info->height;

    if (info->bpp == 1u) {
        return plane_get_bit(scratch->jbig_1bpp.plane0, w, h, (int)x, (int)y);
    }
    if (info->msb_only_fallback) {
        uint8_t msb = plane_get_bit(scratch->jbig_1bpp.plane0, w, h, (int)x, (int)y);
        return msb ? (uint8_t)((1u << info->bpp) - 1u) : 0u;
    }

    /* Combine Gray-coded bitplanes MSB-first and convert Gray -> binary */
    uint8_t gray = 0u;
    for (uint8_t p = 0; p < info->bpp; p++) {
        gray = (uint8_t)((gray << 1) | plane_get_bit(scratch->jbig_multi.planes[p], w, h, (int)x, (int)y));
    }
    uint8_t bin = gray;
    for (uint8_t shift = 1u; shift < info->bpp; shift <<= 1) {
        bin ^= (uint8_t)(bin >> shift);
    }
    return bin;
}

bool pm_jbig_get_eink_ink(
    const pm_scratch_t *scratch,
    const pm_jbig_info_t *info,
    uint16_t x,
    uint16_t y
) {
    static const uint8_t bayer2x2[4] = { 64u, 192u, 224u, 128u };
    uint8_t idx = pm_jbig_get_index(scratch, info, x, y);
    if (idx >= info->palette_count) {
        idx = (uint8_t)(info->palette_count > 0 ? info->palette_count - 1u : 0u);
    }
    uint8_t luma = pm_rgb565_luma(info->palette_rgb565[idx]);
    if (info->bpp == 1u || info->msb_only_fallback) {
        return luma < 128u;
    }
    uint8_t thresh = bayer2x2[((y & 1u) << 1) | (x & 1u)];
    return luma < thresh;
}
