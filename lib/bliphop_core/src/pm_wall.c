/**
 * BlipHop Doodle Wall — Portable Board-Agnostic C99 Core Implementation
 */
#include "pm_wall.h"
#include "pm_inflate.h"

#include <ctype.h>
#include <string.h>

/* Wire constants (self-contained so pm_wall.c compiles standalone on any board) */
#define WALL_PM_MAGIC_0          0x50u /* 'P' */
#define WALL_PM_MAGIC_1          0x4Du /* 'M' */
#define WALL_PM_FLAG_DEFLATED    0x01u
#define WALL_PM_FLAG_IS_DIRECT   0x02u
#define WALL_PM_FLAG_HAS_ORIG    0x04u
#define WALL_PM_HDR_BYTES        7u
#define WALL_OP_RASTER_START     0x06u
#define WALL_OP_RASTER_CHUNK     0x07u
#define WALL_OP_BASE_REF         0x0Du
#define WALL_OP_AUDIO_START      0x20u
#define WALL_OP_AUDIO_CHUNK      0x21u

static uint16_t wall_crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000u) crc = (uint16_t)((crc << 1) ^ 0x1021u);
            else crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t prng_next(pm_wall_t *w)
{
    uint32_t x = w->prng_state;
    if (x == 0u) x = 0xB11B0901u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    w->prng_state = x;
    return x;
}

static void index_drop_segment(pm_wall_t *w, uint8_t seg_id)
{
    uint16_t dst = 0u;
    for (uint16_t i = 0; i < w->index_count; i++) {
        if (w->index[i].seg_id != seg_id) {
            if (dst != i) w->index[dst] = w->index[i];
            dst++;
        }
    }
    w->index_count = dst;
}

static void index_push(pm_wall_t *w, const pm_wall_index_entry_t *e)
{
    if (w->index_count >= PM_WALL_INDEX_CAP) {
        memmove(&w->index[0], &w->index[1], sizeof(w->index[0]) * (PM_WALL_INDEX_CAP - 1u));
        w->index_count = PM_WALL_INDEX_CAP - 1u;
    }
    w->index[w->index_count++] = *e;
}

/* Scans one segment file sequentially and appends all valid CRC-checked entries to w->index[]. */
static void scan_segment(pm_wall_t *w, uint8_t seg_id, uint32_t *max_seq_out)
{
    if (!w->io.seg_size || !w->io.seg_read) return;
    uint32_t sz = w->io.seg_size(w->io.ctx, seg_id);
    uint32_t off = 0u;

    while (off + PM_WALL_RECORD_HDR_BYTES <= sz) {
        uint8_t hdr[PM_WALL_RECORD_HDR_BYTES];
        if (w->io.seg_read(w->io.ctx, seg_id, off, hdr, sizeof(hdr)) != sizeof(hdr)) break;
        if (hdr[0] != PM_WALL_RECORD_MAGIC_0 || hdr[1] != PM_WALL_RECORD_MAGIC_1) break;

        uint32_t wall_seq     = rd_be32(hdr + 2);
        uint32_t orig_sender  = rd_be32(hdr + 6);
        uint32_t rx_epoch_sec = rd_be32(hdr + 10);
        uint8_t  pkt_count    = hdr[16];
        uint16_t expected_crc = rd_be16(hdr + 18);

        if (wall_seq == 0u || pkt_count == 0u || pkt_count > PM_WALL_MAX_PKTS_PER_ENTRY) break;

        /* Walk packets and verify CRC over [len0, pkt0..., len1, pkt1...] */
        uint32_t cur = off + PM_WALL_RECORD_HDR_BYTES;
        uint16_t crc = 0xFFFFu;
        bool ok = true;
        for (uint8_t p = 0; p < pkt_count; p++) {
            uint8_t plen = 0u;
            if (cur + 1u > sz || w->io.seg_read(w->io.ctx, seg_id, cur, &plen, 1u) != 1u) {
                ok = false;
                break;
            }
            cur += 1u;
            if (plen < WALL_PM_HDR_BYTES || plen > PM_WALL_MAX_PKT_BYTES || cur + plen > sz) {
                ok = false;
                break;
            }
            uint8_t tmp[PM_WALL_MAX_PKT_BYTES];
            if (w->io.seg_read(w->io.ctx, seg_id, cur, tmp, plen) != plen) {
                ok = false;
                break;
            }
            /* Update running CRC16 with plen + payload */
            crc ^= (uint16_t)((uint16_t)plen << 8);
            for (int b = 0; b < 8; b++) crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
            for (size_t k = 0; k < plen; k++) {
                crc ^= (uint16_t)((uint16_t)tmp[k] << 8);
                for (int b = 0; b < 8; b++) crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
            }
            cur += plen;
        }
        if (!ok || crc != expected_crc) break;

        pm_wall_index_entry_t ie;
        ie.wall_seq      = wall_seq;
        ie.orig_sender   = orig_sender;
        ie.rx_epoch_sec  = rx_epoch_sec;
        ie.rx_uptime_ms  = 0u;
        ie.offset        = off;
        ie.record_bytes  = (uint16_t)(cur - off);
        ie.seg_id        = seg_id;
        ie.pkt_count     = pkt_count;
        ie.has_rx_uptime = false; /* Persisted before this boot -> already mature */
        index_push(w, &ie);

        if (max_seq_out && wall_seq > *max_seq_out) *max_seq_out = wall_seq;
        off = cur;
    }
    /* F7: If scanning stopped early due to a half-written/corrupt tail record, force rotation on
     * next append (or clear if the segment had 0 valid records) so future writes are never hidden! */
    if (off < sz) {
        if (off == 0u && w->io.seg_clear) {
            w->io.seg_clear(w->io.ctx, seg_id);
        } else if (seg_id == w->active_seg) {
            w->active_size = w->seg_max_bytes;
        }
    }
}

