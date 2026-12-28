/**
 * PictoMesh v1 Radio-Side DM Chunk Tracker & Receipt Codecs (Phase 3)
 *
 * Pure C99, zero malloc, < 256 B static RAM.
 */
#include "pm_dm_ack.h"

#include <string.h>

static bool time_reached(uint32_t now_ms, uint32_t due_ms)
{
    return (int32_t)(now_ms - due_ms) >= 0;
}

static bool bit_is_set(const pm_dm_track_entry_t *e, uint8_t seq)
{
    if (seq < 32u) {
        return (e->received_lo & (1UL << seq)) != 0u;
    }
    if (seq < 64u) {
        return (e->received_hi & (1UL << (seq - 32u))) != 0u;
    }
    return false;
}

static void bit_set(pm_dm_track_entry_t *e, uint8_t seq)
{
    if (seq < 32u) {
        e->received_lo |= (1UL << seq);
    } else if (seq < 64u) {
        e->received_hi |= (1UL << (seq - 32u));
    }
}

static bool entry_is_complete(const pm_dm_track_entry_t *e)
{
    if (e->total == 0u || e->total > PM_DM_MAX_PACKETS) return false;
    if (e->total <= 32u) {
        const uint32_t mask_lo = (e->total == 32u) ? 0xFFFFFFFFUL : ((1UL << e->total) - 1UL);
        return (e->received_lo & mask_lo) == mask_lo;
    }
    const uint8_t hi_bits = (uint8_t)(e->total - 32u);
    const uint32_t mask_hi = (hi_bits == 32u) ? 0xFFFFFFFFUL : ((1UL << hi_bits) - 1UL);
    return (e->received_lo == 0xFFFFFFFFUL) && ((e->received_hi & mask_hi) == mask_hi);
}

static uint8_t collect_missing(const pm_dm_track_entry_t *e, uint8_t *out_seqs)
{
    uint8_t count = 0u;
    for (uint8_t s = 0u; s < e->total && s < PM_DM_MAX_PACKETS; s++) {
        if (!bit_is_set(e, s)) {
            if (out_seqs) out_seqs[count] = s;
            count++;
        }
    }
    return count;
}

static pm_dm_track_entry_t *find_or_alloc_slot(
    pm_dm_tracker_t *tr,
    uint32_t sender_node_num,
    uint16_t msg_id,
    uint8_t total,
    uint32_t now_ms
)
{
    pm_dm_track_entry_t *empty = NULL;
    pm_dm_track_entry_t *oldest = &tr->slots[0];
    uint32_t oldest_age = 0u;

    for (uint8_t i = 0u; i < PM_DM_TRACKER_SLOTS; i++) {
        pm_dm_track_entry_t *e = &tr->slots[i];
        if ((e->flags & PM_DM_F_ACTIVE) != 0u) {
            if (e->sender_node_num == sender_node_num && e->msg_id == msg_id) {
                if (e->total == total) {
                    return e;
                }
                /* Same (sender, msgId) with different total -> reset cleanly */
                memset(e, 0, sizeof(*e));
                return e;
            }
            const uint32_t age = (uint32_t)(now_ms - e->last_rx_ms);
            if (age >= PM_DM_ENTRY_EXPIRE_MS) {
                memset(e, 0, sizeof(*e));
                if (!empty) empty = e;
            } else if (!empty && age >= oldest_age) {
                oldest_age = age;
                oldest = e;
            }
        } else if (!empty) {
            empty = e;
        }
    }

    pm_dm_track_entry_t *chosen = empty ? empty : oldest;
    memset(chosen, 0, sizeof(*chosen));
    return chosen;
}

void pm_dm_tracker_init(pm_dm_tracker_t *tr)
{
    if (!tr) return;
    memset(tr, 0, sizeof(*tr));
}

