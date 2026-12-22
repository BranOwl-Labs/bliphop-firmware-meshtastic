/**
 * BlipHop v1 Bit-Packed Mini-JBIG (codec = 2) Spatial Encoder & 2D Retro Film Ditherers
 *
 * Pure C99, zero malloc, zero static RAM. Bit-exact match with pm_jbig.c and MiniJbigCodec.kt.
 */
#include "pm_jbig_enc.h"
#include "pm_jbig.h"

#include <string.h>

#define JBIG_PROB_BITS   12u
#define JBIG_PROB_SCALE  4096u
#define JBIG_PROB_HALF   2048u

#define JBIG_TOP_VALUE   0xFFFFFFFFULL
#define JBIG_HALF        0x80000000ULL
#define JBIG_FIRST_QTR   0x40000000ULL
#define JBIG_THIRD_QTR   0xC0000000ULL

const char *pm_film_name(pm_film_style_t style)
{
    switch (style) {
        case PM_FILM_THERMAL:    return "Thermal";
        case PM_FILM_POCKET_LCD: return "Pocket LCD";
        case PM_FILM_AMBER_CRT:  return "Amber CRT";
        case PM_FILM_CYANOTYPE:  return "Cyanotype";
        case PM_FILM_SUNSET:     return "Sunset";
        case PM_FILM_WOODBLOCK:  return "Woodblock";
        default:                 return "Thermal";
    }
}

uint8_t pm_film_preset_id(pm_film_style_t style)
{
    switch (style) {
        case PM_FILM_THERMAL:    return 0u;
        case PM_FILM_POCKET_LCD: return 1u;
        case PM_FILM_AMBER_CRT:  return 5u;
        case PM_FILM_CYANOTYPE:  return 8u;
        case PM_FILM_SUNSET:     return 2u;
        case PM_FILM_WOODBLOCK:  return 3u;
        default:                 return 0u;
    }
}

uint8_t pm_film_bpp(pm_film_style_t style)
{
    switch (style) {
        case PM_FILM_THERMAL:
        case PM_FILM_AMBER_CRT:
            return 1u;
        default:
            return 2u;
    }
}

bool pm_film_is_bayer(pm_film_style_t style)
{
    return pm_film_bpp(style) > 1u;
}

static const uint8_t k_bayer4x4[4][4] = {
    {  0u,  8u,  2u, 10u },
    { 12u,  4u, 14u,  6u },
    {  3u, 11u,  1u,  9u },
    { 15u,  7u, 13u,  5u }
};

void pm_retro_film_dither_rgb565(
    const uint16_t *src_rgb565,
    uint16_t src_w,
    uint16_t src_h,
    pm_film_style_t style,
    uint16_t out_w,
    uint16_t out_h,
    uint8_t *indices_out
)
{
    if (!src_rgb565 || !indices_out || src_w == 0u || src_h == 0u || out_w == 0u || out_h == 0u) return;
    if (out_w > 256u) out_w = 256u;
    if (out_h > 256u) out_h = 256u;

    uint32_t crop_w = src_w;
    uint32_t crop_h = src_h;
    if ((uint32_t)src_w * out_h > (uint32_t)src_h * out_w) {
        crop_w = ((uint32_t)src_h * out_w) / out_h;
    } else {
        crop_h = ((uint32_t)src_w * out_h) / out_w;
    }
    if (crop_w < 1u) crop_w = 1u;
    if (crop_h < 1u) crop_h = 1u;
    uint32_t crop_x0 = (src_w - crop_w) / 2u;
    uint32_t crop_y0 = (src_h - crop_h) / 2u;

    uint8_t bpp = pm_film_bpp(style);
    if (bpp == 1u) {
        /* Exact 1-bit Atkinson error diffusion using a 3-row rolling buffer (1,536 B stack, 0 B static) */
        int16_t err_rows[3][256];
        memset(err_rows, 0, sizeof(err_rows));
        for (uint16_t y = 0u; y < out_h; y++) {
            uint32_t sy = crop_y0 + ((uint32_t)y * crop_h) / out_h;
            uint8_t r0 = (uint8_t)(y % 3u);
            uint8_t r1 = (uint8_t)((y + 1u) % 3u);
            uint8_t r2 = (uint8_t)((y + 2u) % 3u);
            for (uint16_t x = 0u; x < out_w; x++) {
                uint32_t sx = crop_x0 + ((uint32_t)x * crop_w) / out_w;
                int16_t old_v = (int16_t)((int16_t)pm_rgb565_luma(src_rgb565[sy * src_w + sx]) + err_rows[r0][x]);
                uint8_t bit = (old_v >= 128) ? 1u : 0u;
                indices_out[(uint32_t)y * out_w + x] = bit;
                int16_t q = (int16_t)((old_v - (bit ? 255 : 0)) / 8);
                if (x + 1u < out_w) err_rows[r0][x + 1u] = (int16_t)(err_rows[r0][x + 1u] + q);
                if (x + 2u < out_w) err_rows[r0][x + 2u] = (int16_t)(err_rows[r0][x + 2u] + q);
                if (x > 0u)         err_rows[r1][x - 1u] = (int16_t)(err_rows[r1][x - 1u] + q);
                err_rows[r1][x] = (int16_t)(err_rows[r1][x] + q);
                if (x + 1u < out_w) err_rows[r1][x + 1u] = (int16_t)(err_rows[r1][x + 1u] + q);
                err_rows[r2][x] = (int16_t)(err_rows[r2][x] + q);
            }
            memset(err_rows[r0], 0, (size_t)out_w * sizeof(int16_t));
        }
    } else {
        for (uint16_t y = 0u; y < out_h; y++) {
            uint32_t sy = crop_y0 + ((uint32_t)y * crop_h) / out_h;
            for (uint16_t x = 0u; x < out_w; x++) {
                uint32_t sx = crop_x0 + ((uint32_t)x * crop_w) / out_w;
                int32_t lum = (int32_t)pm_rgb565_luma(src_rgb565[sy * src_w + sx]);
                int32_t b = ((int32_t)k_bayer4x4[y & 3u][x & 3u] - 7) * 4;
                int32_t adj = lum + b;
                if (adj < 0) adj = 0;
                if (adj > 255) adj = 255;
                uint8_t idx = (uint8_t)((adj * 3 + 127) / 255);
                if (idx > 3u) idx = 3u;
                indices_out[(uint32_t)y * out_w + x] = idx;
            }
        }
    }
}

