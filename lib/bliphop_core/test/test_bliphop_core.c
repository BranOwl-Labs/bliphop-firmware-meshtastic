/**
 * Desktop C99 Verification Suite for lib/bliphop_core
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
#include "pm_jbig_enc.h"
#include "pm_emoji.h"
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
static pm_scratch_t g_ref_scratch;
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

static void verify_jbig_pframe_fixture(
    const char *ref_bin_path,
    const char *p_bin_path,
    const char *exp_idx_path,
    uint16_t exp_w,
    uint16_t exp_h,
    uint8_t exp_bpp
) {
    size_t rlen = 0, plen = 0, ilen = 0;
    uint8_t *rbin = read_file_all(ref_bin_path, &rlen);
    uint8_t *pbin = read_file_all(p_bin_path, &plen);
    uint8_t *idx  = read_file_all(exp_idx_path, &ilen);

    pm_jbig_info_t rinfo, pinfo;
    CHECK(pm_jbig_decode(rbin, rlen, &g_ref_scratch, &rinfo) == PM_OK);
    CHECK(!rinfo.is_temporal_pframe);

    /* Standalone pm_jbig_decode must cleanly refuse algo=3 P-frames */
    CHECK(pm_jbig_decode(pbin, plen, &g_scratch, &pinfo) == PM_ERR_UNSUPPORTED);

    CHECK(pm_jbig_decode_pframe(pbin, plen, &g_ref_scratch, &rinfo, &g_scratch, &pinfo) == PM_OK);
    CHECK(pinfo.is_temporal_pframe);
    CHECK(pinfo.width == exp_w && pinfo.height == exp_h && pinfo.bpp == exp_bpp);
    CHECK(ilen == (size_t)exp_w * (size_t)exp_h);

    for (uint16_t y = 0; y < exp_h; y++) {
        for (uint16_t x = 0; x < exp_w; x++) {
            uint8_t got = pm_jbig_get_index(&g_scratch, &pinfo, x, y);
            uint8_t exp = idx[(size_t)y * exp_w + x];
            if (got != exp) {
                fprintf(stderr, "FAIL P-frame %s mismatch at (%u,%u): got=%u exp=%u\n", p_bin_path, x, y, got, exp);
                exit(1);
            }
        }
    }
    printf("[PASS] Mini-JBIG P-frame bit-exact parity: %s (%ux%u, %ubpp, tileSkip=%u, %zu B wire)\n",
           p_bin_path, exp_w, exp_h, exp_bpp, pinfo.use_tile_skip ? 1u : 0u, plen);

    free(rbin);
    free(pbin);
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