/* Lightweight stack-safe pre-scan returning highest valid wall_seq in [seg_id] (0 if empty). */
static uint32_t peek_segment_max_seq(const pm_wall_storage_t *io, uint8_t seg_id)
{
    if (!io || !io->seg_size || !io->seg_read) return 0u;
    uint32_t sz = io->seg_size(io->ctx, seg_id);
    uint32_t off = 0u;
    uint32_t max_seq = 0u;

    while (off + PM_WALL_RECORD_HDR_BYTES <= sz) {
        uint8_t hdr[PM_WALL_RECORD_HDR_BYTES];
        if (io->seg_read(io->ctx, seg_id, off, hdr, sizeof(hdr)) != sizeof(hdr)) break;
        if (hdr[0] != PM_WALL_RECORD_MAGIC_0 || hdr[1] != PM_WALL_RECORD_MAGIC_1) break;

        uint32_t wall_seq = rd_be32(hdr + 2);
        uint8_t pkt_count = hdr[16];
        if (wall_seq == 0u || pkt_count == 0u || pkt_count > PM_WALL_MAX_PKTS_PER_ENTRY) break;

        uint32_t cur = off + PM_WALL_RECORD_HDR_BYTES;
        bool ok = true;
        for (uint8_t p = 0; p < pkt_count; p++) {
            uint8_t plen = 0u;
            if (cur + 1u > sz || io->seg_read(io->ctx, seg_id, cur, &plen, 1u) != 1u) {
                ok = false;
                break;
            }
            cur += 1u;
            if (plen < WALL_PM_HDR_BYTES || plen > PM_WALL_MAX_PKT_BYTES || cur + plen > sz) {
                ok = false;
                break;
            }
            cur += plen;
        }
        if (!ok) break;
        if (wall_seq > max_seq) max_seq = wall_seq;
        off = cur;
    }
    return max_seq;
}

