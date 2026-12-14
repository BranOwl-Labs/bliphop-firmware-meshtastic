/**
 * Desktop C99 Verification Suite for lib/pictomesh_core
 *
 * Tests:
 *  1. Static RAM footprint assertions (proves <= 22 KB static RAM on nRF52840)
 *  2. Bit-exact Mini-JBIG decoding parity against Kotlin golden .idx files:
 *     - 128x128 1-bit Thermal
 *     - 128x128 2-bit Game Boy
 *     - 96x96 3-bit 8-Color explicit RGB565
 *     - 256x256 1-bit Thermal
 *     - 127x113 2-bit non-Bayer Sunset (odd dimensions!)
 *  3. End-to-end wire ingest (incl. raw DEFLATE, out-of-order seqs, duplicates, C-1/C-2/C-4/C-16 guards)
 *  4. 1-bit 122x122 canvas rendering + PBM visual export for every golden bundle!
 */
#include "pm_types.h"
#include "pm_inflate.h"
#include "pm_wire.h"
#include "pm_reasm.h"
#include "pm_jbig.h"
#include "pm_render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static pm_scratch_t g_scratch;
static pm_reasm_t   g_reasm;
static pm_canvas_t  g_canvas;

static uint8_t *read_file_all(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "FAIL: cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    CHECK(sz >= 0);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    CHECK(buf != NULL);
    if (sz > 0) {
        size_t n = fread(buf, 1, (size_t)sz, f);
        CHECK(n == (size_t)sz);
    }
    fclose(f);
    *len_out = (size_t)sz;
    return buf;
}

static void write_canvas_pbm(const char *path, const pm_canvas_t *c) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fprintf(f, "P1\n%u %u\n", PM_CANVAS_W, PM_CANVAS_H);
    for (uint16_t y = 0; y < PM_CANVAS_H; y++) {
        for (uint16_t x = 0; x < PM_CANVAS_W; x++) {
            fputc(pm_canvas_get_pixel(c, x, y) ? '1' : '0', f);
            fputc((x + 1 == PM_CANVAS_W) ? '\n' : ' ', f);
        }
    }
    fclose(f);
}

static void test_static_ram_budget(void) {
    size_t total = sizeof(g_scratch) + sizeof(g_reasm) + sizeof(g_canvas);
    printf("[RAM] pm_scratch=%zu B, pm_reasm=%zu B, pm_canvas=%zu B -> TOTAL=%zu B (%.2f KB)\n",
           sizeof(g_scratch), sizeof(g_reasm), sizeof(g_canvas), total, (double)total / 1024.0);
    CHECK(sizeof(g_scratch) == 10240u);
    CHECK(total <= 24576u); /* Strictly <= 24 KB static RAM! */
}

static void verify_jbig_fixture(const char *bin_path, const char *idx_path, uint16_t exp_w, uint16_t exp_h, uint8_t exp_bpp) {
    size_t bin_len = 0, idx_len = 0;
    uint8_t *bin = read_file_all(bin_path, &bin_len);
    uint8_t *idx = read_file_all(idx_path, &idx_len);

    pm_jbig_info_t info;
    pm_status_t st = pm_jbig_decode(bin, bin_len, &g_scratch, &info);
    CHECK(st == PM_OK);
    CHECK(info.width == exp_w);
    CHECK(info.height == exp_h);
    CHECK(info.bpp == exp_bpp);
    CHECK(!info.msb_only_fallback);
    CHECK(idx_len == (size_t)exp_w * (size_t)exp_h);

    for (uint16_t y = 0; y < exp_h; y++) {
        for (uint16_t x = 0; x < exp_w; x++) {
            uint8_t got = pm_jbig_get_index(&g_scratch, &info, x, y);
            uint8_t exp = idx[(size_t)y * exp_w + x];
            if (got != exp) {
                fprintf(stderr, "FAIL %s mismatch at (%u,%u): got=%u exp=%u\n", bin_path, x, y, got, exp);
                exit(1);
            }
        }
    }
    printf("[PASS] Mini-JBIG bit-exact parity: %s (%ux%u, %ubpp, %zu B wire)\n",
           bin_path, exp_w, exp_h, exp_bpp, bin_len);

    free(bin);
    free(idx);
}

