/**
 * Host C99 Unit Tests for BlipHop Doodle Wall Core (pm_wall.c)
 * Also cross-verifies replay packets against pm_reasm_ingest() on a public channel!
 */
#include "pm_wall.h"
#include "pm_reasm.h"
#include "pm_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (cond) {                                                        \
            g_pass++;                                                      \
        } else {                                                           \
            g_fail++;                                                      \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        }                                                                  \
    } while (0)

typedef struct {
    uint8_t  buf[2][16384];
    uint32_t len[2];
} mem_flash_t;

static uint32_t mem_seg_size(void *ctx, uint8_t seg_id)
{
    mem_flash_t *f = (mem_flash_t *)ctx;
    return (seg_id < 2u) ? f->len[seg_id] : 0u;
}

static size_t mem_seg_read(void *ctx, uint8_t seg_id, uint32_t offset, uint8_t *out, size_t len)
{
    mem_flash_t *f = (mem_flash_t *)ctx;
    if (seg_id >= 2u || offset >= f->len[seg_id]) return 0u;
    size_t avail = f->len[seg_id] - offset;
    if (len > avail) len = avail;
    memcpy(out, f->buf[seg_id] + offset, len);
    return len;
}

static bool mem_seg_append(void *ctx, uint8_t seg_id, const uint8_t *data, size_t len)
{
    mem_flash_t *f = (mem_flash_t *)ctx;
    if (seg_id >= 2u || f->len[seg_id] + len > sizeof(f->buf[0])) return false;
    memcpy(f->buf[seg_id] + f->len[seg_id], data, len);
    f->len[seg_id] += (uint32_t)len;
    return true;
}

static bool mem_seg_clear(void *ctx, uint8_t seg_id)
{
    mem_flash_t *f = (mem_flash_t *)ctx;
    if (seg_id >= 2u) return false;
    f->len[seg_id] = 0u;
    return true;
}

/* Builds a minimal valid uncompressed PM v1 CANVAS_DATA packet with CANVAS_META + TEXT */
static size_t make_doodle_pkt(
    uint16_t msg_id,
    uint8_t seq,
    uint8_t total,
    uint8_t extra_flags,
    uint8_t op,
    const char *label,
    uint8_t *out)
{
    size_t p = 0;
    out[p++] = 0x50u; /* 'P' */
    out[p++] = 0x4Du; /* 'M' */
    out[p++] = (uint8_t)((1u << 6) | (0u << 3) | extra_flags);
    out[p++] = (uint8_t)((msg_id >> 8) & 0xFFu);
    out[p++] = (uint8_t)(msg_id & 0xFFu);
    out[p++] = seq;
    out[p++] = total;

    if (op == PM_OP_TEXT) {
        /* TLV: PM_OP_TEXT (0x04): x, y, flags(0), font(1), text bytes */
        size_t tlen = strlen(label);
        out[p++] = PM_OP_TEXT;
        out[p++] = (uint8_t)(4u + tlen);
        out[p++] = 12u;
        out[p++] = 24u;
        out[p++] = 0u;
        out[p++] = 1u;
        memcpy(out + p, label, tlen);
        p += tlen;
    } else {
        out[p++] = op;
        out[p++] = 4u;
        out[p++] = 1u;
        out[p++] = 2u;
        out[p++] = 3u;
        out[p++] = 4u;
    }
    return p;
}