void pm_wall_init(pm_wall_t *w, const pm_wall_storage_t *io, uint32_t total_flash_budget_bytes)
{
    if (!w) return;
    memset(w, 0, sizeof(*w));
    if (io) w->io = *io;

    if (total_flash_budget_bytes < 4096u) total_flash_budget_bytes = 4096u;
    w->seg_max_bytes = total_flash_budget_bytes / 2u;
    w->reply_cooldown_ms = PM_WALL_DEFAULT_COOLDOWN_MS;
    w->min_reply_age_ms = PM_WALL_DEFAULT_MIN_REPLY_AGE_MS;
    w->reply_count = PM_WALL_DEFAULT_REPLY_COUNT;
    w->next_wall_seq = 1u;
    w->prng_state = 0x504D574Cu;

    uint32_t max_seq0 = peek_segment_max_seq(&w->io, 0u);
    uint32_t max_seq1 = peek_segment_max_seq(&w->io, 1u);

    uint8_t older = (max_seq1 > max_seq0) ? 0u : 1u;
    uint8_t newer = (uint8_t)(older ^ 1u);

    if (max_seq0 == 0u && max_seq1 == 0u) {
        w->active_seg = 0u;
        w->active_size = 0u;
    } else {
        uint32_t dummy = 0u;
        scan_segment(w, older, &dummy);
        scan_segment(w, newer, &dummy);
        w->active_seg = newer;
        w->active_size = w->io.seg_size ? w->io.seg_size(w->io.ctx, newer) : 0u;
        uint32_t top = (max_seq1 > max_seq0) ? max_seq1 : max_seq0;
        w->next_wall_seq = top + 1u;
        if (w->next_wall_seq == 0u) w->next_wall_seq = 1u;
        w->prng_state ^= top * 2654435761u;
    }
}

void pm_wall_clear(pm_wall_t *w)
{
    if (!w) return;
    if (w->io.seg_clear) {
        w->io.seg_clear(w->io.ctx, 0u);
        w->io.seg_clear(w->io.ctx, 1u);
    }
    w->index_count = 0u;
    w->active_seg = 0u;
    w->active_size = 0u;
    memset(w->stage, 0, sizeof(w->stage));
    memset(w->dedup, 0, sizeof(w->dedup));
    w->dedup_cursor = 0u;
}

static bool dedup_seen(const pm_wall_t *w, uint32_t sender, uint16_t msg_id)
{
    for (size_t i = 0; i < PM_WALL_DEDUP_CAP; i++) {
        if (w->dedup[i].sender == sender && w->dedup[i].msg_id == msg_id && msg_id != 0u) {
            return true;
        }
    }
    return false;
}

static void dedup_record(pm_wall_t *w, uint32_t sender, uint16_t msg_id)
{
    w->dedup[w->dedup_cursor].sender = sender;
    w->dedup[w->dedup_cursor].msg_id = msg_id;
    w->dedup_cursor = (uint8_t)((w->dedup_cursor + 1u) % PM_WALL_DEDUP_CAP);
}

static bool sender_on_cooldown(const pm_wall_t *w, uint32_t sender, uint32_t now_ms)
{
    if (w->reply_cooldown_ms == 0u) return false;
    for (size_t i = 0; i < PM_WALL_COOLDOWN_CAP; i++) {
        if (w->cooldowns[i].used && w->cooldowns[i].sender == sender) {
            uint32_t elapsed = now_ms - w->cooldowns[i].last_reply_ms;
            return elapsed < w->reply_cooldown_ms;
        }
    }
    return false;
}

static void mark_sender_replied(pm_wall_t *w, uint32_t sender, uint32_t now_ms)
{
    for (size_t i = 0; i < PM_WALL_COOLDOWN_CAP; i++) {
        if (w->cooldowns[i].used && w->cooldowns[i].sender == sender) {
            w->cooldowns[i].last_reply_ms = now_ms;
            return;
        }
    }
    w->cooldowns[w->cooldown_cursor].used = true;
    w->cooldowns[w->cooldown_cursor].sender = sender;
    w->cooldowns[w->cooldown_cursor].last_reply_ms = now_ms;
    w->cooldown_cursor = (uint8_t)((w->cooldown_cursor + 1u) % PM_WALL_COOLDOWN_CAP);
}

static bool has_disallowed_media(const uint8_t *body, size_t len)
{
    size_t pos = 0u;
    while (pos + 2u <= len) {
        uint8_t op = body[pos];
        uint8_t tlen = body[pos + 1u];
        if (op == WALL_OP_RASTER_START || op == WALL_OP_RASTER_CHUNK ||
            op == WALL_OP_BASE_REF     ||
            op == WALL_OP_AUDIO_START  || op == WALL_OP_AUDIO_CHUNK) {
            return true;
        }
        if (pos + 2u + tlen > len) break;
        pos += 2u + tlen;
    }
    return false;
}

/* F6: Time-limit the repeat-author rule (120 s) so a wall used by <= 4 people never stalls! */
#define PM_WALL_REPEAT_AUTHOR_WINDOW_SEC 120u

