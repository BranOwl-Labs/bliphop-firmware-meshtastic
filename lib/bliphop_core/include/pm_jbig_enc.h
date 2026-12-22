/**
 * BlipHop v1 Bit-Packed Mini-JBIG (codec = 2) Spatial Encoder & 2D Retro Film Ditherers
 *
 * Pure C99, zero malloc, zero static RAM (caller-supplied pm_jbig_enc_scratch_t).
 * Bit-exact encoder companion to pm_jbig.c and Android MiniJbigCodec.kt.
 * Shared across Meshtastic firmware, Nintendo 3DS, and Linux handheld (RG34XX) targets.
 */
#ifndef PM_JBIG_ENC_H
#define PM_JBIG_ENC_H

#include "pm_types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PM_FILM_THERMAL    = 0, /* 1-bit Atkinson B&W (preset 0) */
    PM_FILM_POCKET_LCD = 1, /* 2-bit 4-shade Pocket LCD Bayer (preset 1) */
    PM_FILM_AMBER_CRT  = 2, /* 1-bit Amber CRT Atkinson (preset 5) */
    PM_FILM_CYANOTYPE  = 3, /* 2-bit Cyanotype Bayer (preset 8) */
    PM_FILM_SUNSET     = 4, /* 2-bit Sunset Bayer (preset 2) */
    PM_FILM_WOODBLOCK  = 5, /* 2-bit Woodblock Bayer (preset 3) */
    PM_FILM_COUNT      = 6
} pm_film_style_t;

/** Caller-owned encoder workspace (~28.7 KB, zero malloc, zero static RAM). */
typedef struct {
    uint8_t  planes[3][PM_JBIG_PLANE_256_BYTES]; /* 24,576 B (up to 256x256 @ 3bpp) */
    uint16_t probs[2048];                        /*  4,096 B */
} pm_jbig_enc_scratch_t;

const char *pm_film_name(pm_film_style_t style);
uint8_t     pm_film_preset_id(pm_film_style_t style);
uint8_t     pm_film_bpp(pm_film_style_t style);
bool        pm_film_is_bayer(pm_film_style_t style);

/**
 * Applies a 2D Retro Film filter to an RGB565 source image [src_w x src_h],
 * center-cropping and scaling to [out_w x out_h] (<= 256x256) and writing palette
 * indices (0..(1<<bpp)-1) into [indices_out]. Uses only ~1.5 KB stack (rolling 3-row Atkinson).
 */
void pm_retro_film_dither_rgb565(
    const uint16_t *src_rgb565,
    uint16_t src_w,
    uint16_t src_h,
    pm_film_style_t style,
    uint16_t out_w,
    uint16_t out_h,
    uint8_t *indices_out
);

/**
 * Bit-exact Mini-JBIG (codec = 2, algo = 2 Spatial I-Frame) encoder.
 * Encodes [indices] (length width*height, values 0..(1<<bpp)-1) with a preset palette ID
 * using caller-provided [scratch]. Returns encoded byte length, or 0 on error / overflow.
 */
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
);

#ifdef __cplusplus
}
#endif

#endif /* PM_JBIG_ENC_H */