int main(void)
{
    mem_flash_t flash;
    memset(&flash, 0, sizeof(flash));
    pm_wall_storage_t io = { &flash, mem_seg_size, mem_seg_read, mem_seg_append, mem_seg_clear };

    pm_wall_t *w = (pm_wall_t *)calloc(1, sizeof(pm_wall_t));
    CHECK(w != NULL, "alloc pm_wall_t");
    pm_wall_init(w, &io, 4096u); /* 2 KB per segment to test rotation fast */
    CHECK(w->index_count == 0u, "starts empty");

    uint8_t pkt[220];
    bool should_reply = false;

    /* 2. Reject oversized (>4 packets), direct DM, replay (HAS_ORIG_SENDER), and raster/audio */
    size_t n = make_doodle_pkt(10, 0, 5, 0u, PM_OP_TEXT, "TOO BIG", pkt);
    CHECK(pm_wall_ingest_packet(w, 0x1001u, pkt, n, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "rejects >4 packet drawings");

    n = make_doodle_pkt(11, 0, 1, PM_FLAG_IS_DIRECT, PM_OP_TEXT, "DM", pkt);
    CHECK(pm_wall_ingest_packet(w, 0x1001u, pkt, n, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "rejects direct DMs");

    n = make_doodle_pkt(12, 0, 1, PM_FLAG_HAS_ORIG_SENDER, PM_OP_TEXT, "REPLAY", pkt);
    CHECK(pm_wall_ingest_packet(w, 0x1001u, pkt, n, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "rejects wall replays (loop guard)");

    n = make_doodle_pkt(13, 0, 1, 0u, PM_OP_RASTER_START, "", pkt);
    CHECK(pm_wall_ingest_packet(w, 0x1001u, pkt, n, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "rejects uncompressed raster packets");

    n = make_doodle_pkt(14, 0, 1, 0u, PM_OP_AUDIO_START, "", pkt);
    CHECK(pm_wall_ingest_packet(w, 0x1001u, pkt, n, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "rejects uncompressed audio packets");

    n = make_doodle_pkt(15, 0, 1, 0u, PM_OP_BASE_REF, "", pkt);
    CHECK(pm_wall_ingest_packet(w, 0x1001u, pkt, n, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "rejects uncompressed OP_BASE_REF delta remix packets");

    /* Deflated (RFC 1951 BTYPE=00 stored block) OP_BASE_REF packet must also be rejected */
    {
        uint8_t dpkt[48];
        size_t p = 0u;
        dpkt[p++] = 0x50u; dpkt[p++] = 0x4Du;
        dpkt[p++] = (uint8_t)((1u << 6) | PM_FLAG_DEFLATED);
        dpkt[p++] = 0x00u; dpkt[p++] = 16u; /* msg_id = 16 */
        dpkt[p++] = 0u; dpkt[p++] = 1u;
        /* Stored raw DEFLATE block wrapping a 12-byte OP_BASE_REF TLV */
        const uint16_t raw_len = 12u;
        const uint16_t raw_nlen = (uint16_t)(~raw_len);
        dpkt[p++] = 0x01u; /* BFINAL=1, BTYPE=00 */
        dpkt[p++] = (uint8_t)(raw_len & 0xFFu);
        dpkt[p++] = (uint8_t)((raw_len >> 8) & 0xFFu);
        dpkt[p++] = (uint8_t)(raw_nlen & 0xFFu);
        dpkt[p++] = (uint8_t)((raw_nlen >> 8) & 0xFFu);
        dpkt[p++] = PM_OP_BASE_REF;
        dpkt[p++] = 10u;
        for (int b = 0; b < 10; b++) dpkt[p++] = (uint8_t)(b + 1);
        CHECK(pm_wall_ingest_packet(w, 0x1001u, dpkt, p, 1000u, 1700000000u, &should_reply) == PM_WALL_INGEST_IGNORED,
              "rejects deflated OP_BASE_REF delta remix packets");
    }

    /* Deflated valid text doodle MUST still be accepted cleanly */
    {
        uint8_t dpkt[48];
        size_t p = 0u;
        dpkt[p++] = 0x50u; dpkt[p++] = 0x4Du;
        dpkt[p++] = (uint8_t)((1u << 6) | PM_FLAG_DEFLATED);
        dpkt[p++] = 0x00u; dpkt[p++] = 17u; /* msg_id = 17 */
        dpkt[p++] = 0u; dpkt[p++] = 1u;
        /* Stored raw DEFLATE block wrapping OP_TEXT ("HI", len=6 -> 8 bytes total) */
        const uint16_t raw_len = 8u;
        const uint16_t raw_nlen = (uint16_t)(~raw_len);
        dpkt[p++] = 0x01u;
        dpkt[p++] = (uint8_t)(raw_len & 0xFFu);
        dpkt[p++] = (uint8_t)((raw_len >> 8) & 0xFFu);
        dpkt[p++] = (uint8_t)(raw_nlen & 0xFFu);
        dpkt[p++] = (uint8_t)((raw_nlen >> 8) & 0xFFu);
        dpkt[p++] = PM_OP_TEXT;
        dpkt[p++] = 6u;
        dpkt[p++] = 10u; dpkt[p++] = 20u; dpkt[p++] = 0u; dpkt[p++] = 1u;
        dpkt[p++] = 'H'; dpkt[p++] = 'I';
        CHECK(pm_wall_ingest_packet(w, 0x1002u, dpkt, p, 1100u, 1700000000u, &should_reply) == PM_WALL_INGEST_COMMITTED,
              "accepts valid deflated text doodle");
        /* Clear wall back to empty so subsequent index_count assertions match exactly */
        pm_wall_clear(w);
    }

    /* 3. Out-of-order 3-packet doodle assembly from Alice (0xA11CE001) */
    n = make_doodle_pkt(1, 2, 3, 0u, PM_OP_TEXT, "PART2", pkt);
    CHECK(pm_wall_ingest_packet(w, 0xA11CE001u, pkt, n, 2000u, 1700000001u, &should_reply) == PM_WALL_INGEST_STAGED,
          "stages seq 2/3");
    CHECK(!should_reply, "no reply before complete");

    n = make_doodle_pkt(1, 0, 3, 0u, PM_OP_TEXT, "ALICE!", pkt);
    CHECK(pm_wall_ingest_packet(w, 0xA11CE001u, pkt, n, 2100u, 1700000001u, &should_reply) == PM_WALL_INGEST_STAGED,
          "stages seq 0/3");

    n = make_doodle_pkt(1, 1, 3, 0u, PM_OP_TEXT, "PART1", pkt);
    CHECK(pm_wall_ingest_packet(w, 0xA11CE001u, pkt, n, 2200u, 1700000001u, &should_reply) == PM_WALL_INGEST_COMMITTED,
          "commits when seq 1/3 completes doodle");
    CHECK(w->index_count == 1u, "1 doodle persisted");
    CHECK(should_reply, "eligible to check replies");

    /* Retransmit of Alice msg_id=1 must be deduplicated */
    CHECK(pm_wall_ingest_packet(w, 0xA11CE001u, pkt, n, 2300u, 1700000001u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "deduplicates retransmitted packet");

    /* 4. Add Bob (0xB0B00002), Carol (0xCA000003), Dave (0xDA000004) — all using msg_id=1! */
    uint32_t authors[3] = { 0xB0B00002u, 0xCA000003u, 0xDA000004u };
    const char *names[3] = { "BOB", "CAROL", "DAVE" };
    for (int i = 0; i < 3; i++) {
        n = make_doodle_pkt(1, 0, 1, 0u, PM_OP_TEXT, names[i], pkt);
        CHECK(pm_wall_ingest_packet(w, authors[i], pkt, n, 3000u + (uint32_t)i * 1000u, 1700000010u + (uint32_t)i, &should_reply)
              == PM_WALL_INGEST_COMMITTED, "commits distinct visitor doodle");
    }
    CHECK(w->index_count == 4u, "4 doodles persisted");

    /* 5. Time-capsule maturity check: if Eve posts 5 seconds after Bob/Carol/Dave (< 10 min),
     *    she must NOT receive friends' just-drawn sketches! Once >= 10 min elapses, she gets Dave (newest mature) + 1 older. */
    n = make_doodle_pkt(1, 0, 1, 0u, PM_OP_TEXT, "EVE", pkt);
    CHECK(pm_wall_ingest_packet(w, 0xE7E00005u, pkt, n, 10000u, 1700000050u, &should_reply) == PM_WALL_INGEST_COMMITTED,
          "commits Eve doodle");
    CHECK(should_reply, "Eve eligible to check replies");

    uint16_t picks[3];
    CHECK(pm_wall_select_replies(w, 0xE7E00005u, 10000u, picks, 3u) == 0u,
          "skips sketches < 10 min old so co-located friends don't echo each other");

    /* 10 minutes later (t = 610000 ms), Alice/Bob/Carol/Dave are mature, while Frank's fresh post at 605000 ms is NOT */
    n = make_doodle_pkt(1, 0, 1, 0u, PM_OP_TEXT, "FRANK", pkt);
    CHECK(pm_wall_ingest_packet(w, 0xF4A00006u, pkt, n, 605000u, 1700000650u, &should_reply) == PM_WALL_INGEST_COMMITTED,
          "commits Frank fresh doodle");
    size_t np = pm_wall_select_replies(w, 0xE7E00005u, 610000u, picks, 3u);
    CHECK(np == 2u, "selected default K=2 mature replies after 10 min");
    CHECK(w->index[picks[0]].orig_sender == 0xDA000004u, "first reply is newest MATURE non-self (Dave, skipping fresh Frank)");
    CHECK(w->index[picks[1]].orig_sender != 0xE7E00005u && w->index[picks[1]].orig_sender != 0xDA000004u && w->index[picks[1]].orig_sender != 0xF4A00006u,
          "second reply is distinct older mature author");

    /* Cooldown check: Eve immediately trying again gets 0 replies */
    CHECK(pm_wall_select_replies(w, 0xE7E00005u, 620000u, picks, 3u) == 0u, "cooldown suppresses immediate repeat");

    /* 6. Cross-verify replay packet rewriting against pm_reasm_ingest() on a PUBLIC channel AND loop guard! */
    pm_wall_entry_t entry;
    CHECK(pm_wall_load_entry(w, picks[0], &entry), "loads selected entry from flash");
    CHECK(entry.pkt_count == 1u && entry.orig_sender == 0xDA000004u, "loaded entry matches Dave");

    uint8_t replay[PM_WALL_MAX_REPLAY_PKT_BYTES];
    const uint32_t wall_node = 0x99990001u;
    size_t rlen = pm_wall_build_replay_pkt(entry.pkts[0], entry.pkt_lens[0], wall_node, entry.wall_seq, replay, sizeof(replay));
    CHECK(rlen == entry.pkt_lens[0] + 4u, "replay adds 4-byte wall orig_sender marker");

    /* Another Doodle Wall node MUST ignore this replay (zero ping-pong!) */
    CHECK(pm_wall_ingest_packet(w, wall_node, replay, rlen, 15000u, 1700000060u, &should_reply) == PM_WALL_INGEST_IGNORED,
          "second Doodle Wall node ignores replay packet (zero loop)");

    /* Standard BlipHop/MeshPocket client MUST accept it on a PUBLIC channel (is_private=false)! */
    pm_reasm_t *reasm = (pm_reasm_t *)calloc(1, sizeof(pm_reasm_t));
    pm_scratch_t *scratch = (pm_scratch_t *)calloc(1, sizeof(pm_scratch_t));
    pm_reasm_init(reasm);
    pm_ingest_result_t ires = pm_reasm_ingest(reasm, scratch, replay, rlen, wall_node, 1u, false, 15000u);
    CHECK(ires.status == PM_OK && ires.slot_index >= 0, "pm_reasm_ingest accepts wall replay on PUBLIC channel");
    CHECK(pm_reasm_slot_is_complete(&reasm->slots[ires.slot_index]), "replayed doodle completes cleanly");

    /* Also verify Alice's 3-packet doodle replays cleanly with unique msg_id (no collision with Dave!) */
    pm_wall_entry_t alice_e;
    CHECK(pm_wall_load_entry(w, 0u, &alice_e) && alice_e.pkt_count == 3u, "loads Alice 3-pkt entry");
    for (uint8_t p = 0; p < alice_e.pkt_count; p++) {
        size_t alen = pm_wall_build_replay_pkt(alice_e.pkts[p], alice_e.pkt_lens[p], wall_node, alice_e.wall_seq, replay, sizeof(replay));
        ires = pm_reasm_ingest(reasm, scratch, replay, alen, wall_node, 1u, false, 16000u + p);
        CHECK(ires.status == PM_OK, "Alice 3-pkt replay packet accepted");
    }
    CHECK(pm_reasm_slot_is_complete(&reasm->slots[ires.slot_index]), "Alice 3-pkt replay completes without msg_id collision");

    /* 7. Flash FIFO rotation + simulated reboot reload */
    for (uint32_t k = 0; k < 80u; k++) {
        uint32_t sender = 0x20000000u + k;
        n = make_doodle_pkt((uint16_t)(k + 10u), 0, 1, 0u, PM_OP_TEXT, "HELLO BLIPHOP WALL VISITOR!", pkt);
        pm_wall_ingest_status_t st = pm_wall_ingest_packet(w, sender, pkt, n, 200000u + k * 50u, 1700001000u + k, &should_reply);
        CHECK(st == PM_WALL_INGEST_COMMITTED, "commits entry during FIFO rotation stress");
    }
    CHECK(pm_wall_used_bytes(w) <= 4096u, "flash usage strictly stays within budget after rotation");
    uint16_t count_before_reboot = w->index_count;
    uint32_t top_seq_before = w->index[w->index_count - 1u].wall_seq;
    CHECK(count_before_reboot >= 20u && count_before_reboot < 80u, "oldest segment evicted cleanly on FIFO rotation");

    /* Simulate reboot: fresh pm_wall_t scanning same flash storage */
    pm_wall_t *w2 = (pm_wall_t *)calloc(1, sizeof(pm_wall_t));
    pm_wall_init(w2, &io, 4096u);
    CHECK(w2->index_count == count_before_reboot, "reboot recovers exact entry count");
    CHECK(w2->index[w2->index_count - 1u].wall_seq == top_seq_before, "reboot preserves oldest->newest ordering");
    CHECK(w2->next_wall_seq == top_seq_before + 1u, "reboot resumes monotonic wall_seq");
    CHECK(pm_wall_load_entry(w2, (uint16_t)(w2->index_count - 1u), &entry), "can load newest entry after reboot");

    free(w2);
    free(scratch);
    free(reasm);
    free(w);

    printf("pm_wall tests: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