static bool author_in_recent_slots(const pm_wall_t *w, uint32_t sender, uint32_t rx_epoch_sec)
{
    uint16_t check = w->index_count < PM_WALL_MAX_SAME_AUTHOR_RECENT
                   ? w->index_count : (uint16_t)PM_WALL_MAX_SAME_AUTHOR_RECENT;
    for (uint16_t i = 0; i < check; i++) {
        const pm_wall_index_entry_t *e = &w->index[w->index_count - 1u - i];
        if (e->orig_sender == sender) {
            if (rx_epoch_sec == 0u || e->rx_epoch_sec == 0u ||
                rx_epoch_sec < e->rx_epoch_sec ||
                (rx_epoch_sec - e->rx_epoch_sec) < PM_WALL_REPEAT_AUTHOR_WINDOW_SEC) {
                return true;
            }
        }
    }
    return false;
}

static bool persist_staged_entry(pm_wall_t *w, const pm_wall_stage_slot_t *slot, uint32_t now_ms, uint32_t rx_epoch_sec)
{
    if (!w->io.seg_append || !w->io.seg_clear) return false;

    /* Serialize record into stack buffer: <= 20 + 4*(1+220) = 904 B */
    uint8_t rec[PM_WALL_RECORD_HDR_BYTES + PM_WALL_MAX_PKTS_PER_ENTRY * (1u + PM_WALL_MAX_PKT_BYTES)];
    size_t body_pos = PM_WALL_RECORD_HDR_BYTES;
    for (uint8_t i = 0; i < slot->total; i++) {
        uint8_t plen = slot->pkt_lens[i];
        rec[body_pos++] = plen;
        memcpy(rec + body_pos, slot->pkts[i], plen);
        body_pos += plen;
    }

    uint16_t crc = wall_crc16_ccitt(rec + PM_WALL_RECORD_HDR_BYTES, body_pos - PM_WALL_RECORD_HDR_BYTES);
    uint32_t seq = w->next_wall_seq++;
    if (w->next_wall_seq == 0u) w->next_wall_seq = 1u;

    rec[0] = PM_WALL_RECORD_MAGIC_0;
    rec[1] = PM_WALL_RECORD_MAGIC_1;
    wr_be32(rec + 2, seq);
    wr_be32(rec + 6, slot->sender);
    wr_be32(rec + 10, rx_epoch_sec);
    wr_be16(rec + 14, slot->msg_id);
    rec[16] = slot->total;
    rec[17] = 0u;
    wr_be16(rec + 18, crc);

    /* Rotate segment if active segment would exceed its half-budget */
    if (w->active_size + (uint32_t)body_pos > w->seg_max_bytes) {
        uint8_t next_seg = (uint8_t)(w->active_seg ^ 1u);
        if (!w->io.seg_clear(w->io.ctx, next_seg)) return false;
        index_drop_segment(w, next_seg);
        w->active_seg = next_seg;
        w->active_size = 0u;
    }

    uint32_t write_off = w->active_size;
    if (!w->io.seg_append(w->io.ctx, w->active_seg, rec, body_pos)) {
        /* F1: If flash append failed (e.g., filesystem nearly full), rotate & clear the other segment and retry once! */
        uint8_t next_seg = (uint8_t)(w->active_seg ^ 1u);
        if (!w->io.seg_clear(w->io.ctx, next_seg)) return false;
        index_drop_segment(w, next_seg);
        w->active_seg = next_seg;
        w->active_size = 0u;
        write_off = 0u;
        if (!w->io.seg_append(w->io.ctx, w->active_seg, rec, body_pos)) return false;
    }
    w->active_size += (uint32_t)body_pos;

    pm_wall_index_entry_t ie;
    ie.wall_seq      = seq;
    ie.orig_sender   = slot->sender;
    ie.rx_epoch_sec  = rx_epoch_sec;
    ie.rx_uptime_ms  = now_ms;
    ie.offset        = write_off;
    ie.record_bytes  = (uint16_t)body_pos;
    ie.seg_id        = w->active_seg;
    ie.pkt_count     = slot->total;
    ie.has_rx_uptime = true;
    index_push(w, &ie);
    return true;
}