bool pm_dm_tracker_observe_chunk(
    pm_dm_tracker_t *tr,
    uint32_t sender_node_num,
    uint8_t channel,
    uint16_t msg_id,
    uint8_t seq,
    uint8_t total,
    bool via_burst,
    bool rx_want_ack,
    bool bliphop_client_connected,
    uint32_t now_ms
)
{
    if (!tr || sender_node_num == 0u || msg_id == 0u || total == 0u || total > PM_DM_MAX_PACKETS || seq >= total) {
        return false;
    }

    pm_dm_track_entry_t *e = find_or_alloc_slot(tr, sender_node_num, msg_id, total, now_ms);
    if ((e->flags & PM_DM_F_ACTIVE) == 0u) {
        e->flags = PM_DM_F_ACTIVE;
        e->sender_node_num = sender_node_num;
        e->msg_id = msg_id;
        e->total = total;
    }
    e->channel = channel;
    e->last_rx_ms = now_ms;
    if (via_burst) {
        e->flags |= PM_DM_F_VIA_BURST;
    }
    if (seq == (uint8_t)(total - 1u)) {
        e->flags |= PM_DM_F_SAW_LAST_SEQ;
    }

    const bool was_already_complete = entry_is_complete(e);
    bit_set(e, seq);

    if (entry_is_complete(e)) {
        if (bliphop_client_connected) {
            /* Phone BlipHop app handles genuine 0x01 complete App ACK; firmware stays silent. */
            e->flags |= PM_DM_F_COMPLETE_ACKED;
            e->flags &= (uint8_t)(~PM_DM_F_PENDING_ACTION);
            return false;
        }
        if ((e->flags & PM_DM_F_COMPLETE_ACKED) != 0u) {
            return false;
        }
        /* For 1-pkt home-slot DMs with want_ack=true, Meshtastic Layer-1 ROUTING_APP ACK
         * already confirms radio delivery with zero extra LoRa packet. */
        if (total == 1u && rx_want_ack && !via_burst) {
            e->flags |= PM_DM_F_COMPLETE_ACKED;
            e->flags &= (uint8_t)(~PM_DM_F_PENDING_ACTION);
            return false;
        }
        /* Avoid re-arming if already complete and pending */
        if (was_already_complete && (e->flags & PM_DM_F_PENDING_ACTION) != 0u) {
            return true;
        }
        const uint32_t delay_ms = via_burst
            ? PM_DM_BURST_FALLBACK_MS
            : (rx_want_ack ? PM_DM_COALESCE_WANT_ACK_MS : PM_DM_COALESCE_NO_ACK_MS);
        e->action_due_ms = now_ms + delay_ms;
        e->flags |= PM_DM_F_PENDING_ACTION;
        return true;
    }

    /* Incomplete multi-packet DM (total >= 2). */
    const bool is_burst_entry = (e->flags & PM_DM_F_VIA_BURST) != 0u;
    if (bliphop_client_connected && !is_burst_entry) {
        /* On LongFast/home slot with a connected BlipHop phone, let the phone drive EXT_DM_ACK. */
        e->flags &= (uint8_t)(~PM_DM_F_PENDING_ACTION);
        return false;
    }
    if (e->nack_count >= PM_DM_MAX_NACK_RETRIES) {
        e->flags &= (uint8_t)(~PM_DM_F_PENDING_ACTION);
        return false;
    }

    uint32_t delay_ms;
    if (is_burst_entry) {
        delay_ms = ((e->flags & PM_DM_F_SAW_LAST_SEQ) != 0u) ? PM_DM_BURST_FALLBACK_MS : PM_DM_BURST_IDLE_MS;
    } else if (seq == (uint8_t)(total - 1u)) {
        delay_ms = rx_want_ack ? PM_DM_COALESCE_WANT_ACK_MS : PM_DM_COALESCE_NO_ACK_MS;
    } else if ((e->flags & PM_DM_F_SAW_LAST_SEQ) != 0u) {
        /* Repair chunk arrived after last seq, but additional chunks are still missing: coalesce briefly. */
        delay_ms = PM_DM_REPAIR_WAIT_MS;
    } else {
        /* Still mid-burst on home slot: arm idle timeout in case seq == total - 1 itself drops. */
        delay_ms = PM_DM_IDLE_NACK_MS;
    }

    e->action_due_ms = now_ms + delay_ms;
    e->flags |= PM_DM_F_PENDING_ACTION;
    return true;
}

