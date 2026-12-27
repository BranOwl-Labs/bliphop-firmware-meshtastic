/**
 * PictoMesh v1 Binary Wire Parser (Envelope + TLV Element Decoders)
 *
 * Pure C99, zero malloc, bit-exact match with PictoWire.kt / docs/wire_spec_v1.md.
 */
#ifndef PM_WIRE_H
#define PM_WIRE_H

#include "pm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fast 7-byte magic check ("PM" = 0x50 0x4D). */
bool pm_is_picto_packet(const uint8_t *bytes, size_t len);

/**
 * Parses and strictly validates the 7-byte (+ optional 4-byte origSender) envelope.
 * If deflated == 1 (CANVAS_DATA only), inflates body into scratch->inflate.out_buf
 * enforcing MAX_INFLATED_BODY_BYTES = 2048.
 *
 * NOTE: env->body points either into [bytes] (when uncompressed) or into
 * [scratch->inflate.out_buf] (when deflated). Consume/copy before reusing scratch!
 */
pm_status_t pm_parse_envelope(
    const uint8_t *bytes,
    size_t len,
    pm_scratch_t *scratch,
    pm_envelope_t *env_out
);

/* --- TLV Cursor --- */
typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
} pm_tlv_cursor_t;

typedef struct {
    uint8_t opcode;
    uint8_t len;
    const uint8_t *data;
} pm_tlv_t;

void pm_tlv_init(pm_tlv_cursor_t *cur, const uint8_t *body, size_t body_len);

/**
 * Reads the next TLV record.
 * Returns true if a valid record was returned, false at EOF or truncated tail.
 */
bool pm_tlv_next(pm_tlv_cursor_t *cur, pm_tlv_t *tlv_out);

/* --- Individual TLV Payload Decoders --- */

/** Initializes a CanvasMeta to protocol defaults (256x256, PLAIN_WHITE). */
void pm_canvas_meta_defaults(pm_canvas_meta_t *meta);

/** Decodes 0x01 CANVAS_META. */
pm_status_t pm_decode_canvas_meta(const uint8_t *data, size_t len, pm_canvas_meta_t *out);

/** Decodes 0x02 STROKE_DELTA4 or 0x03 STROKE_ABS into caller-provided point arrays. */
typedef struct {
    bool     has_color;
    uint16_t color565;
    bool     is_eraser;
    bool     smooth;
    uint8_t  brush_size; /* 1..16 */
    uint16_t point_count;
} pm_stroke_header_t;

pm_status_t pm_decode_stroke(
    uint8_t opcode,
    const uint8_t *data,
    size_t len,
    pm_stroke_header_t *hdr_out,
    uint8_t *xs_out,
    uint8_t *ys_out,
    uint16_t max_points
);

/** Decodes 0x04 TEXT (sanitizes C0/C1 & Bidi characters matching PictoWire.sanitizeDisplayText). */
typedef struct {
    bool     has_color;
    uint16_t color565;
    bool     has_rotation;
    uint8_t  rot256;
    uint8_t  font_style; /* 0..15 */
    uint8_t  font_size;  /* 0..15 */
    uint8_t  x;
    uint8_t  y;
    uint16_t text_len;
    char     text[256];
} pm_text_t;

pm_status_t pm_decode_text(const uint8_t *data, size_t len, pm_text_t *out);

/** Decodes 0x05 STAMP. */
typedef struct {
    uint16_t stamp_id;
    uint8_t  x;
    uint8_t  y;
    uint16_t scale_fp8; /* unsigned 8.8 fixed-point; 256 = 1.0x */
    bool     has_tint;
    uint16_t tint565;
    bool     has_rotation;
    uint8_t  rot256;
} pm_stamp_t;

pm_status_t pm_decode_stamp(const uint8_t *data, size_t len, pm_stamp_t *out);

/** Decodes 0x06 RASTER_START. init_bytes_out points into [data]. */
pm_status_t pm_decode_raster_start(
    const uint8_t *data,
    size_t len,
    pm_raster_header_t *hdr_out,
    const uint8_t **init_bytes_out,
    uint16_t *init_len_out
);

/** Decodes 0x07 RASTER_CHUNK. chunk_bytes_out points into [data]. */
pm_status_t pm_decode_raster_chunk(
    const uint8_t *data,
    size_t len,
    uint8_t *raster_id_out,
    uint16_t *byte_offset_out,
    const uint8_t **chunk_bytes_out,
    uint16_t *chunk_len_out
);

/** Decodes 0x08 FRAME_BREAK. */
pm_status_t pm_decode_frame_break(
    const uint8_t *data,
    size_t len,
    uint8_t *frame_index_out,
    bool *inherit_prev_out,
    uint16_t *delay_ms_out
);

/** Decodes 0x09 RASTER_REF (same transform fields as RASTER_START without codec/totalBytes). */
pm_status_t pm_decode_raster_ref(
    const uint8_t *data,
    size_t len,
    pm_raster_header_t *hdr_out
);

/** Decodes 0x20 AUDIO_START (header metadata only, for placeholder display). */
pm_status_t pm_decode_audio_start(
    const uint8_t *data,
    size_t len,
    uint8_t *audio_id_out,
    uint16_t *duration_ms_out
);

/** Decodes 0x22 AUDIO_TRANSCRIPT (sanitized UTF-8 string). */
pm_status_t pm_decode_audio_transcript(
    const uint8_t *data,
    size_t len,
    uint8_t *audio_id_out,
    char *text_out,
    size_t text_cap
);

/** Decodes 0x24 BRUSH_STYLE. */
pm_status_t pm_decode_brush_style(const uint8_t *data, size_t len, uint8_t *style_out);

/** Decodes 0x28 OP_PLAIN_TEXT (sanitized UTF-8 text + optional profileVer/createdAt/replyTarget). */
typedef struct {
    bool     has_profile_ver;
    uint8_t  profile_ver;
    bool     has_created_at;
    uint32_t created_at_sec;
    bool     has_reply_target;
    uint16_t reply_target_id;
    uint16_t text_len;
    char     text[256];
} pm_plain_text_t;

pm_status_t pm_decode_plain_text(const uint8_t *data, size_t len, pm_plain_text_t *out);

/** Sanitizes UTF-8 text (strips C0/C1 controls & Unicode Bidi isolates/overrides). */
size_t pm_sanitize_text(
    const uint8_t *src,
    size_t src_len,
    char *dst,
    size_t dst_cap,
    bool allow_newlines
);

#ifdef __cplusplus
}
#endif

#endif /* PM_WIRE_H */
