/**
 * PictoMeshModule — Meshtastic SinglePortModule for Heltec MeshPocket Gen 1
 *
 * Listens passively on meshtastic_PortNum_PRIVATE_APP (256), filters for "PM" magic,
 * feeds packets into the static zero-malloc pictomesh_core reassembler, and ALWAYS
 * returns ProcessMessage::CONTINUE so packets still forward over BLE to the Android
 * PictoMesh app and route normally across the mesh.
 *
 * Guarded by #ifdef USE_PICTOMESH (enabled in MeshPocket platformio.ini).
 */
#pragma once

#include "configuration.h"
#ifdef USE_PICTOMESH

#include "SinglePortModule.h"
#include "pm_types.h"
#include "pm_reasm.h"
#include "pm_render.h"

#include <stdint.h>

class PictoMeshModule : public SinglePortModule
{
  public:
    PictoMeshModule();

    /** Singleton accessor for InkHUD PictoMeshApplet. */
    static PictoMeshModule *instance();

    /** Snapshot metadata rendered in the InkHUD right-hand sidebar. */
    struct DisplaySummary {
        bool     has_message;
        bool     is_complete;
        bool     is_canceled;
        bool     is_direct;
        bool     has_audio;
        uint16_t audio_duration_ms;
        bool     has_transcript;
        uint8_t  channel;
        uint8_t  received_packets;
        uint8_t  total_packets;
        uint16_t msg_id;
        uint32_t sender_node_num;
        uint32_t rx_epoch_sec;
        uint32_t revision;
        char     sender_label[PM_SENDER_NAME_MAX + 1];
        char     transcript[PM_TRANSCRIPT_MAX + 1];
    };

    /** Returns true if a newer canvas/status revision is ready since [last_rev]. */
    bool hasNewerRevision(uint32_t last_rev) const { return revision_ != last_rev; }

    /**
     * Renders the latest active PictoMesh slot into the static 122x122 1-bit canvas
     * buffer (deferring Mini-JBIG decoding out of radio RX into InkHUD render time).
     * Returns pointer to the static pm_canvas_t and populates [summary_out].
     */
    const pm_canvas_t *renderLatest(DisplaySummary *summary_out);

    /** Returns monotonic revision counter (increments on every valid PictoMesh update). */
    uint32_t revision() const { return revision_; }

    /** Returns millis() timestamp of the most recent ingested PictoMesh packet. */
    uint32_t lastUpdateMs() const { return last_update_ms_; }

    /** Returns true if the latest message is fully assembled or canceled (ready for immediate redraw). */
    bool latestIsCompleteOrCanceled() const;

  protected:
    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;

  private:
    static bool isPrivateEncryptedChannel(uint8_t channel_index);
    void resolveSenderLabel(const pm_reasm_slot_t *slot, char *out, size_t out_cap) const;

    static PictoMeshModule *singleton_;

    /* Static zero-malloc working state (~20 KB total SRAM) */
    pm_scratch_t scratch_;
    pm_reasm_t   reasm_;
    pm_canvas_t  canvas_;

    uint32_t revision_ = 0;
    uint32_t rendered_revision_ = 0;
    uint32_t last_update_ms_ = 0;
};

#endif /* USE_PICTOMESH */
