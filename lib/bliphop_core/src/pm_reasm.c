/**
 * PictoMesh v1 Zero-Malloc Static-Slot Multi-Packet Reassembler Implementation
 */
#include "pm_reasm.h"
#include <string.h>

static bool seq_is_set(const uint8_t mask[32], uint8_t seq) {
    return (mask[seq >> 3] & (uint8_t)(1u << (seq & 7u))) != 0;
}

static void seq_set(uint8_t mask[32], uint8_t seq) {
    mask[seq >> 3] |= (uint8_t)(1u << (seq & 7u));
}

static bool raster_cov_is_set(const uint8_t *cov, uint16_t off) {
    return (cov[off >> 3] & (uint8_t)(1u << (off & 7u))) != 0;
}

static void raster_cov_set(uint8_t *cov, uint16_t off) {
    cov[off >> 3] |= (uint8_t)(1u << (off & 7u));
}

static void raster_pool_reset(pm_raster_pool_t *rp, int8_t owner_slot, uint8_t raster_id, uint8_t frame_index) {
    memset(rp, 0, sizeof(*rp));
    rp->in_use = true;
    rp->owner_slot = owner_slot;
    rp->raster_id = raster_id;
    rp->frame_index = frame_index;
}

static void raster_write_range(
    pm_raster_pool_t *rp,
    uint16_t offset,
    const uint8_t *src,
    uint16_t len
) {
    if (!src || len == 0) return;
    if ((uint32_t)offset + (uint32_t)len > PM_RASTER_BUF_BYTES) {
        rp->too_large = true;
        return;
    }
    if (rp->header_received && (uint32_t)offset + (uint32_t)len > (uint32_t)rp->header.total_bytes) {
        return; /* Reject out-of-bounds chunk (C-2) */
    }
    for (uint16_t i = 0; i < len; i++) {
        uint16_t pos = (uint16_t)(offset + i);
        rp->bytes[pos] = src[i];
        if (!raster_cov_is_set(rp->cov_bits, pos)) {
            raster_cov_set(rp->cov_bits, pos);
            rp->received_bytes++;
        }
    }
}

void pm_reasm_init(pm_reasm_t *r) {
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->latest_slot = -1;
    r->raster.owner_slot = -1;
}

bool pm_reasm_slot_is_complete(const pm_reasm_slot_t *slot) {
    return slot && slot->active && slot->total_packets > 0 &&
           slot->received_count >= slot->total_packets;
}

bool pm_reasm_raster_ready(const pm_reasm_t *r, int8_t slot_index, uint8_t raster_id) {
    if (!r || slot_index < 0 || !r->raster.in_use) return false;
    const pm_raster_pool_t *rp = &r->raster;
    return rp->owner_slot == slot_index &&
           rp->raster_id == raster_id &&
           rp->header_received &&
           !rp->too_large &&
           rp->header.total_bytes > 0 &&
           rp->received_bytes == rp->header.total_bytes;
}

const pm_reasm_slot_t *pm_reasm_latest(const pm_reasm_t *r) {
    if (!r || r->latest_slot < 0 || r->latest_slot >= (int8_t)PM_REASM_SLOTS) {
        return NULL;
    }
    const pm_reasm_slot_t *s = &r->slots[r->latest_slot];
    return s->active ? s : NULL;
}

uint8_t pm_reasm_missing_seqs(
    const pm_reasm_slot_t *slot,
    uint8_t *out_seqs,
    uint8_t max_out
) {
    if (!slot || !slot->active || !out_seqs || max_out == 0) return 0;
    uint8_t count = 0;
    for (uint16_t s = 0; s < slot->total_packets && count < max_out; s++) {
        if (!seq_is_set(slot->seq_mask, (uint8_t)s)) {
            out_seqs[count++] = (uint8_t)s;
        }
    }
    return count;
}