pm_wall_ingest_status_t pm_wall_ingest_packet(
    pm_wall_t *w,
    uint32_t sender_node_num,
    const uint8_t *pkt_bytes,
    size_t pkt_len,
    uint32_t now_ms,
    uint32_t rx_epoch_sec,
    bool *should_reply_out)
{
    if (should_reply_out) *should_reply_out = false;
    if (!w || !pkt_bytes || sender_node_num == 0u) return PM_WALL_INGEST_IGNORED;
    if (pkt_len < WALL_PM_HDR_BYTES || pkt_len > PM_WALL_MAX_PKT_BYTES) return PM_WALL_INGEST_IGNORED;

    /* 1. Validate PM v1 CANVAS_DATA broadcast header */
    if (pkt_bytes[0] != WALL_PM_MAGIC_0 || pkt_bytes[1] != WALL_PM_MAGIC_1) return PM_WALL_INGEST_IGNORED;
    uint8_t b2 = pkt_bytes[2];
    uint8_t ver = (uint8_t)((b2 >> 6) & 0x03u);
    uint8_t pkt_type = (uint8_t)((b2 >> 3) & 0x07u);
    bool has_orig  = (b2 & WALL_PM_FLAG_HAS_ORIG) != 0u;
    bool is_direct = (b2 & WALL_PM_FLAG_IS_DIRECT) != 0u;
    bool deflated  = (b2 & WALL_PM_FLAG_DEFLATED) != 0u;

    /* Strictly reject wall replays (has_orig), DMs (is_direct), and non-canvas packets */
    if (ver != 1u || pkt_type != 0u || has_orig || is_direct) return PM_WALL_INGEST_IGNORED;

    uint16_t msg_id = rd_be16(pkt_bytes + 3);
    uint8_t  seq    = pkt_bytes[5];
    uint8_t  total  = pkt_bytes[6];

    /* Small ink-well cap: strictly 1..4 packets */
    if (msg_id == 0u || total == 0u || total > PM_WALL_MAX_PKTS_PER_ENTRY || seq >= total) {
        return PM_WALL_INGEST_IGNORED;
    }

    const uint8_t *tlv_body = pkt_bytes + WALL_PM_HDR_BYTES;
    size_t tlv_body_len = pkt_len - WALL_PM_HDR_BYTES;
    if (deflated) {
        size_t inflated_len = 0u;
        if (pm_inflate_raw(tlv_body, tlv_body_len, w->inflate_buf, sizeof(w->inflate_buf), &inflated_len) != PM_OK) {
            return PM_WALL_INGEST_IGNORED;
        }
        tlv_body = w->inflate_buf;
        tlv_body_len = inflated_len;
    }
    if (has_disallowed_media(tlv_body, tlv_body_len)) {
        return PM_WALL_INGEST_IGNORED;
    }

    if (dedup_seen(w, sender_node_num, msg_id)) {
        return PM_WALL_INGEST_IGNORED;
    }

    /* 2. Expire stale staging slots & find/allocate matching slot */
    pm_wall_stage_slot_t *slot = NULL;
    pm_wall_stage_slot_t *free_slot = NULL;
    pm_wall_stage_slot_t *oldest_slot = &w->stage[0];

    for (size_t i = 0; i < PM_WALL_STAGE_SLOTS; i++) {
        pm_wall_stage_slot_t *s = &w->stage[i];
        if (s->in_use && (now_ms - s->last_rx_ms) > PM_WALL_STAGE_TTL_MS) {
            s->in_use = false;
        }
        if (s->in_use && s->sender == sender_node_num && s->msg_id == msg_id) {
            slot = s;
            break;
        }
        if (!s->in_use && !free_slot) {
            free_slot = s;
        }
        if (s->in_use && (!oldest_slot->in_use || (int32_t)(s->last_rx_ms - oldest_slot->last_rx_ms) < 0)) {
            oldest_slot = s;
        }
    }

    if (!slot) {
        slot = free_slot ? free_slot : oldest_slot;
        memset(slot, 0, sizeof(*slot));
        slot->in_use = true;
        slot->sender = sender_node_num;
        slot->msg_id = msg_id;
        slot->total  = total;
    } else if (slot->total != total) {
        return PM_WALL_INGEST_IGNORED;
    }

    slot->last_rx_ms = now_ms;
    slot->pkt_lens[seq] = (uint8_t)pkt_len;
    memcpy(slot->pkts[seq], pkt_bytes, pkt_len);
    slot->rx_mask |= (uint8_t)(1u << seq);

    uint8_t want_mask = (uint8_t)((1u << total) - 1u);
    if ((slot->rx_mask & want_mask) != want_mask) {
        return PM_WALL_INGEST_STAGED;
    }

    /* Complete 1..4 packet doodle assembled! Record dedup & check rate limit. */
    dedup_record(w, sender_node_num, msg_id);

    /* Anti-spam: if this author posted in the newest 4 entries within 120 s, skip storing a duplicate spam post,
     * though still allow a reply if they are off cooldown and wall has entries. */
    if (author_in_recent_slots(w, sender_node_num, rx_epoch_sec)) {
        slot->in_use = false;
        if (should_reply_out && !sender_on_cooldown(w, sender_node_num, now_ms)) {
            *should_reply_out = true;
        }
        return PM_WALL_INGEST_RATE_LIMITED;
    }

    bool persisted = persist_staged_entry(w, slot, now_ms, rx_epoch_sec);
    slot->in_use = false;
    if (!persisted) {
        return PM_WALL_INGEST_IO_ERROR;
    }

    if (should_reply_out && !sender_on_cooldown(w, sender_node_num, now_ms)) {
        *should_reply_out = true;
    }
    return PM_WALL_INGEST_COMMITTED;
}