/* --- 32-bit Witten-Neal-Cleary Binary Arithmetic Encoder --- */

typedef struct {
    uint8_t *out;
    size_t   cap;
    size_t   len;
    bool     overflow;
    uint64_t low;
    uint64_t high;
    uint32_t pending;
    uint8_t  bit_buf;
    uint8_t  bit_cnt;
} jbig_enc_t;

static void enc_init(jbig_enc_t *e, uint8_t *out, size_t cap)
{
    e->out = out;
    e->cap = cap;
    e->len = 0u;
    e->overflow = false;
    e->low = 0ULL;
    e->high = JBIG_TOP_VALUE;
    e->pending = 0u;
    e->bit_buf = 0u;
    e->bit_cnt = 0u;
}

static inline void enc_write_bit(jbig_enc_t *e, uint8_t bit)
{
    e->bit_buf = (uint8_t)((e->bit_buf << 1) | (bit & 1u));
    e->bit_cnt++;
    if (e->bit_cnt == 8u) {
        if (e->len < e->cap) {
            e->out[e->len++] = e->bit_buf;
        } else {
            e->overflow = true;
        }
        e->bit_buf = 0u;
        e->bit_cnt = 0u;
    }
}

static inline void enc_emit_plus_pending(jbig_enc_t *e, uint8_t bit)
{
    enc_write_bit(e, bit);
    uint8_t inv = (uint8_t)(bit ^ 1u);
    while (e->pending > 0u) {
        enc_write_bit(e, inv);
        e->pending--;
    }
}

static inline void enc_bit(jbig_enc_t *e, uint8_t bit, uint16_t prob_one)
{
    uint64_t range = e->high - e->low + 1ULL;
    uint64_t split = e->low + ((range * (uint64_t)(JBIG_PROB_SCALE - prob_one)) >> JBIG_PROB_BITS) - 1ULL;
    if (bit == 0u) {
        e->high = split;
    } else {
        e->low = split + 1ULL;
    }
    for (;;) {
        if (e->high < JBIG_HALF) {
            enc_emit_plus_pending(e, 0u);
        } else if (e->low >= JBIG_HALF) {
            enc_emit_plus_pending(e, 1u);
            e->low  -= JBIG_HALF;
            e->high -= JBIG_HALF;
        } else if (e->low >= JBIG_FIRST_QTR && e->high < JBIG_THIRD_QTR) {
            e->pending++;
            e->low  -= JBIG_FIRST_QTR;
            e->high -= JBIG_FIRST_QTR;
        } else {
            break;
        }
        e->low  = (e->low << 1);
        e->high = (e->high << 1) | 1ULL;
    }
}

static void enc_finish(jbig_enc_t *e)
{
    e->pending++;
    if (e->low < JBIG_FIRST_QTR) {
        enc_emit_plus_pending(e, 0u);
    } else {
        enc_emit_plus_pending(e, 1u);
    }
    if (e->bit_cnt > 0u) {
        uint8_t tail = (uint8_t)(e->bit_buf << (8u - e->bit_cnt));
        if (e->len < e->cap) {
            e->out[e->len++] = tail;
        } else {
            e->overflow = true;
        }
    }
}

static inline uint16_t enc_update_prob(uint16_t prob, uint8_t bit)
{
    if (bit) {
        uint16_t next = (uint16_t)(prob + ((JBIG_PROB_SCALE - prob) >> 4));
        return (next >= JBIG_PROB_SCALE) ? (uint16_t)(JBIG_PROB_SCALE - 1u) : next;
    } else {
        uint16_t next = (uint16_t)(prob - (prob >> 4));
        return (next < 1u) ? 1u : next;
    }
}