static int8_t find_slot(
    const pm_reasm_t *r,
    uint8_t channel,
    bool is_direct,
    uint32_t sender,
    uint16_t msg_id
) {
    for (int8_t i = 0; i < (int8_t)PM_REASM_SLOTS; i++) {
        const pm_reasm_slot_t *s = &r->slots[i];
        if (s->active &&
            s->channel == channel &&
            s->is_direct == is_direct &&
            s->sender_node_num == sender &&
            s->msg_id == msg_id) {
            return i;
        }
    }
    return -1;
}

static int8_t allocate_slot(pm_reasm_t *r) {
    /* First look for an inactive slot */
    for (int8_t i = 0; i < (int8_t)PM_REASM_SLOTS; i++) {
        if (!r->slots[i].active) return i;
    }
    /* Otherwise evict the oldest generation slot */
    int8_t oldest = 0;
    for (int8_t i = 1; i < (int8_t)PM_REASM_SLOTS; i++) {
        if (r->slots[i].generation < r->slots[oldest].generation) {
            oldest = i;
        }
    }
    /* Clear raster pool if it belonged to the evicted slot */
    if (r->raster.in_use && r->raster.owner_slot == oldest) {
        memset(&r->raster, 0, sizeof(r->raster));
        r->raster.owner_slot = -1;
    }
    return oldest;
}

static void store_tlv_record(
    pm_reasm_slot_t *slot,
    uint8_t seq,
    uint8_t tlv_idx,
    uint8_t opcode,
    const uint8_t *data,
    uint8_t data_len,
    uint16_t active_color565,
    uint8_t active_brush_style,
    uint8_t frame_index
) {
    if (slot->tlv_count >= PM_SLOT_MAX_TLV_RECORDS ||
        (size_t)slot->tlv_arena_used + (size_t)data_len > PM_SLOT_TLV_ARENA_BYTES) {
        slot->tlv_overflow = true;
        return;
    }
    uint16_t off = slot->tlv_arena_used;
    if (data_len > 0 && data) {
        memcpy(slot->tlv_arena + off, data, data_len);
        slot->tlv_arena_used = (uint16_t)(off + data_len);
    }

    pm_stored_tlv_t rec;
    rec.seq = seq;
    rec.tlv_index = tlv_idx;
    rec.opcode = opcode;
    rec.data_len = data_len;
    rec.arena_offset = off;
    rec.active_color565 = active_color565;
    rec.active_brush_style = active_brush_style;
    rec.frame_index = frame_index;

    /* Insert sorted by (seq, tlv_index) for exact Z-order rendering */
    uint16_t ins = slot->tlv_count;
    while (ins > 0) {
        const pm_stored_tlv_t *prev = &slot->tlvs[ins - 1];
        if (prev->seq < seq || (prev->seq == seq && prev->tlv_index <= tlv_idx)) {
            break;
        }
        slot->tlvs[ins] = slot->tlvs[ins - 1];
        ins--;
    }
    slot->tlvs[ins] = rec;
    slot->tlv_count++;
}

