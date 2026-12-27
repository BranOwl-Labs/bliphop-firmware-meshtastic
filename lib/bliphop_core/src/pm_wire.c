/**
 * PictoMesh v1 Binary Wire Parser Implementation
 */
#include "pm_wire.h"
#include "pm_inflate.h"
#include <string.h>

static uint16_t clamp_scale_fp8(uint16_t raw) {
    /* MIN_ELEMENT_SCALE = 0.05 (~13/256), MAX_ELEMENT_SCALE = 8.0 (2048/256) */
    if (raw < 13u) return 13u;
    if (raw > 2048u) return 2048u;
    return raw;
}

bool pm_is_picto_packet(const uint8_t *bytes, size_t len) {
    return bytes != NULL && len >= PM_HEADER_BYTES &&
           bytes[0] == PM_MAGIC_0 && bytes[1] == PM_MAGIC_1;
}

size_t pm_sanitize_text(
    const uint8_t *src,
    size_t src_len,
    char *dst,
    size_t dst_cap,
    bool allow_newlines
) {
    if (!dst || dst_cap == 0) return 0;
    size_t out = 0;
    size_t i = 0;
    while (i < src_len && out + 1 < dst_cap) {
        uint8_t b0 = src[i];
        /* ASCII fast path */
        if (b0 < 0x80u) {
            if (b0 == '\n' && allow_newlines) {
                dst[out++] = '\n';
            } else if (b0 >= 0x20u && b0 != 0x7Fu) {
                dst[out++] = (char)b0;
            }
            i++;
            continue;
        }
        /* Check UTF-8 multi-byte C1 controls (U+0080..U+009F -> 0xC2 0x80..0x9F) */
        if ((b0 == 0xC2u) && (i + 1 < src_len) && (src[i + 1] >= 0x80u && src[i + 1] <= 0x9Fu)) {
            i += 2;
            continue;
        }
        /* Check Arabic Letter Mark U+061C (0xD8 0x9C) */
        if ((b0 == 0xD8u) && (i + 1 < src_len) && (src[i + 1] == 0x9Cu)) {
            i += 2;
            continue;
        }
        /* Check Bidi format chars U+200E..U+200F, U+202A..U+202E, U+2066..U+2069 (3-byte UTF-8: 0xE2 0x80/81 ...) */
        if ((b0 == 0xE2u) && (i + 2 < src_len)) {
            uint8_t b1 = src[i + 1];
            uint8_t b2 = src[i + 2];
            bool is_bidi =
                (b1 == 0x80u && (b2 == 0x8Eu || b2 == 0x8Fu || (b2 >= 0xAAu && b2 <= 0xAEu))) ||
                (b1 == 0x81u && (b2 >= 0xA6u && b2 <= 0xA9u));
            if (is_bidi) {
                i += 3;
                continue;
            }
        }
        /* Pass through valid UTF-8 sequence if it fits, else stop cleanly */
        size_t seq_len = 1;
        if ((b0 & 0xE0u) == 0xC0u) seq_len = 2;
        else if ((b0 & 0xF0u) == 0xE0u) seq_len = 3;
        else if ((b0 & 0xF8u) == 0xF0u) seq_len = 4;
        if (i + seq_len > src_len) {
            break;
        }
        if (out + seq_len >= dst_cap) {
            break;
        }
        for (size_t k = 0; k < seq_len; k++) {
            dst[out++] = (char)src[i + k];
        }
        i += seq_len;
    }
    dst[out] = '\0';
    return out;
}

