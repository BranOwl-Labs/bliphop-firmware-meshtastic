/**
 * PictoMesh v1 Embedded Core — Shared Types, Constants, and Static RAM Layout
 *
 * Pure C99, zero dynamic memory allocation (0 B malloc), tailored for
 * Heltec MeshPocket Gen 1 (Nordic nRF52840, 256 KB SRAM, 250x122 1-bit E-Ink).
 *
 * Protocol source of truth: docs/wire_spec_v1.md & docs/features/retro_film.md
 */
#ifndef PM_TYPES_H
#define PM_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- Wire Protocol v1 Constants --- */
#define PM_MAGIC_0                  0x50u /* 'P' */
#define PM_MAGIC_1                  0x4Du /* 'M' */
#define PM_PROTOCOL_VERSION         1u

#define PM_PKT_CANVAS_DATA          0u
#define PM_PKT_NACK_REQUEST         1u
#define PM_PKT_CANCEL               2u
#define PM_PKT_REACTION             3u
#define PM_PKT_PROFILE              4u
#define PM_PKT_PROFILE_REQ          5u
#define PM_PKT_EXT_CONTROL          6u
#define PM_PKT_OVERLAY_ROOM         7u

#define PM_FLAG_DEFLATED            0x01u
#define PM_FLAG_IS_DIRECT           0x02u
#define PM_FLAG_HAS_ORIG_SENDER     0x04u

#define PM_OP_CANVAS_META           0x01u
#define PM_OP_STROKE_DELTA4         0x02u
#define PM_OP_STROKE_ABS            0x03u
#define PM_OP_TEXT                  0x04u
#define PM_OP_STAMP                 0x05u
#define PM_OP_RASTER_START          0x06u
#define PM_OP_RASTER_CHUNK          0x07u
#define PM_OP_FRAME_BREAK           0x08u
#define PM_OP_RASTER_REF            0x09u
#define PM_OP_FRAME_DELTA           0x0Au
#define PM_OP_STROKE_PACK           0x0Bu
#define PM_OP_FILL                  0x0Cu
#define PM_OP_BASE_REF              0x0Du
#define PM_OP_AUDIO_START           0x20u
#define PM_OP_AUDIO_CHUNK           0x21u
#define PM_OP_AUDIO_TRANSCRIPT      0x22u
#define PM_OP_AUDIO_FX              0x23u
#define PM_OP_BRUSH_STYLE           0x24u
#define PM_OP_PLAIN_TEXT            0x28u

#define PM_BG_PLAIN_WHITE           0u
#define PM_BG_PICTOCHAT_BLUE_GRID   1u
#define PM_BG_DARK_SLATE            2u
#define PM_BG_WARM_PAPER            3u
#define PM_BG_GAMEBOY_GREEN         4u
#define PM_BG_DOT_GRID              5u
#define PM_BG_CUSTOM                255u

#define PM_RASTER_CODEC_WEBP        0u
#define PM_RASTER_CODEC_COMPRESS_AI 1u
#define PM_RASTER_CODEC_MINI_JBIG   2u
#define PM_RASTER_CODEC_TINYLIC     3u

#define PM_DELTA4_ESCAPE_BYTE       0x88u

#define PM_HEADER_BYTES             7u
#define PM_ORIG_SENDER_BYTES        4u
#define PM_MAX_INFLATED_BODY_BYTES  2048u

/* --- nRF52840 Static Memory Caps --- */
#define PM_CANVAS_W                 122u
#define PM_CANVAS_H                 122u
#define PM_CANVAS_ROW_BYTES         16u   /* ceil(122/8) = 16 */
#define PM_CANVAS_FB_BYTES          (PM_CANVAS_H * PM_CANVAS_ROW_BYTES) /* 1,952 B */

#define PM_REASM_SLOTS              2u
#define PM_SLOT_TLV_ARENA_BYTES     1536u /* Non-raster TLVs per message slot */
#define PM_SLOT_MAX_TLV_RECORDS     128u
#define PM_RASTER_BUF_BYTES         4096u /* Shared compressed Mini-JBIG buffer */
#define PM_RASTER_CHUNK_BITMAP_BITS 256u  /* Tracks 16-byte / exact byte coverage */
#define PM_SENDER_NAME_MAX          24u
#define PM_TRANSCRIPT_MAX           96u
#define PM_MAX_STROKE_POINTS        256u

/* Mini-JBIG scratch workspace caps (shared 10.2 KB union, zero malloc) */
#define PM_JBIG_MAX_DIM             256u
#define PM_JBIG_MULTI_BIT_MAX_DIM   128u
#define PM_JBIG_PLANE_128_BYTES     2048u /* 128 * 128 / 8 */
#define PM_JBIG_PLANE_256_BYTES     8192u /* 256 * 256 / 8 */

/* --- Status / Error Codes --- */
typedef enum {
    PM_OK = 0,
    PM_ERR_IGNORED = 1,
    PM_ERR_INVALID = -1,
    PM_ERR_TRUNCATED = -2,
    PM_ERR_DEFLATE = -3,
    PM_ERR_DEFLATE_CAP = -4,
    PM_ERR_UNSUPPORTED = -5,
    PM_ERR_TOO_LARGE = -6,
    PM_ERR_MISMATCH = -7,
    PM_ERR_UNTRUSTED_RELAY = -8
} pm_status_t;

