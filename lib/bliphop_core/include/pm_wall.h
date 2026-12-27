/**
 * BlipHop Doodle Wall — Portable Board-Agnostic C99 Core (Zero malloc)
 *
 * Implements a wear-leveled 2-segment FIFO flash ring cache, multi-packet
 * fragment stager (1..4 packets "small ink well"), deduplication LRU,
 * per-sender reply cooldown, and loop-proof replay packet builder.
 *
 * Zero Meshtastic, Arduino, display, or rendering dependencies — runs identically
 * on nRF52840 (MeshPocket, T1000-E, RAK4631), ESP32-S3 (Heltec V3, T-Beam,
 * Station G2), RP2040, and desktop C99 host unit tests.
 */
#ifndef PM_WALL_H
#define PM_WALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_WALL_MAX_PKTS_PER_ENTRY  4u
#define PM_WALL_MAX_PKT_BYTES       220u   /* +4B orig_sender on replay <= 224B (Meshtastic max 233B) */
#define PM_WALL_MAX_REPLAY_PKT_BYTES (PM_WALL_MAX_PKT_BYTES + 4u)
#define PM_WALL_STAGE_SLOTS         3u
#define PM_WALL_STAGE_TTL_MS        45000u
#define PM_WALL_DEDUP_CAP           32u
#define PM_WALL_COOLDOWN_CAP        16u
#define PM_WALL_INDEX_CAP           128u   /* 128 x 16 B = 2 KB RAM */
#define PM_WALL_MAX_REPLY_ENTRIES   3u
#define PM_WALL_DEFAULT_REPLY_COUNT 2u
#define PM_WALL_DEFAULT_COOLDOWN_MS 90000u /* 90 seconds per-sender swap cooldown */
#define PM_WALL_DEFAULT_MIN_REPLY_AGE_MS (10u * 60u * 1000u) /* 10 min time-capsule delay before replaying to new visitors */
#define PM_WALL_MAX_SAME_AUTHOR_RECENT 4u  /* Max 1 post per author in newest 4 slots */

#define PM_WALL_RECORD_MAGIC_0      0x44u  /* 'D' */
#define PM_WALL_RECORD_MAGIC_1      0x57u  /* 'W' */
#define PM_WALL_RECORD_HDR_BYTES    20u

typedef enum {
    PM_WALL_INGEST_IGNORED = 0,       /* Not a valid/eligible wall packet (e.g. replay/direct/>4 pkts/dup) */
    PM_WALL_INGEST_STAGED = 1,        /* Partial fragment accepted into RAM staging slot */
    PM_WALL_INGEST_COMMITTED = 2,     /* Complete 1..4 pkt doodle persisted to ring */
    PM_WALL_INGEST_RATE_LIMITED = 3,  /* Complete doodle ignored due to recent same-author spam cap */
    PM_WALL_INGEST_IO_ERROR = -1      /* Flash write failure */
} pm_wall_ingest_status_t;

/** Abstract 2-segment storage backend (LittleFS on firmware, RAM/file in desktop tests). */
typedef struct {
    void *ctx;
    /** Returns current byte size of segment [seg_id] (0 or 1), or 0 if absent. */
    uint32_t (*seg_size)(void *ctx, uint8_t seg_id);
    /** Reads [len] bytes from segment [seg_id] at [offset] into [out]. Returns bytes read. */
    size_t (*seg_read)(void *ctx, uint8_t seg_id, uint32_t offset, uint8_t *out, size_t len);
    /** Appends [len] bytes to end of segment [seg_id]. Returns true on full write. */
    bool (*seg_append)(void *ctx, uint8_t seg_id, const uint8_t *data, size_t len);
    /** Truncates / removes segment [seg_id] back to 0 bytes. Returns true on success. */
    bool (*seg_clear)(void *ctx, uint8_t seg_id);
} pm_wall_storage_t;

/** Complete doodle record loaded from or written to the flash ring. */
typedef struct {
    uint32_t wall_seq;
    uint32_t orig_sender;
    uint32_t rx_epoch_sec;
    uint16_t orig_msg_id;
    uint8_t  pkt_count;
    uint8_t  flags;
    uint8_t  pkt_lens[PM_WALL_MAX_PKTS_PER_ENTRY];
    uint8_t  pkts[PM_WALL_MAX_PKTS_PER_ENTRY][PM_WALL_MAX_PKT_BYTES];
} pm_wall_entry_t;

/** Compact RAM index entry pointing into a flash segment (28 B). */
typedef struct {
    uint32_t wall_seq;
    uint32_t orig_sender;
    uint32_t rx_epoch_sec; /* F6: Time-bound repeat-author anti-spam check */
    uint32_t rx_uptime_ms; /* Monotonic millis() at commit for 10-min time-capsule maturity */
    uint32_t offset;
    uint16_t record_bytes;
    uint8_t  seg_id;
    uint8_t  pkt_count;
    bool     has_rx_uptime;
} pm_wall_index_entry_t;