pm_status_t pm_parse_envelope(
    const uint8_t *bytes,
    size_t len,
    pm_scratch_t *scratch,
    pm_envelope_t *env_out
) {
    if (!env_out) return PM_ERR_INVALID;
    if (!pm_is_picto_packet(bytes, len)) return PM_ERR_IGNORED;

    uint8_t b2 = bytes[2];
    uint8_t version = (uint8_t)((b2 >> 6) & 0x03u);
    uint8_t pkt_type = (uint8_t)((b2 >> 3) & 0x07u);
    bool has_orig = (b2 & PM_FLAG_HAS_ORIG_SENDER) != 0;
    bool is_direct = (b2 & PM_FLAG_IS_DIRECT) != 0;
    bool deflated = (b2 & PM_FLAG_DEFLATED) != 0;

    if (version != PM_PROTOCOL_VERSION) return PM_ERR_INVALID;
    if (deflated && pkt_type != PM_PKT_CANVAS_DATA) return PM_ERR_INVALID;
    if (has_orig && pkt_type != PM_PKT_CANVAS_DATA) return PM_ERR_INVALID;

    uint16_t msg_id = pm_read_be16(bytes + 3);
    uint8_t seq = bytes[5];
    uint8_t total = bytes[6];
    if (msg_id == 0 || total == 0 || seq >= total) return PM_ERR_INVALID;

    size_t offset = PM_HEADER_BYTES;
    uint32_t orig_sender = 0;
    if (has_orig) {
        if (len < offset + PM_ORIG_SENDER_BYTES) return PM_ERR_TRUNCATED;
        orig_sender = pm_read_be32(bytes + offset);
        if (orig_sender == 0) return PM_ERR_INVALID;
        offset += PM_ORIG_SENDER_BYTES;
    }

    const uint8_t *raw_body = bytes + offset;
    size_t raw_len = len - offset;

    memset(env_out, 0, sizeof(*env_out));
    env_out->version = version;
    env_out->pkt_type = pkt_type;
    env_out->has_orig_sender = has_orig;
    env_out->is_direct = is_direct;
    env_out->deflated = deflated;
    env_out->msg_id = msg_id;
    env_out->seq = seq;
    env_out->total = total;
    env_out->orig_sender = orig_sender;

    if (deflated) {
        if (!scratch) return PM_ERR_INVALID;
        size_t inflated_len = 0;
        pm_status_t st = pm_inflate_raw(
            raw_body, raw_len,
            scratch->inflate.out_buf, PM_MAX_INFLATED_BODY_BYTES,
            &inflated_len
        );
        if (st != PM_OK) return st;
        env_out->body = scratch->inflate.out_buf;
        env_out->body_len = (uint16_t)inflated_len;
    } else {
        if (raw_len > PM_MAX_INFLATED_BODY_BYTES) return PM_ERR_TOO_LARGE;
        env_out->body = raw_body;
        env_out->body_len = (uint16_t)raw_len;
    }

    return PM_OK;
}

void pm_tlv_init(pm_tlv_cursor_t *cur, const uint8_t *body, size_t body_len) {
    cur->buf = body;
    cur->len = body_len;
    cur->pos = 0;
}

bool pm_tlv_next(pm_tlv_cursor_t *cur, pm_tlv_t *tlv_out) {
    if (!cur || !tlv_out || cur->pos + 2 > cur->len) {
        return false;
    }
    uint8_t op = cur->buf[cur->pos];
    uint8_t dlen = cur->buf[cur->pos + 1];
    if (cur->pos + 2u + (size_t)dlen > cur->len) {
        cur->pos = cur->len; /* Truncated trailing TLV */
        return false;
    }
    tlv_out->opcode = op;
    tlv_out->len = dlen;
    tlv_out->data = cur->buf + cur->pos + 2u;
    cur->pos += 2u + (size_t)dlen;
    return true;
}

void pm_canvas_meta_defaults(pm_canvas_meta_t *meta) {
    memset(meta, 0, sizeof(*meta));
    meta->width = 256u;
    meta->height = 256u;
    meta->bg_style = PM_BG_PLAIN_WHITE;
    meta->overlay_outline = true;
}

