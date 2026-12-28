/**
 * Desktop C99 unit tests for Phase 3 radio-side DM chunk tracker & receipt codecs (pm_dm_ack).
 */
#include "pm_dm_ack.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_static_ram_budget(void)
{
    printf("  sizeof(pm_dm_track_entry_t) = %zu B\n", sizeof(pm_dm_track_entry_t));
    printf("  sizeof(pm_dm_tracker_t)     = %zu B\n", sizeof(pm_dm_tracker_t));
    assert(sizeof(pm_dm_tracker_t) < 256u);
}

static void test_wire_encoders(void)
{
    uint8_t buf[80];
    const uint8_t missing[2] = {2u, 5u};

    /* 1. Partial NACK (0x01, missing=[2,5]) must be bit-exact with Kotlin PictoWire.encodeDmAck */
    size_t n = pm_dm_encode_nack(0x1234u, missing, 2u, buf, sizeof(buf));
    assert(n == 11u);
    const uint8_t exp_nack[11] = {
        0x50u, 0x4Du, 0x72u, 0x12u, 0x34u, 0x00u, 0x01u,
        0x01u, 0x02u, 0x02u, 0x05u
    };
    assert(memcmp(buf, exp_nack, sizeof(exp_nack)) == 0);

    /* 2. HARD INVARIANT: firmware can NEVER encode 0x01 with missingCount == 0 (forging App ACK) */
    assert(pm_dm_encode_nack(0x1234u, missing, 0u, buf, sizeof(buf)) == 0u);
    assert(pm_dm_encode_nack(0u, missing, 2u, buf, sizeof(buf)) == 0u);
    assert(pm_dm_encode_nack(0x1234u, missing, 2u, buf, 10u) == 0u);

    /* 3. RADIO_ONLY ACK (0x13) must be bit-exact with Kotlin PictoWire.encodeDmRadioAck */
    size_t r1 = pm_dm_encode_radio_ack(0x1234u, 0x00u, buf, sizeof(buf));
    assert(r1 == 9u);
    const uint8_t exp_radio_home[9] = {
        0x50u, 0x4Du, 0x72u, 0x12u, 0x34u, 0x00u, 0x01u,
        0x13u, 0x00u
    };
    assert(memcmp(buf, exp_radio_home, sizeof(exp_radio_home)) == 0);

    size_t r2 = pm_dm_encode_radio_ack(0xABCDu, PM_DM_RADIO_ACK_FLAG_BURST, buf, sizeof(buf));
    assert(r2 == 9u);
    const uint8_t exp_radio_burst[9] = {
        0x50u, 0x4Du, 0x72u, 0xABu, 0xCDu, 0x00u, 0x01u,
        0x13u, 0x01u
    };
    assert(memcmp(buf, exp_radio_burst, sizeof(exp_radio_burst)) == 0);
    assert(pm_dm_encode_radio_ack(0u, 0u, buf, sizeof(buf)) == 0u);
    assert(pm_dm_encode_radio_ack(1u, 0u, buf, 8u) == 0u);
}

static void test_disconnected_home_slot_nack_then_radio_ack(void)
{
    pm_dm_tracker_t tr;
    pm_dm_tracker_init(&tr);
    pm_dm_action_t act;
    uint32_t next_ms = 0u;
    bool needs_tail = false;

    /* Chunk 0 arrives (wantAck=true), chunks 1 & 2 drop, chunk 3 arrives (wantAck=true) */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x1001u, 0u, 42u, 0u, 4u, false, true, false, 1000u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 1200u, &act, &next_ms, &needs_tail));
    assert(next_ms > 5000u); /* Idle fallback armed */

    assert(pm_dm_tracker_observe_chunk(&tr, 0x1001u, 0u, 42u, 3u, 4u, false, true, false, 2000u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 2200u, &act, &next_ms, &needs_tail));
    assert(next_ms == 250u); /* 450ms coalesce after wantAck last chunk */

    /* At t = 2450ms, partial NACK [1, 2] fires */
    assert(pm_dm_tracker_poll(&tr, false, false, 2450u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_NACK);
    assert(act.to_node == 0x1001u);
    assert(act.msg_id == 42u);
    assert(!act.via_burst);
    assert(act.missing_count == 2u);
    assert(act.missing_seqs[0] == 1u);
    assert(act.missing_seqs[1] == 2u);

    /* Repair chunk 1 arrives -> waits briefly for chunk 2 */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x1001u, 0u, 42u, 1u, 4u, false, true, false, 3000u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 3500u, &act, &next_ms, &needs_tail));

    /* Repair chunk 2 arrives -> complete 4/4! Emits RADIO_ONLY ACK (0x13) after coalesce */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x1001u, 0u, 42u, 2u, 4u, false, true, false, 3600u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 3900u, &act, &next_ms, &needs_tail));
    assert(pm_dm_tracker_poll(&tr, false, false, 4050u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_RADIO_ACK);
    assert(act.to_node == 0x1001u);
    assert(act.msg_id == 42u);
    assert(act.flags == 0x00u);
    assert(act.missing_count == 0u);

    /* Duplicate re-delivery must NOT emit a second 0x13 */
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x1001u, 0u, 42u, 2u, 4u, false, true, false, 5000u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 6000u, &act, &next_ms, &needs_tail));
    assert(next_ms == 0u);
}

