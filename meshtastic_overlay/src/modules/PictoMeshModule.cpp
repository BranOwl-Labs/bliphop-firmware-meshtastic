/**
 * PictoMeshModule — Meshtastic SinglePortModule Implementation
 */
#include "PictoMeshModule.h"
#ifdef USE_PICTOMESH

#include "Channels.h"
#include "NodeDB.h"
#include "RTC.h"
#include "pm_wire.h"

#include <Arduino.h>
#include <cstdio>
#include <cstring>

PictoMeshModule *PictoMeshModule::singleton_ = nullptr;

PictoMeshModule::PictoMeshModule()
    : SinglePortModule("PictoMesh", meshtastic_PortNum_PRIVATE_APP)
{
    pm_reasm_init(&reasm_);
    memset(&canvas_, 0, sizeof(canvas_));
    singleton_ = this;
}

PictoMeshModule *PictoMeshModule::instance()
{
    return singleton_;
}

bool PictoMeshModule::isPrivateEncryptedChannel(uint8_t channel_index)
{
    const meshtastic_Channel &ch = channels.getByIndex(channel_index);
    /* Meshtastic default public key is 1-byte PSK == 0x01 ("AQ==").
     * Treat 16-byte (AES-128) or 32-byte (AES-256) PSKs as private encrypted group channels (C-1). */
    return ch.settings.psk.size >= 16;
}

ProcessMessage PictoMeshModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    if (mp.which_payload_variant != meshtastic_MeshPacket_decoded_tag) {
        return ProcessMessage::CONTINUE;
    }

    const uint8_t *bytes = mp.decoded.payload.bytes;
    size_t len = mp.decoded.payload.size;

    /* Fast-path ignore for non-PictoMesh PRIVATE_APP traffic */
    if (!pm_is_picto_packet(bytes, len)) {
        return ProcessMessage::CONTINUE;
    }

    const uint32_t now_ms = millis();
    const bool is_priv_ch = isPrivateEncryptedChannel(mp.channel);

    pm_ingest_result_t res = pm_reasm_ingest(
        &reasm_,
        &scratch_,
        bytes,
        len,
        mp.from,
        mp.channel,
        is_priv_ch,
        now_ms
    );

    if (res.status == PM_OK && res.slot_index >= 0) {
        revision_++;
        last_update_ms_ = now_ms;
    }

    /* CRITICAL: Always return CONTINUE so packets still forward over BLE to Android
     * PictoMesh and continue normal mesh routing. */
    return ProcessMessage::CONTINUE;
}

bool PictoMeshModule::latestIsCompleteOrCanceled() const
{
    const pm_reasm_slot_t *slot = pm_reasm_latest(&reasm_);
    if (!slot) return false;
    return slot->is_canceled || pm_reasm_slot_is_complete(slot);
}

void PictoMeshModule::resolveSenderLabel(const pm_reasm_slot_t *slot, char *out, size_t out_cap) const
{
    if (!out || out_cap == 0) return;
    if (slot->meta.has_sender_name && slot->meta.sender_name[0] != '\0') {
        strncpy(out, slot->meta.sender_name, out_cap - 1);
        out[out_cap - 1] = '\0';
        return;
    }
    const meshtastic_NodeInfoLite *node = nodeDB->getMeshNode(slot->sender_node_num);
    if (node && node->has_user && node->user.short_name[0] != '\0') {
        strncpy(out, node->user.short_name, out_cap - 1);
        out[out_cap - 1] = '\0';
        return;
    }
    snprintf(out, out_cap, "!%08lx", (unsigned long)slot->sender_node_num);
}

const pm_canvas_t *PictoMeshModule::renderLatest(DisplaySummary *summary_out)
{
    const pm_reasm_slot_t *slot = pm_reasm_latest(&reasm_);
    if (summary_out) {
        memset(summary_out, 0, sizeof(*summary_out));
    }
    if (!slot) {
        return nullptr;
    }

    /* Re-render canvas (including Mini-JBIG decode into scratch_) only when revision changed */
    if (rendered_revision_ != revision_) {
        pm_render_slot(&reasm_, reasm_.latest_slot, 0u, &scratch_, &canvas_);
        rendered_revision_ = revision_;
    }

    if (summary_out) {
        summary_out->has_message = true;
        summary_out->is_complete = pm_reasm_slot_is_complete(slot);
        summary_out->is_canceled = slot->is_canceled;
        summary_out->is_direct = slot->is_direct;
        summary_out->has_audio = slot->has_audio;
        summary_out->audio_duration_ms = slot->audio_duration_ms;
        summary_out->has_transcript = slot->has_transcript;
        summary_out->channel = slot->channel;
        summary_out->received_packets = slot->received_count;
        summary_out->total_packets = slot->total_packets;
        summary_out->msg_id = slot->msg_id;
        summary_out->sender_node_num = slot->sender_node_num;
        summary_out->rx_epoch_sec = getValidTime(RTCQualityFromNet);
        summary_out->revision = revision_;
        resolveSenderLabel(slot, summary_out->sender_label, sizeof(summary_out->sender_label));
        if (slot->has_transcript) {
            strncpy(summary_out->transcript, slot->transcript, sizeof(summary_out->transcript) - 1);
        }
    }

    return &canvas_;
}

#endif /* USE_PICTOMESH */
