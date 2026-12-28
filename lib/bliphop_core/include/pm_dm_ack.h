/**
 * PictoMesh v1 Radio-Side DM Chunk Tracker & Receipt Codecs (Phase 3)
 *
 * Pure C99, zero dynamic memory allocation (224 B static RAM for 8 concurrent DMs),
 * bit-exact with core-protocol PictoWire.kt:
 *   - Partial NACK:  EXT_SUBTYPE_DM_ACK (0x01) with missingCount >= 1 (NEVER 0!)
 *   - Complete ACK:  EXT_SUBTYPE_DM_RADIO_ACK (0x13) when no BlipHop phone is connected
 *
 * Security / Honesty Invariant:
 *   Firmware MUST NEVER impersonate a BlipHop App ACK (0x01 with missingCount == 0).
 *   pm_dm_encode_nack() strictly rejects missing_count == 0.
 */
#ifndef PM_DM_ACK_H
#define PM_DM_ACK_H

#include "pm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PM_EXT_SUBTYPE_DM_ACK         0x01u
#define PM_EXT_SUBTYPE_DM_RADIO_ACK   0x13u

#define PM_DM_RADIO_ACK_FLAG_BURST    0x01u

#define PM_DM_TRACKER_SLOTS           8u
#define PM_DM_MAX_PACKETS             64u
#define PM_DM_MAX_NACK_RETRIES        2u

#define PM_DM_COALESCE_WANT_ACK_MS    450u
#define PM_DM_COALESCE_NO_ACK_MS      150u
#define PM_DM_REPAIR_WAIT_MS          2500u
#define PM_DM_IDLE_NACK_MS            5500u
#define PM_DM_BURST_FALLBACK_MS       250u
#define PM_DM_BURST_IDLE_MS           900u
#define PM_DM_ENTRY_EXPIRE_MS         120000u

/* Entry flag bits */
#define PM_DM_F_ACTIVE                0x01u
#define PM_DM_F_COMPLETE_ACKED        0x02u
#define PM_DM_F_VIA_BURST             0x04u
#define PM_DM_F_PENDING_ACTION        0x08u
#define PM_DM_F_SAW_LAST_SEQ          0x10u

/* 28 bytes per entry (4-byte aligned, split 64-bit bitmap) -> 224 B total for 8 slots */
typedef struct {
    uint32_t received_lo;
    uint32_t received_hi;
    uint32_t sender_node_num;
    uint32_t last_rx_ms;
    uint32_t action_due_ms;
    uint16_t msg_id;
    uint8_t  total;
    uint8_t  channel;
    uint8_t  nack_count;
    uint8_t  flags;
} pm_dm_track_entry_t;

typedef struct {
    pm_dm_track_entry_t slots[PM_DM_TRACKER_SLOTS];
} pm_dm_tracker_t;

typedef enum {
    PM_DM_ACTION_NONE = 0,
    PM_DM_ACTION_SEND_NACK = 1,
    PM_DM_ACTION_SEND_RADIO_ACK = 2
} pm_dm_action_kind_t;

typedef struct {
    pm_dm_action_kind_t kind;
    uint32_t            to_node;
    uint16_t            msg_id;
    uint8_t             channel;
    uint8_t             flags;
    bool                via_burst;
    uint8_t             missing_count;
    uint8_t             missing_seqs[PM_DM_MAX_PACKETS];
} pm_dm_action_t;

/** Zeroes all tracker slots. */
void pm_dm_tracker_init(pm_dm_tracker_t *tr);

/**
 * Observes a valid incoming PKI-encrypted CANVAS_DATA DM chunk (pktType=0, isDirect=1).
 * Returns true if a deferred NACK or RADIO_ONLY ACK timer is now scheduled/updated.
 */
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
);

/**
 * Called immediately when BURST_OFFER(DONE) arrives for (sender_node_num, msg_id)
 * and the radio enters BURST_RX_ACK_TAIL.
 *
 * - If chunks are missing (even when a BlipHop phone IS connected): populates
 *   PM_DM_ACTION_SEND_NACK for instant fast-slot rescue and returns true.
 * - If all chunks are present and NO BlipHop phone is connected: populates
 *   PM_DM_ACTION_SEND_RADIO_ACK (0x13) and returns true.
 * - Otherwise returns false (lets the connected BlipHop phone emit genuine 0x01 ACK).
 */
bool pm_dm_tracker_on_burst_done(
    pm_dm_tracker_t *tr,
    uint32_t sender_node_num,
    uint16_t msg_id,
    bool bliphop_client_connected,
    uint32_t now_ms,
    pm_dm_action_t *action_out
);

/**
 * Polls scheduled timers and emits at most one ready action per call.
 *
 * Sets *next_delay_ms_out to the shortest remaining delay (or 0 if no timers pending,
 * meaning caller can sleep indefinitely). While [suppress_burst_tx] is true
 * (e.g. BURST_RX_ACTIVE), burst-tagged entries will not fire yet unless their
 * fallback timer expired (signaled via *burst_needs_ack_tail_out if non-NULL).
 */
bool pm_dm_tracker_poll(
    pm_dm_tracker_t *tr,
    bool bliphop_client_connected,
    bool suppress_burst_tx,
    uint32_t now_ms,
    pm_dm_action_t *action_out,
    uint32_t *next_delay_ms_out,
    bool *burst_needs_ack_tail_out
);

/**
 * Encodes EXT_SUBTYPE_DM_ACK (0x01) partial NACK (9 + missing_count bytes).
 * Strictly rejects missing_count == 0 so firmware can NEVER forge an App ACK.
 * Returns encoded byte length, or 0 on invalid arguments / insufficient buffer.
 */
size_t pm_dm_encode_nack(
    uint16_t target_msg_id,
    const uint8_t *missing_seqs,
    uint8_t missing_count,
    uint8_t *out_buf,
    size_t out_cap
);

/**
 * Encodes EXT_SUBTYPE_DM_RADIO_ACK (0x13) radio-only receipt (9 bytes).
 * Returns 9 on success, or 0 on invalid arguments / insufficient buffer.
 */
size_t pm_dm_encode_radio_ack(
    uint16_t target_msg_id,
    uint8_t flags,
    uint8_t *out_buf,
    size_t out_cap
);

#ifdef __cplusplus
}
#endif

#endif /* PM_DM_ACK_H */