static void test_connected_phone_home_slot_stays_quiet(void)
{
    pm_dm_tracker_t tr;
    pm_dm_tracker_init(&tr);
    pm_dm_action_t act;
    uint32_t next_ms = 0u;
    bool needs_tail = false;

    /* Connected BlipHop phone on LongFast: missing chunk stays silent (phone sends EXT_DM_ACK) */
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x2002u, 0u, 77u, 0u, 3u, false, true, true, 1000u));
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x2002u, 0u, 77u, 2u, 3u, false, true, true, 1500u));
    assert(!pm_dm_tracker_poll(&tr, true, false, 10000u, &act, &next_ms, &needs_tail));
    assert(next_ms == 0u);

    /* Remaining chunk completes -> firmware still stays quiet (phone emits genuine 0x01 App ACK) */
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x2002u, 0u, 77u, 1u, 3u, false, true, true, 10500u));
    /* Even if phone later disconnects, firmware does not retroactively emit 0x13 */
    assert(!pm_dm_tracker_poll(&tr, false, false, 12000u, &act, &next_ms, &needs_tail));
    assert(next_ms == 0u);
}

static void test_burst_fast_slot_rescue_and_disconnected_radio_ack(void)
{
    pm_dm_tracker_t tr;
    pm_dm_tracker_init(&tr);
    pm_dm_action_t act;
    uint32_t next_ms = 0u;
    bool needs_tail = false;

    /* Scenario A: BlipHop phone IS connected, burst drops seq=2 -> DONE triggers instant fast-slot NACK */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 99u, 0u, 4u, true, false, true, 1000u));
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 99u, 1u, 4u, true, false, true, 1150u));
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 99u, 3u, 4u, true, false, true, 1300u));

    /* While BURST_RX_ACTIVE (suppress_burst_tx=true), poll must NOT transmit mid-burst */
    assert(!pm_dm_tracker_poll(&tr, true, true, 1400u, &act, &next_ms, &needs_tail));
    assert(!needs_tail);

    /* BURST_OFFER(DONE) arrives -> immediate NACK for missing=[2] even though phone is connected */
    assert(pm_dm_tracker_on_burst_done(&tr, 0x3003u, 99u, true, 1420u, &act));
    assert(act.kind == PM_DM_ACTION_SEND_NACK);
    assert(act.via_burst);
    assert(act.missing_count == 1u);
    assert(act.missing_seqs[0] == 2u);

    /* Repair chunk 2 arrives -> complete 4/4, phone connected -> firmware stays quiet (no 0x13!) */
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 99u, 2u, 4u, true, false, true, 1550u));
    assert(!pm_dm_tracker_on_burst_done(&tr, 0x3003u, 99u, true, 1600u, &act));

    /* Scenario B: NO BlipHop phone connected (standalone InkHUD), all 3 chunks arrive on burst */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 100u, 0u, 3u, true, false, false, 2000u));
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 100u, 1u, 3u, true, false, false, 2150u));
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 100u, 2u, 3u, true, false, false, 2300u));
    assert(pm_dm_tracker_on_burst_done(&tr, 0x3003u, 100u, false, 2350u, &act));
    assert(act.kind == PM_DM_ACTION_SEND_RADIO_ACK);
    assert(act.flags == PM_DM_RADIO_ACK_FLAG_BURST);
    assert(act.msg_id == 100u);

    /* Scenario C: BURST_OFFER(DONE) dropped on RF -> fallback signals burst_needs_ack_tail after 250ms */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 101u, 0u, 3u, true, false, true, 3000u));
    assert(pm_dm_tracker_observe_chunk(&tr, 0x3003u, 0u, 101u, 2u, 3u, true, false, true, 3200u));
    assert(!pm_dm_tracker_poll(&tr, true, true, 3460u, &act, &next_ms, &needs_tail));
    assert(needs_tail);
    assert(pm_dm_tracker_poll(&tr, true, false, 3460u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_NACK);
    assert(act.missing_count == 1u);
    assert(act.missing_seqs[0] == 1u);
}