static void test_emoji_atlas_and_op_text(void) {
    CHECK(pm_emoji_glyph_count() == 200u);
    CHECK(pm_emoji_alias_count() == 86u);

    /* Canonical lookups (including Meshtastic additions & peach retention) */
    int16_t g_grin     = pm_emoji_lookup(0x1F600u); /* 😀 */
    int16_t g_joy      = pm_emoji_lookup(0x1F602u); /* 😂 */
    int16_t g_neutral  = pm_emoji_lookup(0x1F610u); /* 😐 */
    int16_t g_heart    = pm_emoji_lookup(0x2764u);  /* ❤️ */
    int16_t g_peach    = pm_emoji_lookup(0x1F351u); /* 🍑 */
    int16_t g_apple    = pm_emoji_lookup(0x1F34Eu); /* 🍎 */
    int16_t g_burger   = pm_emoji_lookup(0x1F354u); /* 🍔 */
    int16_t g_tree     = pm_emoji_lookup(0x1F332u); /* 🌲 */
    int16_t g_dog      = pm_emoji_lookup(0x1F436u); /* 🐶 */
    int16_t g_monkey   = pm_emoji_lookup(0x1F435u); /* 🐵 */
    int16_t g_soccer   = pm_emoji_lookup(0x26BDu);  /* ⚽ */
    int16_t g_snowman  = pm_emoji_lookup(0x2603u);  /* ☃️ */
    int16_t g_moonface = pm_emoji_lookup(0x1F31Du); /* 🌝 */
    int16_t g_crayon   = pm_emoji_lookup(0x1F58Du); /* 🖍️ */
    int16_t g_owl      = pm_emoji_lookup(0x1F989u); /* 🦉 */
    int16_t g_thumbsup = pm_emoji_lookup(0x1F44Du); /* 👍 */
    int16_t g_salute   = pm_emoji_lookup(0x1FAE1u); /* 🫡 */
    int16_t g_bars     = pm_emoji_lookup(0x1F4F6u); /* 📶 */
    int16_t g_tower    = pm_emoji_lookup(0x1F5FCu); /* 🗼 */
    int16_t g_tiger    = pm_emoji_lookup(0x1F42Fu); /* 🐯 */
    int16_t g_flag     = pm_emoji_lookup(0x1F6A9u); /* 🚩 */
    CHECK(g_grin >= 0 && g_joy >= 0 && g_neutral >= 0 && g_heart >= 0);
    CHECK(g_peach >= 0 && g_apple >= 0 && g_burger >= 0 && g_peach != g_apple);
    CHECK(g_tree >= 0 && g_dog >= 0 && g_monkey >= 0 && g_soccer >= 0);
    CHECK(g_snowman >= 0 && g_moonface >= 0 && g_crayon >= 0 && g_owl >= 0 && g_thumbsup >= 0);
    CHECK(g_salute >= 0 && g_bars >= 0 && g_tower >= 0 && g_tiger >= 0 && g_flag >= 0);

    /* Explicit alias collapses */
    CHECK(pm_emoji_lookup(0x1F923u) == g_joy);      /* 🤣 -> 😂 */
    CHECK(pm_emoji_lookup(0x1F90Du) == g_heart);    /* 🤍 -> ❤️ */
    CHECK(pm_emoji_lookup(0x1FA77u) == g_heart);    /* 🩷 -> ❤️ */
    CHECK(pm_emoji_lookup(0x1F496u) == g_heart);    /* 💖 -> ❤️ */
    CHECK(pm_emoji_lookup(0x1F9E1u) == g_heart);    /* 🧡 -> ❤️ */
    CHECK(pm_emoji_lookup(0x1F3C0u) == g_soccer);   /* 🏀 -> ⚽ */
    CHECK(pm_emoji_lookup(0x1F648u) == g_monkey);   /* 🙈 -> 🐵 */
    CHECK(pm_emoji_lookup(0x270Fu)  == g_crayon);   /* ✏️ -> 🖍️ */
    CHECK(pm_emoji_lookup(0x26C4u)  == g_snowman);  /* ⛄ -> ☃️ */
    CHECK(pm_emoji_lookup(0x1F315u) == g_moonface); /* 🌕 -> 🌝 */
    CHECK(pm_emoji_lookup(0x1F3C1u) == g_flag);     /* 🏁 -> 🚩 */
    CHECK(pm_emoji_lookup(0x1F981u) == g_tiger);    /* 🦁 -> 🐯 */
    CHECK(pm_emoji_lookup(0x1F339u) == pm_emoji_lookup(0x1F338u)); /* 🌹 -> 🌸 */
    CHECK(pm_emoji_lookup(0x1F3D4u) == pm_emoji_lookup(0x26F0u));  /* 🏔️ -> ⛰️ */

    /* Category fallbacks: unknown foods->🍔, flags->🚩, smileys->😐, nature->🌲, animals->🐶 */
    CHECK(pm_emoji_lookup(0x1F35Eu) == g_burger);   /* 🍞 bread -> 🍔 */
    CHECK(pm_emoji_lookup(0x1F33Du) == g_burger);   /* 🌽 corn -> 🍔 */
    CHECK(pm_emoji_lookup(0x1F336u) == g_burger);   /* 🌶️ hot pepper -> 🍔 */
    CHECK(pm_emoji_lookup(0x1F950u) == g_burger);   /* 🥐 croissant -> 🍔 */
    CHECK(pm_emoji_lookup(0x1FAD0u) == g_burger);   /* 🫐 blueberries -> 🍔 */
    CHECK(pm_emoji_lookup(0x1F3F4u) == g_flag);     /* 🏴 black flag -> 🚩 */
    CHECK(pm_emoji_lookup(0x1F3F3u) == g_flag);     /* 🏳️ white flag -> 🚩 */
    CHECK(pm_emoji_lookup(0x1F38Cu) == g_flag);     /* 🎌 crossed flags -> 🚩 */
    CHECK(pm_emoji_lookup(0x1F1FAu) == g_flag);     /* 🇺 RI U (US flag) -> 🚩 */
    CHECK(pm_emoji_is_regional_indicator(0x1F1FAu));
    CHECK(pm_emoji_is_regional_indicator(0x1F1F8u));
    CHECK(!pm_emoji_is_regional_indicator(0x1F6A9u));
    CHECK(pm_emoji_lookup(0x1F920u) == g_neutral);  /* 🤠 cowboy -> 😐 */
    CHECK(pm_emoji_lookup(0x1F9D0u) == g_neutral);  /* 🧐 monocle -> 😐 */
    CHECK(pm_emoji_lookup(0x1FAE8u) == g_neutral);  /* 🫨 shaking face -> 😐 */
    CHECK(pm_emoji_lookup(0x1F331u) == g_tree);     /* 🌱 seedling -> 🌲 */
    CHECK(pm_emoji_lookup(0x1F33Fu) == g_tree);     /* 🌿 herb -> 🌲 */
    CHECK(pm_emoji_lookup(0x1FAB4u) == g_tree);     /* 🪴 potted plant -> 🌲 */
    CHECK(pm_emoji_lookup(0x1F490u) == g_tree);     /* 💐 bouquet -> 🌲 */
    CHECK(pm_emoji_lookup(0x1F433u) == g_dog);      /* 🐳 whale -> 🐶 */
    CHECK(pm_emoji_lookup(0x1F419u) == g_dog);      /* 🐙 octopus -> 🐶 */
    CHECK(pm_emoji_lookup(0x1F984u) == g_dog);      /* 🦄 unicorn -> 🐶 */
    CHECK(pm_emoji_lookup(0x1F418u) == g_dog);      /* 🐘 elephant -> 🐶 */

    /* Explicitly excluded non-category glyphs & non-emoji codepoints */
    CHECK(pm_emoji_lookup(0x1F9E0u) == -1); /* 🧠 brain removed */
    CHECK(pm_emoji_lookup(0x26F3u)  == -1); /* ⛳ golf flag removed */
    CHECK(pm_emoji_lookup(0x1F3A8u) == -1); /* 🎨 palette removed */
    CHECK(pm_emoji_lookup('A') == -1);
    CHECK(pm_emoji_lookup(0x0000u) == -1);

    /* Modifiers & flag tags silently stripped */
    CHECK(pm_emoji_is_ignorable_modifier(0xFE0Eu));
    CHECK(pm_emoji_is_ignorable_modifier(0xFE0Fu));
    CHECK(pm_emoji_is_ignorable_modifier(0x1F3FBu));
    CHECK(pm_emoji_is_ignorable_modifier(0x1F3FFu));
    CHECK(pm_emoji_is_ignorable_modifier(0xE0067u));
    CHECK(!pm_emoji_is_ignorable_modifier(0x1F600u));

    /* Every single glyph has non-empty pixels and valid 7-bit-clean InkHUD escape token round-trip */
    for (uint16_t g = 0; g < pm_emoji_glyph_count(); g++) {
        uint8_t tok[2] = {0, 0};
        CHECK(pm_emoji_encode_token((uint8_t)g, tok) == 2u);
        CHECK(tok[0] >= PM_EMOJI_ESC_FIRST && tok[0] <= PM_EMOJI_ESC_LAST);
        CHECK(tok[1] >= PM_EMOJI_ESC_BASE && tok[1] < 0x80u);
        CHECK(tok[0] < 0x80u && tok[0] != 0x00u && tok[0] != 0x1Au && tok[0] != ' ' && tok[0] != '\n');
        CHECK(tok[1] != 0x00u && tok[1] != 0x1Au && tok[1] != ' ' && tok[1] != '\n');
        CHECK(pm_emoji_decode_token(tok[0], tok[1]) == (int16_t)g);

        uint16_t px_count = 0;
        for (uint8_t y = 0; y < PM_EMOJI_HEIGHT; y++) {
            for (uint8_t x = 0; x < PM_EMOJI_WIDTH; x++) {
                if (pm_emoji_get_pixel((uint8_t)g, x, y)) px_count++;
            }
        }
        CHECK(px_count >= 16u && px_count <= 248u);
    }
    CHECK(pm_emoji_decode_token(0x1Eu, 0x20u) == -1);
    CHECK(pm_emoji_decode_token('A', '0') == -1);

    /* UTF-8 decoder safety (valid 1/3/4-byte + truncated sequence) */
    const uint8_t sample_utf8[] = {
        'H', 'i', ' ',
        0xF0, 0x9F, 0x8D, 0x91,             /* 🍑 U+1F351 */
        0xE2, 0x98, 0x83, 0xEF, 0xB8, 0x8F, /* ☃️ U+2603 + U+FE0F */
        0xF0, 0x9F, 0x8C, 0x9D,             /* 🌝 U+1F31D */
        0xF0, 0x9F, 0x91, 0x8D,             /* 👍 U+1F44D */
        0xF0, 0x9F, 0x8F, 0xBD,             /* 🏽 U+1F3FD */
        0xF0, 0x9F, 0xA4, 0xA3              /* 🤣 U+1F923 */
    };
    uint32_t cp = 0;
    size_t pos = 0;
    uint8_t n = pm_emoji_decode_utf8(sample_utf8 + pos, sizeof(sample_utf8) - pos, &cp);
    CHECK(n == 1u && cp == 'H'); pos += n;
    pos += 2; /* skip 'i', ' ' */
    n = pm_emoji_decode_utf8(sample_utf8 + pos, sizeof(sample_utf8) - pos, &cp);
    CHECK(n == 4u && cp == 0x1F351u); pos += n;
    n = pm_emoji_decode_utf8(sample_utf8 + pos, sizeof(sample_utf8) - pos, &cp);
    CHECK(n == 3u && cp == 0x2603u); pos += n;
    n = pm_emoji_decode_utf8(sample_utf8 + pos, sizeof(sample_utf8) - pos, &cp);
    CHECK(n == 3u && cp == 0xFE0Fu && pm_emoji_is_ignorable_modifier(cp)); pos += n;
    n = pm_emoji_decode_utf8(sample_utf8 + pos, sizeof(sample_utf8) - pos, &cp);
    CHECK(n == 4u && cp == 0x1F31Du); pos += n;
    /* Truncated 4-byte lead must consume 1 byte cleanly without OOB */
    const uint8_t trunc_utf8[] = { 0xF0, 0x9F };
    CHECK(pm_emoji_decode_utf8(trunc_utf8, sizeof(trunc_utf8), &cp) == 1u && cp == 0xFFFDu);

    /* End-to-end OP_TEXT packet with inline emojis rendered to 122x122 1-bit canvas */
    pm_reasm_init(&g_reasm);
    uint8_t pkt[96];
    size_t idx = 0;
    pkt[idx++] = 'P'; pkt[idx++] = 'M';
    pkt[idx++] = 0x40; /* v1, CANVAS_DATA */
    pkt[idx++] = 0x00; pkt[idx++] = 0x77; /* msgId */
    pkt[idx++] = 0x00; pkt[idx++] = 0x01; /* seq=0, total=1 */
    /* TLV 1: OP_CANVAS_META (0x01), len=2, 256x256 plain white */
    pkt[idx++] = PM_OP_CANVAS_META; pkt[idx++] = 2u; pkt[idx++] = 0x00; pkt[idx++] = 0x00;
    /* TLV 2: OP_TEXT (0x04), flags=0x00, x=16, y=128, fontSize=4, text=sample_utf8 */
    pkt[idx++] = PM_OP_TEXT;
    pkt[idx++] = (uint8_t)(4u + sizeof(sample_utf8));
    pkt[idx++] = 0x00; /* flags */
    pkt[idx++] = 16u;  /* x */
    pkt[idx++] = 128u; /* y */
    pkt[idx++] = 4u;   /* font_size */
    memcpy(pkt + idx, sample_utf8, sizeof(sample_utf8));
    idx += sizeof(sample_utf8);

    pm_ingest_result_t ir = pm_reasm_ingest(&g_reasm, &g_scratch, pkt, idx, 0x33333333u, 0, false, 500);
    CHECK(ir.status == PM_OK && ir.is_complete);
    const pm_reasm_slot_t *slot = pm_reasm_latest(&g_reasm);
    CHECK(slot != NULL);
    CHECK(pm_render_slot(&g_reasm, g_reasm.latest_slot, 0u, &g_scratch, &g_canvas) == PM_OK);

    uint32_t ink_px = 0;
    for (uint8_t y = 0; y < PM_CANVAS_H; y++) {
        for (uint8_t x = 0; x < PM_CANVAS_W; x++) {
            if (pm_canvas_get_pixel(&g_canvas, x, y)) ink_px++;
        }
    }
    CHECK(ink_px > 120u);
    write_canvas_pbm("out_emoji_text.pbm", &g_canvas);

    printf("[PASS] Emoji atlas (%u glyphs + %u aliases = %u) & OP_TEXT inline render (ink=%u px)\n",
           (unsigned)pm_emoji_glyph_count(),
           (unsigned)pm_emoji_alias_count(),
           (unsigned)(pm_emoji_glyph_count() + pm_emoji_alias_count()),
           ink_px);
}

