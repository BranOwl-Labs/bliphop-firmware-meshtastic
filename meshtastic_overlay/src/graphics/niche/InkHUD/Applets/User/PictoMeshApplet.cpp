/**
 * PictoMeshApplet — Static Receive-Only InkHUD Applet Implementation (250x122 E-Ink)
 */
#include "PictoMeshApplet.h"
#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(USE_PICTOMESH)

#include "Channels.h"
#include <Arduino.h>
#include <cstdio>
#include <cstring>

namespace NicheGraphics::InkHUD {

PictoMeshApplet *PictoMeshApplet::singleton_ = nullptr;

PictoMeshApplet::PictoMeshApplet()
    : concurrency::OSThread("PictoMeshUI")
{
    singleton_ = this;
    /* Event-driven: sleep completely until PictoMeshModule::handleReceived wakes us */
    setIntervalFromNow(INT32_MAX);
}

void PictoMeshApplet::notifyNewPacket()
{
    if (singleton_) {
        singleton_->setIntervalFromNow(0);
    }
}

void PictoMeshApplet::onForeground()
{
    requestUpdate();
}

int32_t PictoMeshApplet::runOnce()
{
    if (!isActive()) {
        return INT32_MAX;
    }

    PictoMeshModule *mod = PictoMeshModule::instance();
    if (!mod) {
        return INT32_MAX;
    }

    const uint32_t rev = mod->revision();
    if (rev == last_drawn_rev_) {
        return INT32_MAX;
    }

    const uint32_t now = millis();
    const bool ready_now = mod->latestIsCompleteOrCanceled();
    const bool first_pkt = (last_seen_rev_ != rev && last_drawn_rev_ == 0);
    const uint32_t elapsed = now - last_draw_ms_;
    const bool debounce_elapsed = elapsed >= MIDSTREAM_DEBOUNCE_MS;

    last_seen_rev_ = rev;

    /* L4: Enforce minimum 2 s e-ink cooldown on repeated refreshes (even on rapid 1-packet
     * completions) so public-channel bursts cannot thrash or ghost the e-paper panel. */
    if (first_pkt || debounce_elapsed) {
        if (!isForeground() && mod->latestIsPrivateOrDirect()) {
            /* Auto-switch foreground only for private/direct drawings; public ch 0 spam
             * updates passively when the user opens the PictoMesh applet. */
            requestAutoshow();
        }
        if (ready_now && ++partial_refresh_count_ >= FULL_REFRESH_INTERVAL) {
            partial_refresh_count_ = 0;
            requestUpdate(Drivers::EInk::UpdateTypes::FULL);
        } else {
            requestUpdate();
        }
        last_drawn_rev_ = rev;
        last_draw_ms_ = now;
        return INT32_MAX;
    }

    /* Sleep exactly until the 2 s e-ink debounce window elapses */
    return (int32_t)(MIDSTREAM_DEBOUNCE_MS - elapsed);
}

void PictoMeshApplet::onRender(bool /*full*/)
{
    PictoMeshModule *mod = PictoMeshModule::instance();
    PictoMeshModule::DisplaySummary info;
    const pm_canvas_t *canvas = mod ? mod->renderLatest(&info) : nullptr;

    if (!canvas || !info.has_message) {
        setFont(fontMedium);
        printAt(width() / 2, height() / 2 - 8, "BlipHop", CENTER, MIDDLE);
        setFont(fontSmall);
        printAt(width() / 2, height() / 2 + 12, "Waiting for drawings...", CENTER, MIDDLE);
        return;
    }

    /* Build concise channel/DM label (no noisy #msgId) and packet counter (no noisy "OK") */
    char ch_badge[24];
    if (info.is_direct) {
        snprintf(ch_badge, sizeof(ch_badge), "DM");
    } else {
        const char *ch_name = channels.getName(info.channel);
        if (ch_name && ch_name[0] != '\0') {
            snprintf(ch_badge, sizeof(ch_badge), "#%.14s", ch_name);
        } else {
            snprintf(ch_badge, sizeof(ch_badge), "Ch %u", (unsigned)info.channel);
        }
    }

    char pkt_line[24];
    if (info.is_canceled) {
        snprintf(pkt_line, sizeof(pkt_line), "Canceled");
    } else if (!info.is_complete) {
        snprintf(pkt_line, sizeof(pkt_line), "RX %u/%u",
                 (unsigned)info.received_packets, (unsigned)info.total_packets);
    } else if (info.total_packets == 1u) {
        snprintf(pkt_line, sizeof(pkt_line), "1 pkt");
    } else {
        snprintf(pkt_line, sizeof(pkt_line), "%u pkts", (unsigned)info.total_packets);
    }

    /* Format (1): Pure text (OP_PLAIN_TEXT) & voice-only messages —
     * compact metadata bar at top + full-width parsed body below (zero duplication). */
    if (!info.has_visual) {
        setFont(fontSmall);
        const int16_t header_h = (int16_t)fontSmall.lineHeight() + 6;
        const uint16_t pkt_w = getTextWidth(pkt_line);
        printAt((int16_t)width() - 4, 3, pkt_line, RIGHT, TOP);

        int16_t left_max_w = (int16_t)width() - (int16_t)pkt_w - 10;
        if (left_max_w > 16) {
            std::string hdr = parse(info.sender_label);
            hdr += " | ";
            hdr += ch_badge;
            setCrop(0, 0, (uint16_t)left_max_w, (uint16_t)header_h);
            printAt(4, 3, hdr, LEFT, TOP);
            resetCrop();
        }
        drawLine(0, header_h, (int16_t)width() - 1, header_h, BLACK);

        int16_t body_y = header_h + 4;
        if (!info.is_complete && !info.is_canceled && info.total_packets > 0u) {
            int16_t bar_w = (int16_t)width() - 8;
            drawRect(4, body_y, bar_w, 5, BLACK);
            int16_t fill_w = (int16_t)(((int32_t)(bar_w - 2) * info.received_packets) / info.total_packets);
            if (fill_w > 0) {
                fillRect(5, body_y + 1, fill_w, 3, BLACK);
            }
            body_y += 8;
        }

        if (info.is_sensitive && !info.is_direct) {
            printAt(width() / 2, body_y + ((int16_t)height() - body_y) / 2, "NSFW - View in app", CENTER, MIDDLE);
            return;
        }

        std::string body;
        if (info.has_audio) {
            char aud[24];
            unsigned secs = (info.audio_duration_ms + 500u) / 1000u;
            snprintf(aud, sizeof(aud), "[Voice %us]", secs ? secs : 1u);
            body = aud;
            if (info.has_transcript && info.transcript[0] != '\0') {
                body += " ";
                body += parse(info.transcript);
            }
        } else if (info.has_transcript && info.transcript[0] != '\0') {
            body = parse(info.transcript);
        }

        if (!body.empty() && body_y < (int16_t)height() - 6) {
            printWrapped(4, body_y, (uint16_t)(width() - 8), body);
        }
        return;
    }

    /* Format (2): Drawings, photos & remixes —
     * landscape: metadata on left, full-height 122x122 canvas on right;
     * portrait/narrow: 122x122 canvas on top, metadata below. */
    const bool portrait = (height() > width()) || (width() < (PM_CANVAS_W + 40u));
    const int16_t canvas_x0 = portrait ? (int16_t)(((int16_t)width() - (int16_t)PM_CANVAS_W) / 2)
                                       : (int16_t)width() - (int16_t)PM_CANVAS_W;
    const int16_t canvas_y0 = 0;

    /* 1. Full-height 122x122 canvas (gated if flagged sensitive on non-DM channels) */
    if (info.is_sensitive && !info.is_direct) {
        drawRect(canvas_x0 + 4, canvas_y0 + 4, PM_CANVAS_W - 8, PM_CANVAS_H - 8, BLACK);
        setFont(fontMedium);
        printAt(canvas_x0 + PM_CANVAS_W / 2, canvas_y0 + PM_CANVAS_H / 2 - 8, "NSFW", CENTER, MIDDLE);
        setFont(fontSmall);
        printAt(canvas_x0 + PM_CANVAS_W / 2, canvas_y0 + PM_CANVAS_H / 2 + 10, "View in app", CENTER, MIDDLE);
    } else {
        const uint16_t max_y = (height() < PM_CANVAS_H) ? height() : PM_CANVAS_H;
        const uint16_t max_x = (width()  < PM_CANVAS_W) ? width()  : PM_CANVAS_W;
        for (uint16_t y = 0; y < max_y; y++) {
            const uint8_t *row = canvas->fb + (uint32_t)y * PM_CANVAS_ROW_BYTES;
            for (uint16_t x = 0; x < max_x; x++) {
                if ((row[x >> 3] & (uint8_t)(0x80u >> (x & 7u))) != 0) {
                    drawPixel(canvas_x0 + (int16_t)x, canvas_y0 + (int16_t)y, BLACK);
                }
            }
        }

        /* Thin frame around rendered aspect viewport */
        drawRect(canvas_x0 + (int16_t)canvas->view_x0, canvas_y0 + (int16_t)canvas->view_y0,
                 canvas->view_w, canvas->view_h, BLACK);
    }

    /* 2. Divider + Metadata column */
    int16_t sx = 0;
    int16_t sw = 0;
    int16_t cy = 0;
    if (portrait) {
        drawLine(0, PM_CANVAS_H + 1, (int16_t)width() - 1, PM_CANVAS_H + 1, BLACK);
        sx = 4;
        sw = (int16_t)width() - 8;
        cy = (int16_t)PM_CANVAS_H + 5;
    } else {
        const int16_t div_x = canvas_x0 - 2;
        drawLine(div_x, 0, div_x, (int16_t)height() - 1, BLACK);
        sx = 4;
        sw = div_x - 6;
        cy = 4;
    }
    if (sw < 8 || cy >= (int16_t)height() - 4) {
        return;
    }

    /* Sender label (clipped to metadata column so long handles never bleed into canvas) */
    setFont(fontMedium);
    setCrop(sx, cy, (uint16_t)sw, (uint16_t)(fontMedium.lineHeight() + 4));
    printAt(sx, cy, parse(info.sender_label), LEFT, TOP);
    resetCrop();
    cy += fontMedium.lineHeight() + 3;

    /* Channel or DM label */
    setFont(fontSmall);
    printAt(sx, cy, ch_badge, LEFT, TOP);
    cy += fontSmall.lineHeight() + 3;

    /* Packet count / RX progress bar / Canceled */
    printAt(sx, cy, pkt_line, LEFT, TOP);
    cy += fontSmall.lineHeight() + 2;
    if (!info.is_complete && !info.is_canceled && info.total_packets > 0u) {
        drawRect(sx, cy, sw, 6, BLACK);
        int16_t fill_w = (int16_t)(((int32_t)(sw - 2) * info.received_packets) / info.total_packets);
        if (fill_w > 0) {
            fillRect(sx + 1, cy + 1, fill_w, 4, BLACK);
        }
        cy += 9;
    } else {
        cy += 2;
    }

    /* Optional paired voice note / remix / HD photo caption */
    if (info.has_audio) {
        std::string vcap;
        char aud[24];
        unsigned secs = (info.audio_duration_ms + 500u) / 1000u;
        snprintf(aud, sizeof(aud), "[Voice %us]", secs ? secs : 1u);
        vcap = aud;
        if (info.has_transcript && info.transcript[0] != '\0') {
            vcap += " ";
            vcap += parse(info.transcript);
        }
        if (cy < (int16_t)height() - 8) {
            printWrapped(sx, cy, (uint16_t)sw, vcap);
        }
    } else if (canvas->has_remix_placeholder && cy < (int16_t)height() - 8) {
        printWrapped(sx, cy, (uint16_t)sw, "Remix: view in app");
    } else if (canvas->has_unsupported_photo && cy < (int16_t)height() - 8) {
        printWrapped(sx, cy, (uint16_t)sw, "HD photo: view in app");
    }
}

} // namespace NicheGraphics::InkHUD

#endif /* MESHTASTIC_INCLUDE_INKHUD && USE_PICTOMESH */