pm_status_t pm_decode_canvas_meta(const uint8_t *data, size_t len, pm_canvas_meta_t *out) {
    if (!data || !out || len < 2) return PM_ERR_TRUNCATED;
    pm_canvas_meta_defaults(out);

    uint8_t bg_code = data[0];
    uint8_t flags = data[1];
    size_t pos = 2;

    if (bg_code <= PM_BG_DOT_GRID || bg_code == PM_BG_CUSTOM) {
        out->bg_style = bg_code;
    } else {
        out->bg_style = PM_BG_PLAIN_WHITE;
    }

    if ((flags & 0x01u) != 0) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        uint16_t w = (uint16_t)data[pos++] + 1u;
        uint16_t h = (uint16_t)data[pos++] + 1u;
        if (w < 64u || w > 256u || h < 64u || h > 256u) return PM_ERR_INVALID;
        /* Aspect ratio 0.5 .. 2.0 => w*2 >= h && w <= h*2 */
        if ((uint32_t)w * 2u < (uint32_t)h || (uint32_t)w > (uint32_t)h * 2u) {
            return PM_ERR_INVALID;
        }
        out->width = w;
        out->height = h;
    }

    if (bg_code == PM_BG_CUSTOM) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        out->has_bg_color = true;
        out->bg_color565 = pm_read_be16(data + pos);
        pos += 2;
    }

    if ((flags & 0x02u) != 0) {
        if (pos >= len) return PM_ERR_TRUNCATED;
        uint8_t slen = data[pos++];
        if (slen == 0 || slen > PM_SENDER_NAME_MAX || pos + slen > len) {
            return PM_ERR_INVALID;
        }
        size_t n = pm_sanitize_text(data + pos, slen, out->sender_name, sizeof(out->sender_name), false);
        out->has_sender_name = (n > 0);
        pos += slen;
    }

    if ((flags & 0x04u) != 0) {
        if (pos >= len) return PM_ERR_TRUNCATED;
        uint8_t pv = data[pos++];
        if (pv != 0) {
            out->has_profile_ver = true;
            out->profile_ver = pv;
        }
    }

    if ((flags & 0x08u) != 0) {
        if (pos + 4 > len) return PM_ERR_TRUNCATED;
        uint32_t sec = pm_read_be32(data + pos);
        if (sec != 0) {
            out->has_created_at = true;
            out->created_at_sec = sec;
        }
        pos += 4;
    }

    if ((flags & 0x10u) != 0) {
        if (pos >= len) return PM_ERR_TRUNCATED;
        uint8_t packed = data[pos++];
        out->has_canvas_style = true;
        out->canvas_style_code = (uint8_t)((packed >> 3) & 0x1Fu);
        out->overlay_mode_code = (uint8_t)((packed >> 1) & 0x03u);
        out->overlay_outline = (packed & 0x01u) != 0;
    }

    out->is_sensitive = (flags & 0x20u) != 0;

    return PM_OK;
}