static bool entry_is_mature(const pm_wall_t *w, const pm_wall_index_entry_t *ie, uint32_t now_ms)
{
    if (w->min_reply_age_ms == 0u || !ie->has_rx_uptime) return true;
    return (uint32_t)(now_ms - ie->rx_uptime_ms) >= w->min_reply_age_ms;
}

size_t pm_wall_select_replies(
    pm_wall_t *w,
    uint32_t requester_node_num,
    uint32_t now_ms,
    uint16_t *index_slots_out,
    size_t max_out)
{
    if (!w || !index_slots_out || max_out == 0u || w->index_count == 0u) return 0u;
    if (sender_on_cooldown(w, requester_node_num, now_ms)) return 0u;

    size_t want = w->reply_count;
    if (want > PM_WALL_MAX_REPLY_ENTRIES) want = PM_WALL_MAX_REPLY_ENTRIES;
    if (want > max_out) want = max_out;
    if (want == 0u) return 0u;

    size_t picked = 0u;
    uint32_t picked_authors[PM_WALL_MAX_REPLY_ENTRIES];

    /* 1. Pick the single newest MATURE (>= min_reply_age_ms) entry NOT authored by requester */
    for (int i = (int)w->index_count - 1; i >= 0; i--) {
        if (w->index[i].orig_sender != requester_node_num && entry_is_mature(w, &w->index[i], now_ms)) {
            index_slots_out[picked] = (uint16_t)i;
            picked_authors[picked] = w->index[i].orig_sender;
            picked++;
            break;
        }
    }
    if (picked == 0u) return 0u;

    /* 2. Collect candidate older mature indices (excluding requester & already-picked slot/authors) */
    if (picked < want && w->index_count > 1u) {
        uint16_t cands[PM_WALL_INDEX_CAP];
        uint16_t cand_n = 0u;
        for (uint16_t i = 0; i < w->index_count; i++) {
            if (i == index_slots_out[0]) continue;
            if (w->index[i].orig_sender == requester_node_num) continue;
            if (w->index[i].orig_sender == picked_authors[0]) continue;
            if (!entry_is_mature(w, &w->index[i], now_ms)) continue;
            cands[cand_n++] = i;
        }
        /* Fallback: allow same-author older mature sketches if no other distinct authors exist */
        if (cand_n == 0u) {
            for (uint16_t i = 0; i < w->index_count; i++) {
                if (i == index_slots_out[0]) continue;
                if (w->index[i].orig_sender == requester_node_num) continue;
                if (!entry_is_mature(w, &w->index[i], now_ms)) continue;
                cands[cand_n++] = i;
            }
        }

        w->prng_state ^= now_ms ^ requester_node_num;
        while (picked < want && cand_n > 0u) {
            uint16_t r = (uint16_t)(prng_next(w) % cand_n);
            uint16_t chosen = cands[r];
            index_slots_out[picked++] = chosen;
            /* Remove chosen (and prefer removing same author if more remain) */
            cands[r] = cands[--cand_n];
        }
    }

    if (picked > 0u) {
        mark_sender_replied(w, requester_node_num, now_ms);
        w->total_swaps_served++;
    }
    return picked;
}