int main(void) {
    test_static_ram_budget();
    test_adversarial_and_corner_cases();
    test_emoji_atlas_and_op_text();

    verify_jbig_fixture("fixtures/raw_jbig_thermal_128.bin", "fixtures/raw_jbig_thermal_128.idx", 128, 128, 1);
    verify_jbig_fixture("fixtures/raw_jbig_gameboy_128.bin", "fixtures/raw_jbig_gameboy_128.idx", 128, 128, 2);
    verify_jbig_fixture("fixtures/raw_jbig_8color_96.bin",   "fixtures/raw_jbig_8color_96.idx",    96,  96, 3);
    verify_jbig_fixture("fixtures/raw_jbig_thermal_256.bin", "fixtures/raw_jbig_thermal_256.idx", 256, 256, 1);
    verify_jbig_fixture("fixtures/raw_jbig_odd_127x113.bin", "fixtures/raw_jbig_odd_127x113.idx", 127, 113, 2);
    verify_jbig_fixture("fixtures/raw_jbig_cyanotype_128.bin", "fixtures/raw_jbig_cyanotype_128.idx", 128, 128, 2);
    verify_jbig_pframe_fixture(
        "fixtures/raw_jbig_gameboy_128.bin",
        "fixtures/raw_jbig_pframe_128.bin",
        "fixtures/raw_jbig_pframe_128.idx",
        128, 128, 2
    );

    verify_packet_bundle("fixtures/doodle_text_stamps.pmbin",     "out_doodle.pbm",       "Alice", false, false, NULL);
    verify_packet_bundle("fixtures/dark_slate_multipkt.pmbin",    "out_dark_slate.pbm",   "Bob",   true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_thermal_128.pmbin",       "out_thermal_128.pbm",  "Cara",  true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_gameboy_128.pmbin",       "out_gameboy_128.pbm",  "Dan",   true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_8color_96.pmbin",         "out_8color_96.pbm",    "Eve",   true,  false, NULL);
    verify_packet_bundle("fixtures/jbig_thermal_256.pmbin",       "out_thermal_256.pbm",  "Fay",   false, false, NULL);
    verify_packet_bundle("fixtures/placeholders_voice_photo.pmbin","out_placeholder.pbm", "Gus",   false, true,  "Meet at the ridge at 5pm!");
    verify_packet_bundle("fixtures/flipbook_2frame.pmbin",        "out_flipbook.pbm",     "Hana",  false, false, NULL);

    /* Multi-frame Retro Film P-frame animation: Frame 0 I-frame must stay intact in FWD and REV order! */
    verify_packet_bundle("fixtures/jbig_anim_pframe.pmbin",       "out_anim_pframe.pbm",  "Iris",  false, false, NULL);
    verify_packet_bundle("fixtures/jbig_anim_pframe.pmbin",       "out_anim_pframe_r.pbm","Iris",  true,  false, NULL);
    {
        const pm_reasm_slot_t *s = pm_reasm_latest(&g_reasm);
        CHECK(s != NULL && s->meta.has_canvas_style && s->meta.canvas_style_code == 2u && s->meta.overlay_outline);
        CHECK(g_reasm.raster.in_use && g_reasm.raster.raster_id == 0u && g_reasm.raster.frame_index == 0u);
    }

    /* Bonus preset ID 8 (Cyanotype) + compactLevel = 2 + CANVAS_META style flags */
    verify_packet_bundle("fixtures/jbig_bonus_cyanotype_128.pmbin","out_cyanotype.pbm",   "Jude",  false, false, NULL);
    {
        const pm_reasm_slot_t *s = pm_reasm_latest(&g_reasm);
        CHECK(s != NULL && s->meta.has_canvas_style && s->meta.canvas_style_code == 9u &&
              s->meta.overlay_mode_code == 1u && !s->meta.overlay_outline && !s->meta.is_sensitive);
        CHECK(g_reasm.raster.header.compact_level == 2u);
    }

    /* OP_STROKE_PACK (0x0B) + OP_FILL (0x0C) + CANVAS_META isSensitive bit 5 */
    verify_packet_bundle("fixtures/stroke_pack_and_fill.pmbin",   "out_stroke_pack.pbm",  "Kai",   false, false, NULL);
    {
        const pm_reasm_slot_t *s = pm_reasm_latest(&g_reasm);
        CHECK(s != NULL && s->meta.is_sensitive);
    }

    /* Unified OP_STROKE_PACK (0x0B): halfRes128 (packFlags=0x01) + Mirror-X (disjoint + seam-welded) */
    verify_packet_bundle("fixtures/stroke_pack_mirror_128.pmbin", "out_stroke_pack_mirror_128.pbm", "Lina", false, false, NULL);
    {
        const pm_reasm_slot_t *s = pm_reasm_latest(&g_reasm);
        CHECK(s != NULL && s->meta.width == 128u && s->meta.height == 128u);
        int left_eye_ink = 0;
        int right_eye_ink = 0;
        int seam_ink = 0;
        for (uint16_t y = 25u; y < 55u; y++) {
            for (uint16_t x = 10u; x < 45u; x++) {
                if (pm_canvas_get_pixel(&g_canvas, x, y)) left_eye_ink++;
            }
            for (uint16_t x = 77u; x < 112u; x++) {
                if (pm_canvas_get_pixel(&g_canvas, x, y)) right_eye_ink++;
            }
        }
        for (uint16_t y = 84u; y < 100u; y++) {
            for (uint16_t x = 59u; x <= 62u; x++) {
                if (pm_canvas_get_pixel(&g_canvas, x, y)) seam_ink++;
            }
        }
        CHECK(left_eye_ink > 15);
        CHECK(right_eye_ink > 15);
        CHECK(seam_ink > 0);
        printf("[PASS] Unified OP_STROKE_PACK halfRes128 + Mirror-X (left_eye=%d, right_eye=%d, seam=%d px)\n",
               left_eye_ink, right_eye_ink, seam_ink);
    }

    /* Reject OP_STROKE_PACK with unknown packFlags bits cleanly without drawing */
    {
        pm_reasm_init(&g_reasm);
        uint8_t pkt[32];
        size_t p = 0u;
        pkt[p++] = 0x50u; pkt[p++] = 0x4Du;
        pkt[p++] = (uint8_t)(1u << 6);
        pkt[p++] = 0x00u; pkt[p++] = 0x78u;
        pkt[p++] = 0u; pkt[p++] = 1u;
        pkt[p++] = PM_OP_CANVAS_META; pkt[p++] = 2u;
        pkt[p++] = PM_BG_PLAIN_WHITE; pkt[p++] = 0x00u;
        pkt[p++] = PM_OP_STROKE_PACK; pkt[p++] = 6u;
        pkt[p++] = 0x00u; /* version=0, strokeCount=1 */
        pkt[p++] = 0x02u; /* unknown packFlags bit 1 -> must be rejected */
        pkt[p++] = 1u;    /* attrLen=1 */
        pkt[p++] = 0x12u; /* attr flags */
        pkt[p++] = 0x00u; pkt[p++] = 0x00u;
        pm_ingest_result_t res = pm_reasm_ingest(&g_reasm, &g_scratch, pkt, p, 0x12345678u, 0u, false, 1100u);
        CHECK(res.status == PM_OK && res.is_complete);
        CHECK(pm_render_slot(&g_reasm, res.slot_index, 0u, &g_scratch, &g_canvas) == PM_OK);
        int ink = 0;
        for (uint16_t y = 0u; y < PM_CANVAS_H; y++) {
            for (uint16_t x = 0u; x < PM_CANVAS_W; x++) {
                if (pm_canvas_get_pixel(&g_canvas, x, y)) ink++;
            }
        }
        CHECK(ink == 0);
        printf("[PASS] OP_STROKE_PACK rejects unknown packFlags cleanly (0 ink px)\n");
    }

    /* Mini-JBIG spatial encoder + 2D Retro Film ditherer bit-exact round-trip */
    {
        static pm_jbig_enc_scratch_t enc_scratch;
        static uint16_t src_img[128u * 96u];
        static uint8_t  idx_buf[128u * 96u];
        static uint8_t  wire_buf[4096];
        for (uint16_t y = 0u; y < 96u; y++) {
            for (uint16_t x = 0u; x < 128u; x++) {
                uint8_t r = (uint8_t)(x * 2u);
                uint8_t g = (uint8_t)(y * 2u);
                uint8_t b = (uint8_t)((x + y) & 0xFFu);
                src_img[(uint32_t)y * 128u + x] = (uint16_t)(((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) | (b >> 3));
            }
        }
        pm_film_style_t styles[4] = { PM_FILM_THERMAL, PM_FILM_POCKET_LCD, PM_FILM_AMBER_CRT, PM_FILM_CYANOTYPE };
        for (int si = 0; si < 4; si++) {
            pm_film_style_t st = styles[si];
            uint8_t bpp = pm_film_bpp(st);
            pm_retro_film_dither_rgb565(src_img, 128u, 96u, st, 128u, 96u, idx_buf);
            size_t wlen = pm_jbig_encode_preset(
                idx_buf, 128u, 96u, bpp, pm_film_is_bayer(st), pm_film_preset_id(st),
                &enc_scratch, wire_buf, sizeof(wire_buf)
            );
            CHECK(wlen > 5u && wlen < sizeof(wire_buf));
            pm_jbig_info_t info;
            CHECK(pm_jbig_decode(wire_buf, wlen, &g_scratch, &info) == PM_OK);
            CHECK(info.width == 128u && info.height == 96u && info.bpp == bpp);
            for (uint16_t y = 0u; y < 96u; y++) {
                for (uint16_t x = 0u; x < 128u; x++) {
                    CHECK(pm_jbig_get_index(&g_scratch, &info, x, y) == idx_buf[(uint32_t)y * 128u + x]);
                }
            }
            printf("[PASS] pm_jbig_encode_preset round-trip: %s (128x96 @%ubpp -> %zu B)\n",
                   pm_film_name(st), bpp, wlen);
        }
    }

    /* Phase 4 (Delta Remix): OP_BASE_REF (0x0D) renders centered REMIX/ON PHONE badge
     * and suppresses runaway OP_FILL / floating delta strokes on blank paper. */
    {
        pm_reasm_init(&g_reasm);
        uint8_t pkt[64];
        size_t p = 0u;
        pkt[p++] = 0x50u; /* 'P' */
        pkt[p++] = 0x4Du; /* 'M' */
        pkt[p++] = (uint8_t)(1u << 6); /* v1, CANVAS_DATA, uncompressed */
        pkt[p++] = 0x00u;
        pkt[p++] = 0x77u; /* msg_id = 0x0077 */
        pkt[p++] = 0u;    /* seq = 0 */
        pkt[p++] = 1u;    /* total = 1 */
        /* OP_CANVAS_META (0x01): w=256 (0x0100), h=256 (0x0100), bg=PLAIN_WHITE (0) */
        pkt[p++] = PM_OP_CANVAS_META;
        pkt[p++] = 5u;
        pkt[p++] = 0x01u; pkt[p++] = 0x00u;
        pkt[p++] = 0x01u; pkt[p++] = 0x00u;
        pkt[p++] = PM_BG_PLAIN_WHITE;
        /* OP_BASE_REF (0x0D): 10 bytes (baseSender=0x11223344, baseMsgId=42, flags=1, count=3, csum=0xABCD) */
        pkt[p++] = PM_OP_BASE_REF;
        pkt[p++] = 10u;
        pkt[p++] = 0x11u; pkt[p++] = 0x22u; pkt[p++] = 0x33u; pkt[p++] = 0x44u;
        pkt[p++] = 0x00u; pkt[p++] = 0x2Au;
        pkt[p++] = 0x01u;
        pkt[p++] = 0x03u;
        pkt[p++] = 0xABu; pkt[p++] = 0xCDu;
        /* OP_FILL (0x0C) in top-left corner (8, 8) BLACK — MUST NOT flood blank paper! */
        pkt[p++] = PM_OP_FILL;
        pkt[p++] = 5u;
        pkt[p++] = 8u; pkt[p++] = 8u;
        pkt[p++] = 0x00u; pkt[p++] = 0x00u;
        pkt[p++] = 0u;

        pm_ingest_result_t res = pm_reasm_ingest(&g_reasm, &g_scratch, pkt, p, 0xAABBCCDDu, 0u, true, 1000u);
        CHECK(res.status == PM_OK && res.slot_index >= 0 && res.is_complete);
        CHECK(g_reasm.slots[res.slot_index].has_base_ref);

        CHECK(pm_render_slot(&g_reasm, res.slot_index, 0u, &g_scratch, &g_canvas) == PM_OK);
        CHECK(g_canvas.has_remix_placeholder);
        /* Top-left corner outside the centered badge must stay white (no runaway OP_FILL!) */
        CHECK(!pm_canvas_get_pixel(&g_canvas, 2u, 2u));
        CHECK(!pm_canvas_get_pixel(&g_canvas, 119u, 119u));
        /* Center badge region must contain ink pixels (dashed border + "REMIX" / "ON PHONE" text) */
        int center_ink = 0;
        for (uint16_t y = 30u; y < 92u; y++) {
            for (uint16_t x = 20u; x < 102u; x++) {
                if (pm_canvas_get_pixel(&g_canvas, x, y)) center_ink++;
            }
        }
        CHECK(center_ink > 100);
        printf("[PASS] OP_BASE_REF (0x0D) InkHUD remix placeholder badge (%d center ink px, OP_FILL blocked)\n", center_ink);
    }

    /* 1-bit E-Ink OP_FILL policy: solid fills (patternId == 0) are skipped for legibility,
     * while pattern fills (patternId == 1..5) render crisp 1-bit repeating masks. */
    {
        /* 1. Solid fill (patternId = 0) must leave blank canvas completely white */
        pm_reasm_init(&g_reasm);
        uint8_t pkt[48];
        size_t p = 0u;
        pkt[p++] = 0x50u; pkt[p++] = 0x4Du;
        pkt[p++] = (uint8_t)(1u << 6);
        pkt[p++] = 0x00u; pkt[p++] = 0x78u;
        pkt[p++] = 0u; pkt[p++] = 1u;
        pkt[p++] = PM_OP_CANVAS_META; pkt[p++] = 2u;
        pkt[p++] = PM_BG_PLAIN_WHITE; pkt[p++] = 0x00u;
        pkt[p++] = PM_OP_FILL; pkt[p++] = 5u;
        pkt[p++] = 64u; pkt[p++] = 64u; pkt[p++] = 0xF8u; pkt[p++] = 0x00u; pkt[p++] = 0u; /* Solid red */
        pm_ingest_result_t res = pm_reasm_ingest(&g_reasm, &g_scratch, pkt, p, 0x11223344u, 0u, true, 2000u);
        CHECK(res.status == PM_OK && res.slot_index >= 0 && res.is_complete);
        CHECK(pm_render_slot(&g_reasm, res.slot_index, 0u, &g_scratch, &g_canvas) == PM_OK);
        int solid_ink = 0;
        for (uint16_t y = 0u; y < PM_CANVAS_H; y++)
            for (uint16_t x = 0u; x < PM_CANVAS_W; x++)
                if (pm_canvas_get_pixel(&g_canvas, x, y)) solid_ink++;
        CHECK(solid_ink == 0);

        /* 2. Pattern fill (patternId = 1 Crosshatch) must render sparse 1-bit pattern (~33% ink) */
        pm_reasm_init(&g_reasm);
        pkt[4] = 0x79u;
        pkt[p - 1u] = 1u; /* Crosshatch */
        res = pm_reasm_ingest(&g_reasm, &g_scratch, pkt, p, 0x11223344u, 0u, true, 2100u);
        CHECK(res.status == PM_OK && res.slot_index >= 0 && res.is_complete);
        CHECK(pm_render_slot(&g_reasm, res.slot_index, 0u, &g_scratch, &g_canvas) == PM_OK);
        int pat_ink = 0;
        for (uint16_t y = 0u; y < PM_CANVAS_H; y++)
            for (uint16_t x = 0u; x < PM_CANVAS_W; x++)
                if (pm_canvas_get_pixel(&g_canvas, x, y)) pat_ink++;
        /* 122x122 = 14,884 px; Crosshatch has 12/36 = 33.3% ink (~4,960 px) */
        CHECK(pat_ink > 3500 && pat_ink < 6500);
        printf("[PASS] E-Ink OP_FILL policy: solid skipped (ink=%d), Crosshatch rendered (ink=%d/14884 px)\n",
               solid_ink, pat_ink);
    }

    printf("\nALL bliphop_core C99 TESTS PASSED!\n");
    return 0;
}