pm_status_t pm_decode_stroke(
    uint8_t opcode,
    const uint8_t *data,
    size_t len,
    pm_stroke_header_t *hdr_out,
    uint8_t *xs_out,
    uint8_t *ys_out,
    uint16_t max_points
) {
    if (!data || !hdr_out || !xs_out || !ys_out || len < 1 || max_points == 0) {
        return PM_ERR_INVALID;
    }
    uint8_t flags = data[0];
    bool has_color = (flags & 0x80u) != 0;
    bool is_eraser = (flags & 0x40u) != 0;
    if (is_eraser && has_color) return PM_ERR_INVALID;
    bool step2x = (flags & 0x20u) != 0;
    bool smooth = (flags & 0x10u) != 0;
    uint8_t brush_size = (uint8_t)((flags & 0x0Fu) + 1u);

    size_t pos = 1;
    uint16_t color565 = 0;
    if (has_color) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        color565 = pm_read_be16(data + pos);
        pos += 2;
    }

    uint16_t count = 0;
    if (opcode == PM_OP_STROKE_DELTA4) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        int cur_x = (int)data[pos++];
        int cur_y = (int)data[pos++];
        xs_out[count] = (uint8_t)cur_x;
        ys_out[count] = (uint8_t)cur_y;
        count++;
        int mult = step2x ? 2 : 1;

        while (pos < len && count < max_points) {
            uint8_t b = data[pos++];
            if (b == PM_DELTA4_ESCAPE_BYTE) {
                if (pos + 2 > len) return PM_ERR_TRUNCATED;
                cur_x = (int)data[pos++];
                cur_y = (int)data[pos++];
            } else {
                int hi = (int)((b >> 4) & 0x0Fu);
                int lo = (int)(b & 0x0Fu);
                int dx = (hi >= 8) ? (hi - 16) : hi;
                int dy = (lo >= 8) ? (lo - 16) : lo;
                cur_x += dx * mult;
                cur_y += dy * mult;
                if (cur_x < 0) cur_x = 0;
                if (cur_x > 255) cur_x = 255;
                if (cur_y < 0) cur_y = 0;
                if (cur_y > 255) cur_y = 255;
            }
            xs_out[count] = (uint8_t)cur_x;
            ys_out[count] = (uint8_t)cur_y;
            count++;
        }
    } else if (opcode == PM_OP_STROKE_ABS) {
        if (((len - pos) & 1u) != 0) return PM_ERR_INVALID;
        while (pos + 2 <= len && count < max_points) {
            xs_out[count] = data[pos++];
            ys_out[count] = data[pos++];
            count++;
        }
    } else {
        return PM_ERR_INVALID;
    }

    if (count == 0) return PM_ERR_INVALID;

    hdr_out->has_color = has_color;
    hdr_out->color565 = color565;
    hdr_out->is_eraser = is_eraser;
    hdr_out->smooth = smooth;
    hdr_out->brush_size = brush_size;
    hdr_out->point_count = count;
    return PM_OK;
}

pm_status_t pm_decode_text(const uint8_t *data, size_t len, pm_text_t *out) {
    if (!data || !out || len < 3) return PM_ERR_TRUNCATED;
    memset(out, 0, sizeof(*out));

    uint8_t flags = data[0];
    bool has_color = (flags & 0x80u) != 0;
    bool has_rot = (flags & 0x40u) != 0;
    uint8_t font_style = (uint8_t)((flags >> 4) & 0x03u);
    bool is_ext_font = (font_style == 3u);
    uint8_t font_size = (uint8_t)(flags & 0x0Fu);
    size_t pos = 1;

    if (has_color) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        out->has_color = true;
        out->color565 = pm_read_be16(data + pos);
        pos += 2;
    }
    if (has_rot) {
        if (pos + 1 > len) return PM_ERR_TRUNCATED;
        out->has_rotation = true;
        out->rot256 = data[pos++];
    }
    if (is_ext_font) {
        if (pos + 1 > len) return PM_ERR_TRUNCATED;
        font_style = (uint8_t)(data[pos++] & 0x0Fu);
    }
    if (pos + 2 > len) return PM_ERR_TRUNCATED;
    out->x = data[pos++];
    out->y = data[pos++];
    out->font_style = font_style;
    out->font_size = font_size;

    out->text_len = (uint16_t)pm_sanitize_text(
        data + pos, len - pos, out->text, sizeof(out->text), true
    );
    return PM_OK;
}

pm_status_t pm_decode_stamp(const uint8_t *data, size_t len, pm_stamp_t *out) {
    if (!data || !out || len < 4) return PM_ERR_TRUNCATED;
    memset(out, 0, sizeof(*out));

    uint8_t flags = data[0];
    bool has_tint = (flags & 0x80u) != 0;
    bool has_rot = (flags & 0x40u) != 0;
    bool has_scale = (flags & 0x20u) != 0;
    bool is_ext_id = (flags & 0x10u) != 0;
    bool is_emoji = (flags & 0x08u) != 0;
    size_t pos = 1;

    if (is_emoji) {
        /* Emoji stamps carry trailing UTF-8 instead of a numeric sprite ID; render neutral fallback on e-ink. */
        out->stamp_id = 0xFFFFu;
    } else if (is_ext_id) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        out->stamp_id = pm_read_be16(data + pos);
        pos += 2;
    } else {
        out->stamp_id = data[pos++];
    }

    if (pos + 2 > len) return PM_ERR_TRUNCATED;
    out->x = data[pos++];
    out->y = data[pos++];

    if (has_scale) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        out->scale_fp8 = clamp_scale_fp8(pm_read_be16(data + pos));
        pos += 2;
    } else {
        out->scale_fp8 = 256u; /* 1.0x */
    }

    if (has_tint) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        out->has_tint = true;
        out->tint565 = pm_read_be16(data + pos);
        pos += 2;
    }

    if (has_rot) {
        if (pos + 1 > len) return PM_ERR_TRUNCATED;
        out->has_rotation = true;
        out->rot256 = data[pos++];
    }

    return PM_OK;
}