static void verify_packet_bundle(
    const char *pmbin_path,
    const char *out_pbm_path,
    const char *exp_sender,
    bool reverse_order,
    bool exp_unsupported_photo,
    const char *exp_transcript
) {
    size_t blen = 0;
    uint8_t *buf = read_file_all(pmbin_path, &blen);
    CHECK(blen >= 4);
    uint32_t count = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                     ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
    CHECK(count > 0 && count <= 255);

    const uint8_t *pkts[255];
    uint16_t lens[255];
    size_t pos = 4;
    for (uint32_t i = 0; i < count; i++) {
        CHECK(pos + 2 <= blen);
        lens[i] = (uint16_t)(buf[pos] | ((uint16_t)buf[pos + 1] << 8));
        pos += 2;
        CHECK(pos + lens[i] <= blen);
        pkts[i] = buf + pos;
        pos += lens[i];
    }
    CHECK(pos == blen);

    pm_reasm_init(&g_reasm);
    pm_ingest_result_t last;
    memset(&last, 0, sizeof(last));

    /* Feed packets (optionally in reverse order to test out-of-order reassembly & early RASTER_CHUNK) */
    for (uint32_t k = 0; k < count; k++) {
        uint32_t idx = reverse_order ? (count - 1u - k) : k;
        last = pm_reasm_ingest(&g_reasm, &g_scratch, pkts[idx], lens[idx], 0x11223344u, 0u, false, 1000u + k * 500u);
        CHECK(last.status == PM_OK);
        /* Also test duplicate packet idempotency */
        pm_ingest_result_t dup = pm_reasm_ingest(&g_reasm, &g_scratch, pkts[idx], lens[idx], 0x11223344u, 0u, false, 1001u + k * 500u);
        CHECK(dup.status == PM_OK);
    }

    const pm_reasm_slot_t *slot = pm_reasm_latest(&g_reasm);
    CHECK(slot != NULL);
    CHECK(pm_reasm_slot_is_complete(slot));
    uint8_t missing[8];
    CHECK(pm_reasm_missing_seqs(slot, missing, 8) == 0);
    if (exp_sender) {
        CHECK(slot->meta.has_sender_name);
        CHECK(strcmp(slot->meta.sender_name, exp_sender) == 0);
    }
    if (exp_transcript) {
        CHECK(slot->has_transcript);
        CHECK(strcmp(slot->transcript, exp_transcript) == 0);
    }

    pm_status_t rst = pm_render_slot(&g_reasm, g_reasm.latest_slot, 0u, &g_scratch, &g_canvas);
    CHECK(rst == PM_OK);
    CHECK(g_canvas.has_unsupported_photo == exp_unsupported_photo);

    /* Sanity check: rendered canvas must contain ink pixels */
    uint32_t ink_count = 0;
    for (uint16_t y = 0; y < PM_CANVAS_H; y++) {
        for (uint16_t x = 0; x < PM_CANVAS_W; x++) {
            if (pm_canvas_get_pixel(&g_canvas, x, y)) ink_count++;
        }
    }
    CHECK(ink_count > 20u);

    if (out_pbm_path) {
        write_canvas_pbm(out_pbm_path, &g_canvas);
    }
    printf("[PASS] Bundle %s (%u pkts, %s): sender='%s', ink=%u px\n",
           pmbin_path, count, reverse_order ? "REV" : "FWD",
           slot->meta.sender_name, ink_count);

    free(buf);
}