static bool build_entry_action(
    pm_dm_track_entry_t *e,
    bool bliphop_client_connected,
    bool allow_burst_nack_when_connected,
    pm_dm_action_t *action_out
)
{
    if (!e || !action_out) return false;
    memset(action_out, 0, sizeof(*action_out));

    const bool via_burst = (e->flags & PM_DM_F_VIA_BURST) != 0u;
    if (entry_is_complete(e)) {
        e->flags &= (uint8_t)(~PM_DM_F_PENDING_ACTION);
        if (bliphop_client_connected || (e->flags & PM_DM_F_COMPLETE_ACKED) != 0u) {
            e->flags |= PM_DM_F_COMPLETE_ACKED;
            return false;
        }
        e->flags |= PM_DM_F_COMPLETE_ACKED;
        action_out->kind = PM_DM_ACTION_SEND_RADIO_ACK;
        action_out->to_node = e->sender_node_num;
        action_out->msg_id = e->msg_id;
        action_out->channel = e->channel;
        action_out->via_burst = via_burst;
        action_out->flags = via_burst ? PM_DM_RADIO_ACK_FLAG_BURST : 0u;
        action_out->missing_count = 0u;
        return true;
    }

    /* Incomplete: emit partial NACK (0x01, missingCount >= 1) if permitted and under retry cap */
    e->flags &= (uint8_t)(~PM_DM_F_PENDING_ACTION);
    if (e->nack_count >= PM_DM_MAX_NACK_RETRIES) {
        return false;
    }
    if (bliphop_client_connected && !(via_burst && allow_burst_nack_when_connected)) {
        return false;
    }

    const uint8_t missing = collect_missing(e, action_out->missing_seqs);
    if (missing == 0u) {
        return false;
    }

    e->nack_count++;
    action_out->kind = PM_DM_ACTION_SEND_NACK;
    action_out->to_node = e->sender_node_num;
    action_out->msg_id = e->msg_id;
    action_out->channel = e->channel;
    action_out->via_burst = via_burst;
    action_out->flags = 0u;
    action_out->missing_count = missing;
    return true;
}

bool pm_dm_tracker_on_burst_done(
    pm_dm_tracker_t *tr,
    uint32_t sender_node_num,
    uint16_t msg_id,
    bool bliphop_client_connected,
    uint32_t now_ms,
    pm_dm_action_t *action_out
)
{
    if (!tr || !action_out || sender_node_num == 0u || msg_id == 0u) return false;
    (void)now_ms;

    for (uint8_t i = 0u; i < PM_DM_TRACKER_SLOTS; i++) {
        pm_dm_track_entry_t *e = &tr->slots[i];
        if ((e->flags & PM_DM_F_ACTIVE) != 0u &&
            e->sender_node_num == sender_node_num &&
            e->msg_id == msg_id) {
            e->flags |= PM_DM_F_VIA_BURST;
            return build_entry_action(e, bliphop_client_connected, true, action_out);
        }
    }
    return false;
}

