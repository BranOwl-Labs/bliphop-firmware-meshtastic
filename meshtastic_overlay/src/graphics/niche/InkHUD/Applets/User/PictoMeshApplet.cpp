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

    /* 1. Left 122x122: Gate flagged sensitive media on non-DM channels, else blit 1-bit framebuffer */
    if (info.is_sensitive && !info.is_direct) {
        drawRect(4, 4, PM_CANVAS_W - 8, PM_CANVAS_H - 8, BLACK);
        setFont(fontMedium);
        printAt(PM_CANVAS_W / 2, PM_CANVAS_H / 2 - 8, "NSFW", CENTER, MIDDLE);
        setFont(fontSmall);
        printAt(PM_CANVAS_W / 2, PM_CANVAS_H / 2 + 10, "View in app", CENTER, MIDDLE);
    } else {
        const uint16_t max_y = (height() < PM_CANVAS_H) ? height() : PM_CANVAS_H;
        const uint16_t max_x = (width()  < PM_CANVAS_W) ? width()  : PM_CANVAS_W;
        for (uint16_t y = 0; y < max_y; y++) {
            const uint8_t *row = canvas->fb + (uint32_t)y * PM_CANVAS_ROW_BYTES;
            for (uint16_t x = 0; x < max_x; x++) {
                if ((row[x >> 3] & (uint8_t)(0x80u >> (x & 7u))) != 0) {
                    drawPixel(x, y, BLACK);
                }
            }
        }

        /* Thin frame around rendered aspect viewport */
        drawRect(canvas->view_x0, canvas->view_y0, canvas->view_w, canvas->view_h, BLACK);
    }

    /* 2. Divider + Sidebar (landscape: right of 122x122; portrait/square: below 122x122) */
    const bool portrait = (height() > width()) || (width() < (PM_CANVAS_W + 40u));
    int16_t sx = 0;
    int16_t sw = 0;
    int16_t cy = 0;
    if (portrait) {
        drawLine(0, PM_CANVAS_H + 1, width() - 1, PM_CANVAS_H + 1, BLACK);
        sx = 4;
        sw = (int16_t)width() - 8;
        cy = (int16_t)PM_CANVAS_H + 5;
    } else {
        drawLine(PM_CANVAS_W + 1, 0, PM_CANVAS_W + 1, height() - 1, BLACK);
        sx = (int16_t)PM_CANVAS_W + 5;
        sw = (int16_t)width() - sx - 2;
        cy = 4;
    }
    if (sw < 8 || cy >= (int16_t)height() - 4) {
        return;
    }

    /* Sender label */
    setFont(fontMedium);
    printAt(sx, cy, info.sender_label, LEFT, TOP);
    cy += fontMedium.lineHeight() + 3;

    /* Channel or DM badge */
    setFont(fontSmall);
    char badge[32];
    if (info.is_direct) {
        snprintf(badge, sizeof(badge), "DM #%u", (unsigned)info.msg_id);
    } else {
        const char *ch_name = channels.getName(info.channel);
        if (ch_name && ch_name[0] != '\0') {
            snprintf(badge, sizeof(badge), "#%.14s", ch_name);
        } else {
            snprintf(badge, sizeof(badge), "Ch %u", (unsigned)info.channel);
        }
    }
    printAt(sx, cy, badge, LEFT, TOP);
    cy += fontSmall.lineHeight() + 4;

    /* Transfer status / progress bar */
    char status_line[32];
    if (info.is_canceled) {
        snprintf(status_line, sizeof(status_line), "Canceled");
        printAt(sx, cy, status_line, LEFT, TOP);
        cy += fontSmall.lineHeight() + 4;
    } else if (!info.is_complete) {
        snprintf(status_line, sizeof(status_line), "RX %u/%u pkts",
                 (unsigned)info.received_packets, (unsigned)info.total_packets);
        printAt(sx, cy, status_line, LEFT, TOP);
        cy += fontSmall.lineHeight() + 2;

        /* Compact 6px progress bar */
        drawRect(sx, cy, sw, 6, BLACK);
        if (info.total_packets > 0) {
            int16_t fill_w = (int16_t)(((int32_t)(sw - 2) * info.received_packets) / info.total_packets);
            if (fill_w > 0) {
                fillRect(sx + 1, cy + 1, fill_w, 4, BLACK);
            }
        }
        cy += 10;
    } else {
        snprintf(status_line, sizeof(status_line), "OK (%u pkts)", (unsigned)info.total_packets);
        printAt(sx, cy, status_line, LEFT, TOP);
        cy += fontSmall.lineHeight() + 4;
    }

    /* Optional Audio Note duration + Transcript caption */
    if (info.has_audio) {
        char aud[28];
        unsigned secs = (info.audio_duration_ms + 500u) / 1000u;
        snprintf(aud, sizeof(aud), "[Voice %us]", secs ? secs : 1u);
        printAt(sx, cy, aud, LEFT, TOP);
        cy += fontSmall.lineHeight() + 2;
    }
    if (info.has_transcript && cy < (int16_t)height() - 10) {
        printWrapped(sx, cy, sw, info.transcript);
    } else if (canvas->has_remix_placeholder && cy < (int16_t)height() - 10) {
        printWrapped(sx, cy, sw, "Remix: view in BlipHop app");
    } else if (canvas->has_unsupported_photo && cy < (int16_t)height() - 10) {
        printWrapped(sx, cy, sw, "HD photo: view in BlipHop app");
    }
}

} // namespace NicheGraphics::InkHUD

#endif /* MESHTASTIC_INCLUDE_INKHUD && USE_PICTOMESH */