static inline uint8_t pbit_get(const uint8_t *plane, int w, int h, int x, int y)
{
    if (x < 0 || y < 0 || x >= w || y >= h) return 0u;
    uint32_t idx = (uint32_t)(y * w + x);
    return (uint8_t)((plane[idx >> 3] >> (idx & 7u)) & 1u);
}

static inline void pbit_set(uint8_t *plane, uint32_t idx, uint8_t bit)
{
    if (bit) plane[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
}

static uint16_t enc_ctx_msb(const uint8_t *plane, int w, int h, int x, int y, bool is_bayer)
{
    uint16_t c = 0u;
    c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 2, y));
    c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 1, y - 1));
    c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x + 1, y - 1));
    if (is_bayer) {
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 4, y));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x,     y - 4));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 4, y - 4));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x + 4, y - 4));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x,     y - 2));
    } else {
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 2, y - 1));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x + 2, y - 1));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x - 1, y - 2));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x,     y - 2));
        c = (uint16_t)((c << 1) | pbit_get(plane, w, h, x + 1, y - 2));
    }
    return c;
}

static uint16_t enc_ctx_child(
    const uint8_t *plane,
    const uint8_t *parent,
    int w,
    int h,
    int x,
    int y,
    bool is_bayer
)
{
    uint16_t c = 0u;
    c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x - 1, y));
    c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x - 1, y - 1));
    c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x + 1, y - 1));
    if (is_bayer) {
        c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x - 4, y));
        c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x,     y - 4));
        c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x - 2, y));
    } else {
        c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x - 2, y));
        c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x,     y - 2));
        c = (uint16_t)((c << 1) | pbit_get(plane,  w, h, x - 2, y - 1));
    }
    c = (uint16_t)((c << 1) | pbit_get(parent, w, h, x,     y));
    c = (uint16_t)((c << 1) | pbit_get(parent, w, h, x - 1, y));
    c = (uint16_t)((c << 1) | pbit_get(parent, w, h, x,     y - 1));
    c = (uint16_t)((c << 1) | pbit_get(parent, w, h, x + 1, y));
    return c;
}

size_t pm_jbig_encode_preset(
    const uint8_t *indices,
    uint16_t width,
    uint16_t height,
    uint8_t bpp,
    bool is_ordered_bayer,
    uint8_t preset_id,
    pm_jbig_enc_scratch_t *scratch,
    uint8_t *out_wire,
    size_t out_cap
)
{
    if (!indices || !scratch || !out_wire || width < 1u || width > 256u || height < 1u || height > 256u) return 0u;
    if (bpp < 1u || bpp > 3u || out_cap < 8u) return 0u;

    uint32_t npix = (uint32_t)width * (uint32_t)height;
    size_t plane_bytes = (size_t)((npix + 7u) >> 3);
    for (uint8_t p = 0u; p < bpp; p++) {
        memset(scratch->planes[p], 0, plane_bytes);
    }

    for (uint32_t i = 0u; i < npix; i++) {
        uint8_t v = indices[i];
        uint8_t gray = (uint8_t)(v ^ (v >> 1));
        for (uint8_t p = 0u; p < bpp; p++) {
            uint8_t shift = (uint8_t)((bpp - 1u) - p);
            pbit_set(scratch->planes[p], i, (uint8_t)((gray >> shift) & 1u));
        }
    }

    out_wire[0] = PM_JBIG_MAGIC;
    out_wire[1] = (uint8_t)(
        ((PM_JBIG_ALGO & 0x03u) << 6) |
        (((bpp - 1u) & 0x03u) << 4) |
        ((is_ordered_bayer ? 1u : 0u) << 3) |
        (1u << 2) /* hasPresetPalette = 1 */
    );
    out_wire[2] = (uint8_t)(width - 1u);
    out_wire[3] = (uint8_t)(height - 1u);
    out_wire[4] = preset_id;

    jbig_enc_t enc;
    enc_init(&enc, out_wire + 5u, out_cap - 5u);

    int w = (int)width;
    int h = (int)height;
    for (uint8_t p = 0u; p < bpp; p++) {
        uint16_t num_ctx = (p == 0u) ? 1024u : 2048u;
        for (uint16_t i = 0u; i < num_ctx; i++) scratch->probs[i] = JBIG_PROB_HALF;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint16_t ctx = (p == 0u)
                    ? enc_ctx_msb(scratch->planes[0], w, h, x, y, is_ordered_bayer)
                    : enc_ctx_child(scratch->planes[p], scratch->planes[p - 1u], w, h, x, y, is_ordered_bayer);
                uint8_t bit = pbit_get(scratch->planes[p], w, h, x, y);
                enc_bit(&enc, bit, scratch->probs[ctx]);
                scratch->probs[ctx] = enc_update_prob(scratch->probs[ctx], bit);
            }
        }
    }
    enc_finish(&enc);
    if (enc.overflow) return 0u;
    return 5u + enc.len;
}