pm_ingest_result_t pm_reasm_ingest(
    pm_reasm_t *r,
    pm_scratch_t *scratch,
    const uint8_t *pkt_bytes,
    size_t pkt_len,
    uint32_t transport_from,
    uint8_t channel,
    bool is_private_channel,
    uint32_t now_ms
) {
    pm_ingest_result_t res;
    memset(&res, 0, sizeof(res));
    res.slot_index = -1;

    if (!r || !scratch || !pkt_bytes) {
        res.status = PM_ERR_INVALID;
        return res;
    }

    pm_envelope_t env;
    pm_status_t st = pm_parse_envelope(pkt_bytes, pkt_len, scratch, &env);
    if (st != PM_OK) {
        res.status = st;
        return res;
    }

    /* Effective author + C-1 third-party relay trust gate */
    uint32_t effective_sender = transport_from;
    if (env.has_orig_sender && env.orig_sender != transport_from) {
        /* Third-party P2P relays strictly allowed on private encrypted group channels only */
        if (env.is_direct || !is_private_channel) {
            res.status = PM_ERR_UNTRUSTED_RELAY;
            return res;
        }
        effective_sender = env.orig_sender;
    }

    /* Handle PKT_CANCEL (2) */
    if (env.pkt_type == PM_PKT_CANCEL) {
        int8_t idx = find_slot(r, channel, env.is_direct, effective_sender, env.msg_id);
        /* F12: Never mark an already-complete doodle as canceled on a late/spoofed CANCEL! */
        if (idx >= 0 && !pm_reasm_slot_is_complete(&r->slots[idx])) {
            r->slots[idx].is_canceled = true;
            r->slots[idx].last_rx_ms = now_ms;
            res.status = PM_OK;
            res.slot_index = idx;
            res.is_canceled = true;
            return res;
        }
        res.status = PM_ERR_IGNORED;
        return res;
    }

    /* Ignore non-CANVAS_DATA control packets in static-display v1 */
    if (env.pkt_type != PM_PKT_CANVAS_DATA) {
        res.status = PM_ERR_IGNORED;
        return res;
    }

    int8_t slot_idx = find_slot(r, channel, env.is_direct, effective_sender, env.msg_id);
    if (slot_idx < 0) {
        slot_idx = allocate_slot(r);
        pm_reasm_slot_t *s = &r->slots[slot_idx];
        memset(s, 0, sizeof(*s));
        s->active = true;
        s->channel = channel;
        s->is_direct = env.is_direct;
        s->sender_node_num = effective_sender;
        s->msg_id = env.msg_id;
        s->total_packets = env.total;
        pm_canvas_meta_defaults(&s->meta);
        res.is_new_message = true;
    }

    pm_reasm_slot_t *slot = &r->slots[slot_idx];

    /* C-4: Reject MTU-mismatched totalPackets for the same message */
    if (slot->total_packets != env.total) {
        res.status = PM_ERR_MISMATCH;
        return res;
    }

    /* Deduplicate already-received seq */
    if (seq_is_set(slot->seq_mask, env.seq)) {
        res.status = PM_OK;
        res.slot_index = slot_idx;
        res.is_complete = pm_reasm_slot_is_complete(slot);
        res.is_canceled = slot->is_canceled;
        res.is_duplicate = true;
        return res;
    }

    seq_set(slot->seq_mask, env.seq);
    slot->received_count++;
    slot->generation = ++r->next_generation;
    slot->last_rx_ms = now_ms;
    r->latest_slot = slot_idx;

    /* Per-packet stateful defaults (reset on every packet boundary per wire_spec_v1.md §3.1) */
    uint16_t active_color565 = 0x0000u; /* BLACK */
    uint8_t active_brush_style = 0u;    /* PEN */
    uint8_t cur_frame = 0u;
    uint8_t tlv_idx = 0u;

    pm_tlv_cursor_t cur;
    pm_tlv_init(&cur, env.body, env.body_len);
    pm_tlv_t tlv;
    while (pm_tlv_next(&cur, &tlv)) {
        switch (tlv.opcode) {
            case PM_OP_CANVAS_META: {
                pm_canvas_meta_t m;
                if (pm_decode_canvas_meta(tlv.data, tlv.len, &m) == PM_OK) {
                    slot->meta = m;
                    slot->has_meta = true;
                }
                break;
            }
            case PM_OP_BRUSH_STYLE: {
                uint8_t bs = 0;
                if (pm_decode_brush_style(tlv.data, tlv.len, &bs) == PM_OK) {
                    active_brush_style = bs;
                }
                break;
            }
            case PM_OP_FRAME_BREAK: {
                uint8_t fidx = 0;
                if (pm_decode_frame_break(tlv.data, tlv.len, &fidx, NULL, NULL) == PM_OK) {
                    cur_frame = fidx;
                    if (fidx > slot->max_frame_index) {
                        slot->max_frame_index = fidx;
                    }
                    store_tlv_record(
                        slot, env.seq, tlv_idx, tlv.opcode,
                        tlv.data, tlv.len, active_color565, active_brush_style, cur_frame
                    );
                }
                break;
            }
            case PM_OP_STROKE_DELTA4:
            case PM_OP_STROKE_ABS: {
                if (tlv.len >= 1) {
                    uint8_t flags = tlv.data[0];
                    bool has_color = (flags & 0x80u) != 0;
                    bool is_eraser = (flags & 0x40u) != 0;
                    if (has_color && !is_eraser && tlv.len >= 3) {
                        active_color565 = pm_read_be16(tlv.data + 1);
                    }
                    store_tlv_record(
                        slot, env.seq, tlv_idx, tlv.opcode,
                        tlv.data, tlv.len, active_color565, active_brush_style, cur_frame
                    );
                }
                break;
            }
            case PM_OP_TEXT: {
                if (tlv.len >= 3) {
                    uint8_t flags = tlv.data[0];
                    if ((flags & 0x80u) != 0 && tlv.len >= 5) {
                        active_color565 = pm_read_be16(tlv.data + 1);
                    }
                    store_tlv_record(
                        slot, env.seq, tlv_idx, tlv.opcode,
                        tlv.data, tlv.len, active_color565, active_brush_style, cur_frame
                    );
                }
                break;
            }
            case PM_OP_STAMP: {
                store_tlv_record(
                    slot, env.seq, tlv_idx, tlv.opcode,
                    tlv.data, tlv.len, active_color565, active_brush_style, cur_frame
                );
                break;
            }
            case PM_OP_RASTER_START: {
                pm_raster_header_t rh;
                const uint8_t *init_bytes = NULL;
                uint16_t init_len = 0;
                if (pm_decode_raster_start(tlv.data, tlv.len, &rh, &init_bytes, &init_len) == PM_OK) {
                    /* Store ONLY the header portion (excluding init_bytes) in tlv_arena for Z-order! */
                    uint8_t hdr_len = (uint8_t)(tlv.len - init_len);
                    store_tlv_record(
                        slot, env.seq, tlv_idx, tlv.opcode,
                        tlv.data, hdr_len, active_color565, active_brush_style, cur_frame
                    );
                    /* F5 + Multi-frame P-frame guard:
                     * Only claim the shared Mini-JBIG raster pool for valid Mini-JBIG headers within
                     * budget, and NEVER allow a later animation frame (cur_frame > 0, e.g. P-frame
                     * rasterId = 1..3) to overwrite Frame 0's I-frame already held for this slot! */
                    if (rh.codec == PM_RASTER_CODEC_MINI_JBIG) {
                        pm_raster_pool_t *rp = &r->raster;
                        bool same_slot_has_frame0 = rp->in_use &&
                            rp->owner_slot == slot_idx &&
                            rp->frame_index == 0u &&
                            rp->raster_id != rh.raster_id;
                        if (cur_frame > 0u && same_slot_has_frame0) {
                            /* Keep Frame 0 I-frame intact for static InkHUD display */
                        } else if (rh.total_bytes > PM_RASTER_BUF_BYTES) {
                            /* Too large for nRF52 static buffer: do NOT clobber another slot's photo */
                            if (rp->in_use && rp->owner_slot == slot_idx && rp->raster_id == rh.raster_id) {
                                rp->too_large = true;
                            }
                        } else {
                            if (!rp->in_use || rp->owner_slot != slot_idx || rp->raster_id != rh.raster_id) {
                                raster_pool_reset(rp, slot_idx, rh.raster_id, cur_frame);
                            } else if (cur_frame < rp->frame_index) {
                                rp->frame_index = cur_frame;
                            }
                            rp->header = rh;
                            rp->header_received = true;
                            bool was_ready = pm_reasm_raster_ready(r, slot_idx, rh.raster_id);
                            raster_write_range(rp, 0, init_bytes, init_len);
                            if (!was_ready && pm_reasm_raster_ready(r, slot_idx, rh.raster_id)) {
                                res.raster_completed = true;
                            }
                        }
                    }
                }
                break;
            }
            case PM_OP_RASTER_CHUNK: {
                uint8_t rid = 0;
                uint16_t off = 0;
                const uint8_t *cbytes = NULL;
                uint16_t clen = 0;
                if (pm_decode_raster_chunk(tlv.data, tlv.len, &rid, &off, &cbytes, &clen) == PM_OK) {
                    pm_raster_pool_t *rp = &r->raster;
                    /* F5 + Multi-frame P-frame guard:
                     * Do not clobber another slot's already-complete Mini-JBIG raster with early chunks.
                     * Within the same slot, Frame 0's rasterId (0) takes priority over higher animation
                     * rasterIds so even reverse-order arrival assembles Frame 0 cleanly! */
                    bool other_slot_ready = rp->in_use && rp->owner_slot != slot_idx &&
                        pm_reasm_raster_ready(r, rp->owner_slot, rp->raster_id);
                    bool reclaim_for_lower_id = rp->in_use && rp->owner_slot == slot_idx &&
                        rid < rp->raster_id && cur_frame == 0u;
                    if (((!rp->in_use || rp->owner_slot != slot_idx) && !other_slot_ready) || reclaim_for_lower_id) {
                        raster_pool_reset(rp, slot_idx, rid, cur_frame);
                    }
                    if (rp->in_use && rp->owner_slot == slot_idx && rp->raster_id == rid) {
                        bool was_ready = pm_reasm_raster_ready(r, slot_idx, rid);
                        raster_write_range(rp, off, cbytes, clen);
                        if (!was_ready && pm_reasm_raster_ready(r, slot_idx, rid)) {
                            res.raster_completed = true;
                        }
                    }
                }
                break;
            }
            case PM_OP_RASTER_REF:
            case PM_OP_STROKE_PACK:
            case PM_OP_FILL:
            case PM_OP_FRAME_DELTA: {
                /* F2: Preserve STROKE_PACK (0x0B), FILL (0x0C), and FRAME_DELTA (0x0A) in TLV Z-order! */
                store_tlv_record(
                    slot, env.seq, tlv_idx, tlv.opcode,
                    tlv.data, tlv.len, active_color565, active_brush_style, cur_frame
                );
                break;
            }
            case PM_OP_PLAIN_TEXT: {
                /* F3: Decode OP_PLAIN_TEXT (0x28) UTF-8 text into slot->transcript so e-ink shows text! */
                if (tlv.len >= 1u) {
                    uint8_t flags = tlv.data[0];
                    size_t off = 1u;
                    if ((flags & 0x01u) && off + 1u <= tlv.len) off += 1u; /* profileVer */
                    if ((flags & 0x02u) && off + 4u <= tlv.len) off += 4u; /* createdAtSec */
                    if ((flags & 0x04u) && off + 2u <= tlv.len) off += 2u; /* replyTargetId */
                    if (off < tlv.len) {
                        size_t avail = tlv.len - off;
                        size_t cur_len = strlen(slot->transcript);
                        size_t room = (sizeof(slot->transcript) - 1u) > cur_len
                            ? (sizeof(slot->transcript) - 1u - cur_len) : 0u;
                        size_t copy_n = avail < room ? avail : room;
                        if (copy_n > 0u) {
                            memcpy(slot->transcript + cur_len, tlv.data + off, copy_n);
                            slot->transcript[cur_len + copy_n] = '\0';
                            slot->has_transcript = true;
                        }
                    }
                }
                break;
            }
            case PM_OP_AUDIO_START: {
                uint16_t dur_ms = 0;
                if (pm_decode_audio_start(tlv.data, tlv.len, NULL, &dur_ms) == PM_OK) {
                    slot->has_audio = true;
                    slot->audio_duration_ms = dur_ms;
                }
                break;
            }
            case PM_OP_AUDIO_TRANSCRIPT: {
                if (pm_decode_audio_transcript(
                        tlv.data, tlv.len, NULL,
                        slot->transcript, sizeof(slot->transcript)) == PM_OK) {
                    slot->has_transcript = (slot->transcript[0] != '\0');
                }
                break;
            }
            default:
                /* Forward-compatible skip of unknown / AUDIO_CHUNK opcodes */
                break;
        }
        if (tlv_idx < 255u) tlv_idx++;
    }

    res.status = PM_OK;
    res.slot_index = slot_idx;
    res.is_complete = pm_reasm_slot_is_complete(slot);
    res.is_canceled = slot->is_canceled;
    return res;
}