static pm_status_t read_raster_transform(
    const uint8_t *data,
    size_t len,
    size_t offset,
    pm_raster_header_t *hdr,
    size_t *next_pos_out
) {
    if (offset + 8 > len) return PM_ERR_TRUNCATED;
    uint8_t flags = data[offset];
    bool has_scale_y = (flags & 0x80u) != 0;
    hdr->flip_h = (flags & 0x40u) != 0;
    hdr->flip_v = (flags & 0x20u) != 0;
    hdr->compact_level = (uint8_t)((flags >> 2) & 0x03u);
    hdr->center_x_fp4 = pm_read_be16s(data + offset + 1);
    hdr->center_y_fp4 = pm_read_be16s(data + offset + 3);
    hdr->scale_fp8 = clamp_scale_fp8(pm_read_be16(data + offset + 5));
    hdr->rot256 = data[offset + 7];

    size_t pos = offset + 8;
    if (has_scale_y) {
        if (pos + 2 > len) return PM_ERR_TRUNCATED;
        hdr->scale_y_fp8 = clamp_scale_fp8(pm_read_be16(data + pos));
        pos += 2;
    } else {
        hdr->scale_y_fp8 = 0;
    }
    *next_pos_out = pos;
    return PM_OK;
}

pm_status_t pm_decode_raster_start(
    const uint8_t *data,
    size_t len,
    pm_raster_header_t *hdr_out,
    const uint8_t **init_bytes_out,
    uint16_t *init_len_out
) {
    if (!data || !hdr_out || !init_bytes_out || !init_len_out || len < 12) {
        return PM_ERR_TRUNCATED;
    }
    memset(hdr_out, 0, sizeof(*hdr_out));
    hdr_out->raster_id = data[0];
    hdr_out->codec = data[1];

    size_t pos = 0;
    pm_status_t st = read_raster_transform(data, len, 2, hdr_out, &pos);
    if (st != PM_OK) return st;

    if (pos + 2 > len) return PM_ERR_TRUNCATED;
    uint16_t total_bytes = pm_read_be16(data + pos);
    pos += 2;
    if (total_bytes == 0) return PM_ERR_INVALID;
    hdr_out->total_bytes = total_bytes;

    *init_bytes_out = (pos < len) ? (data + pos) : NULL;
    *init_len_out = (uint16_t)(len - pos);
    return PM_OK;
}

pm_status_t pm_decode_raster_chunk(
    const uint8_t *data,
    size_t len,
    uint8_t *raster_id_out,
    uint16_t *byte_offset_out,
    const uint8_t **chunk_bytes_out,
    uint16_t *chunk_len_out
) {
    if (!data || !raster_id_out || !byte_offset_out || !chunk_bytes_out || !chunk_len_out) {
        return PM_ERR_INVALID;
    }
    if (len < 3) return PM_ERR_TRUNCATED;
    *raster_id_out = data[0];
    *byte_offset_out = pm_read_be16(data + 1);
    *chunk_bytes_out = (len > 3) ? (data + 3) : NULL;
    *chunk_len_out = (uint16_t)(len - 3);
    return PM_OK;
}

