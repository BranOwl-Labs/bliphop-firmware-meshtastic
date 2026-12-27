/**
 * PictoMesh v1 Zero-Malloc Static-Slot Multi-Packet Reassembler
 *
 * Features:
 * - Fixed 2-slot static pool (no malloc, no heap fragmentation on nRF52840)
 * - Shared 4 KB compressed Mini-JBIG buffer with exact per-byte coverage bitmap
 *   (handles out-of-order RASTER_CHUNK before RASTER_START cleanly)
 * - Strict C-1 relay trust gate, C-2 bounds caps, C-4 totalPackets guard, C-16 CANCEL
 * - Preserves exact (seq, tlv_index) Z-order and per-packet stateful color/brush inheritance
 * - Exposes pm_reasm_missing_seqs() so future firmware NACK TX plugs in cleanly
 */
#ifndef PM_REASM_H
#define PM_REASM_H

#include "pm_types.h"
#include "pm_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t  seq;
    uint8_t  tlv_index;
    uint8_t  opcode;
    uint8_t  data_len;
    uint16_t arena_offset;
    uint16_t active_color565;
    uint8_t  active_brush_style;
    uint8_t  frame_index;
} pm_stored_tlv_t;

typedef struct {
    bool     in_use;
    int8_t   owner_slot;        /* 0..PM_REASM_SLOTS-1 */
    uint8_t  raster_id;
    uint8_t  frame_index;       /* Frame index (0..3); Frame 0 always takes priority */
    bool     header_received;
    bool     too_large;         /* true if total_bytes > PM_RASTER_BUF_BYTES */
    pm_raster_header_t header;
    uint16_t received_bytes;
    uint8_t  bytes[PM_RASTER_BUF_BYTES];
    uint8_t  cov_bits[PM_RASTER_BUF_BYTES / 8u]; /* Exact 1-bit-per-byte coverage */
} pm_raster_pool_t;

typedef struct {
    bool     active;
    uint8_t  channel;
    bool     is_direct;
    uint32_t sender_node_num;
    uint16_t msg_id;
    uint8_t  total_packets;
    uint8_t  received_count;
    uint8_t  seq_mask[32];      /* 256-bit mask for seq 0..254 */
    bool     is_canceled;
    bool     has_meta;
    bool     has_base_ref;      /* OP_BASE_REF (0x0D): cross-message delta remix */
    pm_canvas_meta_t meta;

    bool     has_audio;
    uint16_t audio_duration_ms;
    bool     has_transcript;
    char     transcript[PM_TRANSCRIPT_MAX + 1];

    uint8_t  max_frame_index;
    bool     tlv_overflow;

    uint16_t tlv_count;
    uint16_t tlv_arena_used;
    pm_stored_tlv_t tlvs[PM_SLOT_MAX_TLV_RECORDS];
    uint8_t  tlv_arena[PM_SLOT_TLV_ARENA_BYTES];

    uint32_t generation;
    uint32_t last_rx_ms;
} pm_reasm_slot_t;

typedef struct {
    pm_reasm_slot_t  slots[PM_REASM_SLOTS];
    pm_raster_pool_t raster;
    uint32_t         next_generation;
    int8_t           latest_slot; /* -1 if none */
} pm_reasm_t;

typedef struct {
    pm_status_t status;
    int8_t      slot_index;     /* -1 if ignored/error */
    bool        is_new_message;
    bool        is_complete;
    bool        is_canceled;
    bool        is_duplicate;
    bool        raster_completed;
} pm_ingest_result_t;

/** Initializes/clears the entire reassembler state. */
void pm_reasm_init(pm_reasm_t *r);

/**
 * Ingests a raw Meshtastic PRIVATE_APP payload packet.
 *
 * @param r                   Reassembler instance
 * @param scratch             Shared 10.2 KB scratch union (used for inflate if deflated==1)
 * @param pkt_bytes           Raw wire payload bytes
 * @param pkt_len             Payload length
 * @param transport_from      Meshtastic MeshPacket.from 32-bit node ID
 * @param channel             Meshtastic channel index (0..7)
 * @param is_private_channel  True if channel uses a non-default private PSK (for C-1 relay gate)
 * @param now_ms              Monotonic millisecond timestamp
 */
pm_ingest_result_t pm_reasm_ingest(
    pm_reasm_t *r,
    pm_scratch_t *scratch,
    const uint8_t *pkt_bytes,
    size_t pkt_len,
    uint32_t transport_from,
    uint8_t channel,
    bool is_private_channel,
    uint32_t now_ms
);

/** Returns the most recently updated active slot, or NULL if none. */
const pm_reasm_slot_t *pm_reasm_latest(const pm_reasm_t *r);

/** Returns true if all expected packets (0..total-1) have arrived. */
bool pm_reasm_slot_is_complete(const pm_reasm_slot_t *slot);

/** Returns true if the shared raster pool belongs to [slot_index] and is fully assembled. */
bool pm_reasm_raster_ready(const pm_reasm_t *r, int8_t slot_index, uint8_t raster_id);

/**
 * Populates missing seq indices (0..total-1) into [out_seqs] for future NACK support.
 * Returns number of missing seqs written (capped at max_out).
 */
uint8_t pm_reasm_missing_seqs(
    const pm_reasm_slot_t *slot,
    uint8_t *out_seqs,
    uint8_t max_out
);

#ifdef __cplusplus
}
#endif

#endif /* PM_REASM_H */