static void test_one_packet_dm_and_64bit_bitmap_and_retry_cap(void)
{
    pm_dm_tracker_t tr;
    pm_dm_tracker_init(&tr);
    pm_dm_action_t act;
    uint32_t next_ms = 0u;
    bool needs_tail = false;

    /* 1-pkt home-slot DM with wantAck=true -> Layer-1 ROUTING_APP ACK already covers it (no redundant 0x13) */
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x4004u, 0u, 11u, 0u, 1u, false, true, false, 1000u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 2000u, &act, &next_ms, &needs_tail));

    /* 1-pkt DM with wantAck=false and no phone -> emits 0x13 */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x4004u, 0u, 12u, 0u, 1u, false, false, false, 2000u));
    assert(pm_dm_tracker_poll(&tr, false, false, 2200u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_RADIO_ACK);
    assert(act.msg_id == 12u);

    /* 64-chunk upper-32-bit bitmap verification: receive all except seq=40 and seq=62 */
    for (uint8_t s = 0u; s < 64u; s++) {
        if (s == 40u || s == 62u) continue;
        pm_dm_tracker_observe_chunk(&tr, 0x5005u, 0u, 500u, s, 64u, false, (s == 0u || s == 63u), false, 5000u + s * 10u);
    }
    assert(pm_dm_tracker_poll(&tr, false, false, 6200u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_NACK);
    assert(act.missing_count == 2u);
    assert(act.missing_seqs[0] == 40u);
    assert(act.missing_seqs[1] == 62u);

    /* Verify retry cap (PM_DM_MAX_NACK_RETRIES = 2) prevents infinite NACK spam */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x5005u, 0u, 500u, 40u, 64u, false, true, false, 7000u));
    assert(pm_dm_tracker_poll(&tr, false, false, 9600u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_NACK);
    assert(act.missing_count == 1u);
    assert(act.missing_seqs[0] == 62u);

    /* Re-receiving duplicate seq=40 after 2 NACKs must NOT emit a 3rd NACK */
    assert(!pm_dm_tracker_observe_chunk(&tr, 0x5005u, 0u, 500u, 40u, 64u, false, true, false, 10000u));
    assert(!pm_dm_tracker_poll(&tr, false, false, 20000u, &act, &next_ms, &needs_tail));

    /* Final missing chunk seq=62 still triggers 0x13 completion cleanly */
    assert(pm_dm_tracker_observe_chunk(&tr, 0x5005u, 0u, 500u, 62u, 64u, false, true, false, 21000u));
    assert(pm_dm_tracker_poll(&tr, false, false, 21500u, &act, &next_ms, &needs_tail));
    assert(act.kind == PM_DM_ACTION_SEND_RADIO_ACK);
    assert(act.msg_id == 500u);
}

int main(void)
{
    printf("Running pm_dm_ack C99 unit tests...\n");
    test_static_ram_budget();
    test_wire_encoders();
    test_disconnected_home_slot_nack_then_radio_ack();
    test_connected_phone_home_slot_stays_quiet();
    test_burst_fast_slot_rescue_and_disconnected_radio_ack();
    test_one_packet_dm_and_64bit_bitmap_and_retry_cap();
    printf("ALL pm_dm_ack TESTS PASSED!\n");
    return 0;
}