pm_status_t pm_decode_frame_break(
    const uint8_t *data,
    size_t len,
    uint8_t *frame_index_out,
    bool *inherit_prev_out,
    uint16_t *delay_ms_out
) {
    if (!data || len < 2) return PM_ERR_TRUNCATED;
    uint8_t flags = data[0];
    uint8_t idx = (uint8_t)(flags & 0x03u);
    if (idx == 0) return PM_ERR_INVALID; /* frameIndex must be 1..3 */
    uint8_t delay_u = data[1];
    if (delay_u == 0) return PM_ERR_INVALID;
    if (frame_index_out) *frame_index_out = idx;
    if (inherit_prev_out) *inherit_prev_out = (flags & 0x04u) != 0;
    if (delay_ms_out) *delay_ms_out = (uint16_t)delay_u * 25u;
    return PM_OK;
}

pm_status_t pm_decode_raster_ref(
    const uint8_t *data,
    size_t len,
    pm_raster_header_t *hdr_out
) {
    if (!data || !hdr_out || len < 9) return PM_ERR_TRUNCATED;
    memset(hdr_out, 0, sizeof(*hdr_out));
    hdr_out->raster_id = data[0];
    size_t pos = 0;
    return read_raster_transform(data, len, 1, hdr_out, &pos);
}

pm_status_t pm_decode_audio_start(
    const uint8_t *data,
    size_t len,
    uint8_t *audio_id_out,
    uint16_t *duration_ms_out
) {
    if (!data || len < 7) return PM_ERR_TRUNCATED;
    uint16_t dur = pm_read_be16(data + 3);
    uint16_t tot = pm_read_be16(data + 5);
    if (dur == 0 || tot == 0) return PM_ERR_INVALID;
    if (audio_id_out) *audio_id_out = data[0];
    if (duration_ms_out) *duration_ms_out = dur;
    return PM_OK;
}

pm_status_t pm_decode_audio_transcript(
    const uint8_t *data,
    size_t len,
    uint8_t *audio_id_out,
    char *text_out,
    size_t text_cap
) {
    if (!data || !text_out || text_cap == 0 || len < 2) return PM_ERR_TRUNCATED;
    if (audio_id_out) *audio_id_out = data[0];
    pm_sanitize_text(data + 1, len - 1, text_out, text_cap, false);
    return PM_OK;
}

pm_status_t pm_decode_brush_style(const uint8_t *data, size_t len, uint8_t *style_out) {
    if (!data || !style_out || len < 1) return PM_ERR_TRUNCATED;
    *style_out = (uint8_t)(data[0] & 0x0Fu);
    return PM_OK;
}

pm_status_t pm_decode_plain_text(const uint8_t *data, size_t len, pm_plain_text_t *out) {
    if (!data || !out || len < 1u) return PM_ERR_TRUNCATED;
    memset(out, 0, sizeof(*out));
    uint8_t flags = data[0];
    size_t pos = 1u;
    if ((flags & 0x01u) != 0u) {
        if (pos + 1u > len) return PM_ERR_TRUNCATED;
        uint8_t pv = data[pos++];
        if (pv != 0u) {
            out->has_profile_ver = true;
            out->profile_ver = pv;
        }
    }
    if ((flags & 0x02u) != 0u) {
        if (pos + 4u > len) return PM_ERR_TRUNCATED;
        uint32_t sec = pm_read_be32(data + pos);
        pos += 4u;
        if (sec != 0u) {
            out->has_created_at = true;
            out->created_at_sec = sec;
        }
    }
    if ((flags & 0x04u) != 0u) {
        if (pos + 2u > len) return PM_ERR_TRUNCATED;
        uint16_t target = pm_read_be16(data + pos);
        pos += 2u;
        if (target != 0u) {
            out->has_reply_target = true;
            out->reply_target_id = target;
        }
    }
    if (pos < len) {
        size_t n = pm_sanitize_text(data + pos, len - pos, out->text, sizeof(out->text), true);
        out->text_len = (uint16_t)n;
    }
    return PM_OK;
}