typedef struct {
    bool     in_use;
    uint32_t sender;
    uint16_t msg_id;
    uint8_t  total;
    uint8_t  rx_mask; /* Bits 0..3 */
    uint32_t last_rx_ms;
    uint8_t  pkt_lens[PM_WALL_MAX_PKTS_PER_ENTRY];
    uint8_t  pkts[PM_WALL_MAX_PKTS_PER_ENTRY][PM_WALL_MAX_PKT_BYTES];
} pm_wall_stage_slot_t;

typedef struct {
    uint32_t sender;
    uint16_t msg_id;
    uint16_t reserved;
} pm_wall_dedup_item_t;

typedef struct {
    uint32_t sender;
    uint32_t last_reply_ms;
    bool     used;
} pm_wall_cooldown_item_t;

typedef struct {
    pm_wall_storage_t       io;
    uint32_t                seg_max_bytes; /* Max bytes per segment (total budget = 2 * seg_max_bytes) */
    uint8_t                 active_seg;    /* 0 or 1 */
    uint32_t                active_size;
    uint32_t                next_wall_seq;
    uint32_t                total_swaps_served;
    uint32_t                reply_cooldown_ms;
    uint32_t                min_reply_age_ms; /* Default 10 min: don't echo a friend's just-drawn sketch */
    uint8_t                 reply_count;   /* Default 2 (1..3) */

    pm_wall_index_entry_t   index[PM_WALL_INDEX_CAP];
    uint16_t                index_count;   /* Ordered oldest [0] -> newest [index_count - 1] */

    pm_wall_stage_slot_t    stage[PM_WALL_STAGE_SLOTS];
    pm_wall_dedup_item_t    dedup[PM_WALL_DEDUP_CAP];
    uint8_t                 dedup_cursor;
    pm_wall_cooldown_item_t cooldowns[PM_WALL_COOLDOWN_CAP];
    uint8_t                 cooldown_cursor;
    uint32_t                prng_state;
    uint8_t                 inflate_buf[2048]; /* Scratch buffer for inspecting deflated wall packets (zero stack) */
} pm_wall_t;

/** Initializes wall state and scans existing flash segments into the RAM index. */
void pm_wall_init(pm_wall_t *w, const pm_wall_storage_t *io, uint32_t total_flash_budget_bytes);

/** Clears both flash segments and resets the RAM index. */
void pm_wall_clear(pm_wall_t *w);

/**
 * Ingests one raw PRIVATE_APP payload received on the BlipHopWall broadcast channel.
 *
 * Enforces:
 *   - Valid PM v1 CANVAS_DATA packet
 *   - Rejects direct DMs, packets with PM_FLAG_HAS_ORIG_SENDER (prevents wall-to-wall loops),
 *     packets with total > 4 ("small ink well"), and uncompressed raster/audio opcodes
 *   - Deduplicates LoRa retransmissions via (sender, msg_id) LRU
 *   - Commits to the 2-segment FIFO flash ring only when all 0..total-1 fragments arrive
 *
 * If committed and the sender is not on cooldown, [*should_reply_out] is set to true.
 */
pm_wall_ingest_status_t pm_wall_ingest_packet(
    pm_wall_t *w,
    uint32_t sender_node_num,
    const uint8_t *pkt_bytes,
    size_t pkt_len,
    uint32_t now_ms,
    uint32_t rx_epoch_sec,
    bool *should_reply_out
);

/**
 * Selects up to [max_out] (clamped to PM_WALL_MAX_REPLY_ENTRIES) cached doodles
 * to send back to [requester_node_num], excluding entries authored by [requester_node_num].
 * Strategy: 1 newest non-self doodle + remaining slots sampled from older distinct authors.
 * Marks [requester_node_num] on reply cooldown if at least 1 entry is returned.
 * Returns number of entries selected (indices into w->index[]).
 */
size_t pm_wall_select_replies(
    pm_wall_t *w,
    uint32_t requester_node_num,
    uint32_t now_ms,
    uint16_t *index_slots_out,
    size_t max_out
);

/** Loads a full cached entry by RAM index slot [index_slot] from flash storage. */
bool pm_wall_load_entry(const pm_wall_t *w, uint16_t index_slot, pm_wall_entry_t *out);

/**
 * Builds a loop-proof over-the-air replay packet from a stored raw PM packet:
 *   - Replaces msg_id with a unique monotonic wall_msg_id (1..65535) derived from wall_seq
 *   - Sets PM_FLAG_HAS_ORIG_SENDER (0x04) with orig_sender = wall_node_num
 *     (accepted by all BlipHop/InkHUD/RG34XX clients on public channels because
 *      orig_sender == transport_from, while ignored by all other Doodle Wall nodes!)
 * Returns output byte length (in_len + 4), or 0 on error.
 */
size_t pm_wall_build_replay_pkt(
    const uint8_t *stored_pkt,
    size_t stored_len,
    uint32_t wall_node_num,
    uint32_t wall_seq,
    uint8_t *out_buf,
    size_t out_cap
);

/** Returns total bytes currently occupied across both flash segments. */
uint32_t pm_wall_used_bytes(const pm_wall_t *w);

#ifdef __cplusplus
}
#endif

#endif /* PM_WALL_H */