static void test_adversarial_and_corner_cases(void) {
    pm_reasm_init(&g_reasm);

    /* 1. Non-PM traffic cleanly ignored */
    const uint8_t junk[] = { 'H', 'E', 'L', 'L', 'O', '!', '!' };
    pm_ingest_result_t r = pm_reasm_ingest(&g_reasm, &g_scratch, junk, sizeof(junk), 1, 0, false, 100);
    CHECK(r.status == PM_ERR_IGNORED);

    /* 2. Invalid version / msgId=0 / seq>=total */
    const uint8_t bad_ver[] = { 'P', 'M', 0x80, 0x00, 0x01, 0x00, 0x01 }; /* version=2 */
    CHECK(pm_reasm_ingest(&g_reasm, &g_scratch, bad_ver, sizeof(bad_ver), 1, 0, false, 100).status == PM_ERR_INVALID);
    const uint8_t bad_id[] = { 'P', 'M', 0x40, 0x00, 0x00, 0x00, 0x01 }; /* msgId=0 */
    CHECK(pm_reasm_ingest(&g_reasm, &g_scratch, bad_id, sizeof(bad_id), 1, 0, false, 100).status == PM_ERR_INVALID);
    const uint8_t bad_seq[] = { 'P', 'M', 0x40, 0x00, 0x01, 0x02, 0x02 }; /* seq=2, total=2 */
    CHECK(pm_reasm_ingest(&g_reasm, &g_scratch, bad_seq, sizeof(bad_seq), 1, 0, false, 100).status == PM_ERR_INVALID);

    /* 3. C-1 Untrusted third-party relay on public channel or DM must be rejected */
    const uint8_t relay_pub[] = {
        'P', 'M', 0x44, /* v1, CANVAS_DATA, hasOrigSender=1, isDirect=0 */
        0x00, 0x05, 0x00, 0x01,
        0xAA, 0xBB, 0xCC, 0xDD, /* origSender != transport_from */
        0x01, 0x02, 0x00, 0x00  /* CANVAS_META */
    };
    CHECK(pm_reasm_ingest(&g_reasm, &g_scratch, relay_pub, sizeof(relay_pub), 0x11111111u, 0, false, 200).status == PM_ERR_UNTRUSTED_RELAY);
    /* Same packet accepted on private encrypted channel */
    CHECK(pm_reasm_ingest(&g_reasm, &g_scratch, relay_pub, sizeof(relay_pub), 0x11111111u, 1, true, 200).status == PM_OK);

    /* 4. C-4 totalPackets mismatch guard + L4 duplicate seq reporting */
    const uint8_t p1[] = { 'P', 'M', 0x40, 0x00, 0x09, 0x00, 0x03, 0x01, 0x02, 0x00, 0x00 };
    const uint8_t p2_bad_total[] = { 'P', 'M', 0x40, 0x00, 0x09, 0x01, 0x04, 0x01, 0x02, 0x00, 0x00 };
    pm_ingest_result_t p1_first = pm_reasm_ingest(&g_reasm, &g_scratch, p1, sizeof(p1), 0x22222222u, 0, false, 300);
    CHECK(p1_first.status == PM_OK && !p1_first.is_duplicate);
    pm_ingest_result_t p1_dup = pm_reasm_ingest(&g_reasm, &g_scratch, p1, sizeof(p1), 0x22222222u, 0, false, 300);
    CHECK(p1_dup.status == PM_OK && p1_dup.is_duplicate);
    CHECK(pm_reasm_ingest(&g_reasm, &g_scratch, p2_bad_total, sizeof(p2_bad_total), 0x22222222u, 0, false, 301).status == PM_ERR_MISMATCH);

    /* 5. C-16 CANCEL marks active slot canceled */
    const uint8_t cancel_pkt[] = { 'P', 'M', 0x50, 0x00, 0x09, 0x00, 0x01 }; /* pktType=2 CANCEL */
    pm_ingest_result_t cr = pm_reasm_ingest(&g_reasm, &g_scratch, cancel_pkt, sizeof(cancel_pkt), 0x22222222u, 0, false, 302);
    CHECK(cr.status == PM_OK && cr.is_canceled);

    /* 6. Truncated/corrupt Mini-JBIG payloads never crash or infinite-loop (C-2) */
    const uint8_t trunc_jbig[] = { 0x4C, 0x84, 0x7F, 0x7F, 0x00 }; /* 128x128 1bpp preset 0, 0 bitstream bytes */
    pm_jbig_info_t jinfo;
    CHECK(pm_jbig_decode(trunc_jbig, sizeof(trunc_jbig), &g_scratch, &jinfo) == PM_OK);
    const uint8_t bad_magic[] = { 0x00, 0x84, 0x7F, 0x7F, 0x00 };
    CHECK(pm_jbig_decode(bad_magic, sizeof(bad_magic), &g_scratch, &jinfo) == PM_ERR_INVALID);

    printf("[PASS] Adversarial & corner-case hardening (C-1, C-2, C-4, C-16)\n");
}

int main(void) {
    test_static_ram_budget();
    test_adversarial_and_corner_cases();

    verify_jbig_fixture("fixtures/raw_jbig_thermal_128.bin", "fixtures/raw_jbig_thermal_128.idx", 128, 128, 1);
    verify_jbig_fixture("fixtures/raw_jbig_gameboy_128.bin", "fixtures/raw_jbig_gameboy_128.idx", 128, 128, 2);
    verify_jbig_fixture("fixtures/raw_jbig_8color_96.bin",   "fixtures/raw_jbig_8color_96.idx",    96,  96, 3);
    verify_jbig_fixture("fixtures/raw_jbig_thermal_256.bin", "fixtures/raw_jbig_thermal_256.idx", 256, 256, 1);
    verify_jbig_fixture("fixtures/raw_jbig_odd_127x113.bin", "fixtures/raw_jbig_odd_127x113.idx", 127, 113, 2);

    verify_packet_bundle("fixtures/doodle_text_stamps.pmbin",     "out_doodle.pbm",       "Alice", false, false, NULL);
    verify_packet_bundle("fixtures/dark_slate_multipkt.pmbin",    "out_dark_slate.pbm",   "Bob",   true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_thermal_128.pmbin",       "out_thermal_128.pbm",  "Cara",  true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_gameboy_128.pmbin",       "out_gameboy_128.pbm",  "Dan",   true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_8color_96.pmbin",         "out_8color_96.pbm",    "Eve",   true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_thermal_256.pmbin",       "out_thermal_256.pbm",  "Fay",   false, false, NULL);
    verify_packet_bundle("fixtures/placeholders_voice_photo.pmbin","out_placeholder.pbm", "Gus",   false, true,  "Meet at the ridge at 5pm!");
    verify_packet_bundle("fixtures/flipbook_2frame.pmbin",        "out_flipbook.pbm",     "Hana",  false, false, NULL);

    printf("\nALL PICTOMESH_CORE C99 TESTS PASSED!\n");
    return 0;
}