bool pm_wall_load_entry(const pm_wall_t *w, uint16_t index_slot, pm_wall_entry_t *out)
{
    if (!w || !out || index_slot >= w->index_count || !w->io.seg_read) return false;
    const pm_wall_index_entry_t *ie = &w->index[index_slot];

    uint8_t rec[PM_WALL_RECORD_HDR_BYTES + PM_WALL_MAX_PKTS_PER_ENTRY * (1u + PM_WALL_MAX_PKT_BYTES)];
    if (ie->record_bytes < PM_WALL_RECORD_HDR_BYTES || ie->record_bytes > sizeof(rec)) return false;
    if (w->io.seg_read(w->io.ctx, ie->seg_id, ie->offset, rec, ie->record_bytes) != ie->record_bytes) {
        return false;
    }
    if (rec[0] != PM_WALL_RECORD_MAGIC_0 || rec[1] != PM_WALL_RECORD_MAGIC_1) return false;

    uint16_t expected_crc = rd_be16(rec + 18);
    uint16_t actual_crc = wall_crc16_ccitt(rec + PM_WALL_RECORD_HDR_BYTES, ie->record_bytes - PM_WALL_RECORD_HDR_BYTES);
    if (actual_crc != expected_crc) return false;

    memset(out, 0, sizeof(*out));
    out->wall_seq     = rd_be32(rec + 2);
    out->orig_sender  = rd_be32(rec + 6);
    out->rx_epoch_sec = rd_be32(rec + 10);
    out->orig_msg_id  = rd_be16(rec + 14);
    out->pkt_count    = rec[16];
    out->flags        = rec[17];
    if (out->pkt_count == 0u || out->pkt_count > PM_WALL_MAX_PKTS_PER_ENTRY) return false;

    size_t pos = PM_WALL_RECORD_HDR_BYTES;
    for (uint8_t i = 0; i < out->pkt_count; i++) {
        if (pos + 1u > ie->record_bytes) return false;
        uint8_t plen = rec[pos++];
        if (plen < WALL_PM_HDR_BYTES || plen > PM_WALL_MAX_PKT_BYTES || pos + plen > ie->record_bytes) {
            return false;
        }
        out->pkt_lens[i] = plen;
        memcpy(out->pkts[i], rec + pos, plen);
        pos += plen;
    }
    return true;
}

size_t pm_wall_build_replay_pkt(
    const uint8_t *stored_pkt,
    size_t stored_len,
    uint32_t wall_node_num,
    uint32_t wall_seq,
    uint8_t *out_buf,
    size_t out_cap)
{
    if (!stored_pkt || !out_buf || wall_node_num == 0u) return 0u;
    if (stored_len < WALL_PM_HDR_BYTES || stored_len > PM_WALL_MAX_PKT_BYTES) return 0u;
    if (stored_len + 4u > out_cap) return 0u;
    if (stored_pkt[0] != WALL_PM_MAGIC_0 || stored_pkt[1] != WALL_PM_MAGIC_1) return 0u;

    /* Derive unique non-zero 16-bit msg_id in 1..65534 from monotonic wall_seq */
    uint16_t wall_msg_id = (uint16_t)((wall_seq % 65534u) + 1u);

    out_buf[0] = WALL_PM_MAGIC_0;
    out_buf[1] = WALL_PM_MAGIC_1;
    /* Preserve version, pktType, deflated; force isDirect=0 and HAS_ORIG_SENDER=1 (loop guard!) */
    out_buf[2] = (uint8_t)((stored_pkt[2] & ~(uint8_t)WALL_PM_FLAG_IS_DIRECT) | WALL_PM_FLAG_HAS_ORIG);
    wr_be16(out_buf + 3, wall_msg_id);
    out_buf[5] = stored_pkt[5]; /* seq */
    out_buf[6] = stored_pkt[6]; /* total */
    wr_be32(out_buf + 7, wall_node_num);
    memcpy(out_buf + 11, stored_pkt + WALL_PM_HDR_BYTES, stored_len - WALL_PM_HDR_BYTES);
    return stored_len + 4u;
}

uint32_t pm_wall_used_bytes(const pm_wall_t *w)
{
    if (!w || !w->io.seg_size) return 0u;
    return w->io.seg_size(w->io.ctx, 0u) + w->io.seg_size(w->io.ctx, 1u);
}