bool pm_dm_tracker_poll(
    pm_dm_tracker_t *tr,
    bool bliphop_client_connected,
    bool suppress_burst_tx,
    uint32_t now_ms,
    pm_dm_action_t *action_out,
    uint32_t *next_delay_ms_out,
    bool *burst_needs_ack_tail_out
)
{
    if (next_delay_ms_out) *next_delay_ms_out = 0u;
    if (burst_needs_ack_tail_out) *burst_needs_ack_tail_out = false;
    if (!tr || !action_out) return false;

    bool emitted = false;
    uint32_t min_delay = 0u;

    for (uint8_t i = 0u; i < PM_DM_TRACKER_SLOTS; i++) {
        pm_dm_track_entry_t *e = &tr->slots[i];
        if ((e->flags & PM_DM_F_ACTIVE) == 0u) continue;

        if ((uint32_t)(now_ms - e->last_rx_ms) >= PM_DM_ENTRY_EXPIRE_MS) {
            memset(e, 0, sizeof(*e));
            continue;
        }

        if ((e->flags & PM_DM_F_PENDING_ACTION) == 0u) continue;

        const bool is_burst = (e->flags & PM_DM_F_VIA_BURST) != 0u;
        if (time_reached(now_ms, e->action_due_ms)) {
            if (is_burst && suppress_burst_tx) {
                /* Wait for caller to enter BURST_RX_ACK_TAIL before transmitting on fast slot */
                if (burst_needs_ack_tail_out) *burst_needs_ack_tail_out = true;
                if (min_delay == 0u || 50u < min_delay) min_delay = 50u;
                continue;
            }
            if (!emitted) {
                if (build_entry_action(e, bliphop_client_connected, true, action_out)) {
                    emitted = true;
                }
            } else {
                /* Another action is also due -> re-poll promptly */
                min_delay = 50u;
            }
        } else {
            const uint32_t rem = (uint32_t)(e->action_due_ms - now_ms);
            if (min_delay == 0u || rem < min_delay) {
                min_delay = rem;
            }
        }
    }

    if (next_delay_ms_out) {
        *next_delay_ms_out = min_delay;
    }
    return emitted;
}

size_t pm_dm_encode_nack(
    uint16_t target_msg_id,
    const uint8_t *missing_seqs,
    uint8_t missing_count,
    uint8_t *out_buf,
    size_t out_cap
)
{
    /* HARD INVARIANT: missing_count MUST be >= 1 so firmware can NEVER forge an App ACK! */
    if (!out_buf || !missing_seqs || target_msg_id == 0u ||
        missing_count == 0u || missing_count > PM_DM_MAX_PACKETS) {
        return 0u;
    }
    const size_t total_len = 9u + (size_t)missing_count;
    if (out_cap < total_len) return 0u;

    out_buf[0] = PM_MAGIC_0;
    out_buf[1] = PM_MAGIC_1;
    out_buf[2] = (uint8_t)((PM_PROTOCOL_VERSION << 6) | (PM_PKT_EXT_CONTROL << 3) | PM_FLAG_IS_DIRECT);
    out_buf[3] = (uint8_t)((target_msg_id >> 8) & 0xFFu);
    out_buf[4] = (uint8_t)(target_msg_id & 0xFFu);
    out_buf[5] = 0u;
    out_buf[6] = 1u;
    out_buf[7] = PM_EXT_SUBTYPE_DM_ACK;
    out_buf[8] = missing_count;
    memcpy(out_buf + 9u, missing_seqs, missing_count);
    return total_len;
}

size_t pm_dm_encode_radio_ack(
    uint16_t target_msg_id,
    uint8_t flags,
    uint8_t *out_buf,
    size_t out_cap
)
{
    if (!out_buf || target_msg_id == 0u || out_cap < 9u) {
        return 0u;
    }

    out_buf[0] = PM_MAGIC_0;
    out_buf[1] = PM_MAGIC_1;
    out_buf[2] = (uint8_t)((PM_PROTOCOL_VERSION << 6) | (PM_PKT_EXT_CONTROL << 3) | PM_FLAG_IS_DIRECT);
    out_buf[3] = (uint8_t)((target_msg_id >> 8) & 0xFFu);
    out_buf[4] = (uint8_t)(target_msg_id & 0xFFu);
    out_buf[5] = 0u;
    out_buf[6] = 1u;
    out_buf[7] = PM_EXT_SUBTYPE_DM_RADIO_ACK;
    out_buf[8] = flags;
    return 9u;
}