/* --- Shared Transient Scratch Union (10,240 B) ---
 * Only ONE mode is active at a time:
 *  - inflate:   during pm_parse_envelope() when deflated == 1
 *  - jbig_1bpp: during pm_jbig_decode() for 1-bit Thermal up to 256x256
 *  - jbig_multi: during pm_jbig_decode() for 2/3-bit Retro Film up to 128x128
 *  - jbig_msb:  streaming fallback for >128px 2/3-bit images (Plane 0 MSB only)
 */
typedef union {
    struct {
        uint8_t out_buf[PM_MAX_INFLATED_BODY_BYTES]; /* 2,048 B */
    } inflate;

    struct {
        uint8_t  plane0[PM_JBIG_PLANE_256_BYTES];    /* 8,192 B (up to 256x256 1bpp) */
        uint16_t probs[1024];                        /* 2,048 B -> 10,240 B total */
    } jbig_1bpp;

    struct {
        uint8_t  planes[3][PM_JBIG_PLANE_128_BYTES]; /* 6,144 B (up to 128x128 3bpp) */
        uint16_t probs[2048];                        /* 4,096 B -> 10,240 B total */
    } jbig_multi;

    struct {
        uint8_t  ring[5][32];                        /* 160 B (5-row 256px ring buffer) */
        uint8_t  out_122[PM_CANVAS_FB_BYTES];        /* 1,952 B */
        uint16_t probs[1024];                        /* 2,048 B -> 4,160 B total */
    } jbig_msb;
} pm_scratch_t;

/* --- Decoded Wire Structures --- */
typedef struct {
    uint8_t  version;
    uint8_t  pkt_type;
    bool     has_orig_sender;
    bool     is_direct;
    bool     deflated;
    uint16_t msg_id;
    uint8_t  seq;
    uint8_t  total;
    uint32_t orig_sender;
    const uint8_t *body;
    uint16_t body_len;
} pm_envelope_t;

typedef struct {
    uint16_t width;      /* 64..256 (default 256) */
    uint16_t height;     /* 64..256 (default 256) */
    uint8_t  bg_style;
    bool     has_bg_color;
    uint16_t bg_color565;
    bool     has_sender_name;
    char     sender_name[PM_SENDER_NAME_MAX + 1];
    bool     has_profile_ver;
    uint8_t  profile_ver;
    bool     has_created_at;
    uint32_t created_at_sec;
    bool     has_canvas_style;
    uint8_t  canvas_style_code; /* 0..31 */
    uint8_t  overlay_mode_code; /* 0..3 */
    bool     overlay_outline;
    bool     is_sensitive;      /* CANVAS_META metaFlags bit 5 (0x20) */
} pm_canvas_meta_t;

typedef struct {
    uint8_t  raster_id;
    uint8_t  codec;
    int16_t  center_x_fp4; /* signed 12.4 fixed-point (val / 16.0) */
    int16_t  center_y_fp4; /* signed 12.4 fixed-point (val / 16.0) */
    uint16_t scale_fp8;    /* unsigned 8.8 fixed-point (val / 256.0) */
    uint16_t scale_y_fp8;  /* 0 when uniform (hasScaleY == 0) */
    uint8_t  rot256;
    bool     flip_h;
    bool     flip_v;
    uint8_t  compact_level;/* rasterFlags[3..2] (0..3) */
    uint16_t total_bytes;
} pm_raster_header_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t  bpp;               /* 1..3 */
    bool     is_ordered_bayer;
    bool     has_preset_palette;
    bool     is_circle_masked;  /* algo == 2 (I-frame) flags[1] */
    bool     is_temporal_pframe;/* algo == 3 (Temporal P-frame) */
    bool     use_tile_skip;     /* algo == 3 (P-frame) flags[1] */
    uint8_t  ref_raster_id;     /* algo == 3 reference rasterId */
    uint8_t  preset_id;
    uint8_t  palette_count;     /* 2..8 */
    uint16_t palette_rgb565[8]; /* RGB565 entries */
    bool     msb_only_fallback; /* true if >128px multi-bit fell back to Plane 0 */
} pm_jbig_info_t;

/* Inline Big-Endian helpers */
static inline uint16_t pm_read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline int16_t pm_read_be16s(const uint8_t *p) {
    return (int16_t)pm_read_be16(p);
}

static inline uint32_t pm_read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

/* Perceived luminance (0..255) from RGB565 */
static inline uint8_t pm_rgb565_luma(uint16_t c) {
    uint32_t r5 = (c >> 11) & 0x1Fu;
    uint32_t g6 = (c >> 5)  & 0x3Fu;
    uint32_t b5 =  c        & 0x1Fu;
    uint32_t r  = (r5 << 3) | (r5 >> 2);
    uint32_t g  = (g6 << 2) | (g6 >> 4);
    uint32_t b  = (b5 << 3) | (b5 >> 2);
    return (uint8_t)((77u * r + 150u * g + 29u * b) >> 8);
}

#ifdef __cplusplus
}
#endif

#endif /* PM_TYPES_H */
