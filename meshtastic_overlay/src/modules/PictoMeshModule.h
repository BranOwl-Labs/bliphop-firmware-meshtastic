/**
 * PictoMeshModule â€” Meshtastic SinglePortModule for Heltec MeshPocket Gen 1
 *
 * 1. Listens passively on meshtastic_PortNum_PRIVATE_APP (256), filters for "PM" magic,
 *    feeds incoming canvas/media packets into the static zero-malloc bliphop_core
 *    reassembler, and ALWAYS returns ProcessMessage::CONTINUE for RF traffic so packets
 *    still forward over BLE to Android PictoMesh and route normally across the mesh.
 * 2. Handles local phone-to-radio EXT_CONTROL (pktType=6) RPCs addressed strictly to
 *    self (isFromUs && isToUs) for capability discovery, zero-reboot preset quick-switch,
 *    and RAM-only temporary preset scanning with an automatic revert watchdog.
 *
 * Guarded by #ifdef USE_PICTOMESH (enabled in MeshPocket platformio.ini).
 */
#pragma once

#include "configuration.h"
#ifdef USE_PICTOMESH

#include "SinglePortModule.h"
#include "concurrency/OSThread.h"
#include "pm_types.h"
#include "pm_basemap.h"
#include "pm_dm_ack.h"
#include "pm_reasm.h"
#include "pm_render.h"

#include <stdint.h>

class PictoMeshModule : public SinglePortModule, private concurrency::OSThread
{
  public:
    PictoMeshModule();

    /** Singleton accessor for InkHUD PictoMeshApplet. */
    static PictoMeshModule *instance();

    /** Snapshot metadata rendered in the InkHUD right-hand sidebar. */
    struct DisplaySummary {
        bool     has_message;
        bool     has_visual;
        bool     is_complete;
        bool     is_canceled;
        bool     is_direct;
        bool     is_sensitive;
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

    /** Returns true if the latest message is a direct DM or on a private encrypted channel (eligible for autoshow). */
    bool latestIsPrivateOrDirect() const;

    /** Returns true when a temporary RAM-only preset scan dwell is currently active. */
    bool isTempPresetActive() const { return temp_active_; }

    /** Returns true when the radio is currently hopped onto a transient RAM-only burst preset/slot. */
    static bool isBurstActive();

    /** Called from PhoneAPI::close() whenever a BLE/WiFi/Serial client disconnects. */
    static void onPhoneApiDisconnected();

    /**
     * Router::send() gate while hopped onto a transient burst slot:
     * allows only locally originated PictoMesh PRIVATE_APP frames (forcing hop_limit=0, want_ack=false)
     * and drops background telemetry/position/NodeInfo/rebroadcast frames so nothing leaks off-slot.
     */
    static bool allowOutboundTxDuringBurst(meshtastic_MeshPacket *p);

    /**
     * Passive airspace survey hook called from Router.cpp on RX_SRC_RADIO packets
     * (both pre-filter duplicates and post-decode unique/foreign-encrypted packets).
     */
    static void observeAirspacePacket(const meshtastic_MeshPacket *p, bool is_duplicate, uint32_t toa_ms);

    /**
     * Returns pointer to the validated active PMBM v1 vector basemap buffer (if loaded),
     * setting [len_out] and [hdr_out]. Lazily loads /prefs/pm_basemap.bin after FSCom init.
     */
    const uint8_t *basemapData(size_t *len_out, pm_basemap_header_t *hdr_out = nullptr);

    /** Monotonic revision counter bumped whenever basemap is updated or cleared. */
    uint32_t basemapRevision() const { return basemap_revision_; }

    /** Exact active InkHUD map viewport (center + padded width/height in meters) shared with Android. */
    struct MapViewport {
        bool     valid = false;
        int32_t  center_lat_e7 = 0;
        int32_t  center_lng_e7 = 0;
        uint16_t half_w_m = 0;
        uint16_t half_h_m = 0;
    };

    /** Computes the exact {ourNode} U {local inlier nodes} bounding box for InkHUD (aspect = W/H). */
    static MapViewport computeMapViewport(float aspect = 250.0f / 122.0f);

    /** Records the exact viewport last rendered by MapApplet so phone queries match 1:1. */
    void setLastRenderedViewport(float center_lat, float center_lng, uint32_t width_m, uint32_t height_m);

  protected:
    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;
    int32_t runOnce() override;

  private:
    static bool isPrivateEncryptedChannel(uint8_t channel_index);
    static bool isPresetValidForCurrentRegion(meshtastic_Config_LoRaConfig_ModemPreset preset);
    static bool isRadioBusyTx();
    static bool isRadioBusyRxOrTx();
    static uint8_t computeCurrentSlot1Based();
    static uint8_t presetSpeedRank(uint8_t preset);
    static uint16_t burstPacingMsForPreset(uint8_t preset);

    void resolveSenderLabel(const pm_reasm_slot_t *slot, char *out, size_t out_cap) const;
    void handleLocalExtControl(uint16_t req_msg_id, const uint8_t *body, size_t body_len);
    void handleOtaBurstControl(const meshtastic_MeshPacket &mp, const uint8_t *body, size_t body_len);
    void sendLocalExtReply(uint16_t msg_id, const uint8_t *body, size_t body_len);
    void sendCapsReply(uint16_t req_msg_id);
    void sendWallStatusReply(uint16_t req_msg_id);
    void sendPresetAck(uint16_t req_msg_id, uint8_t reply_to_sub, uint8_t status);
    void sendBurstReadyEvent(uint16_t burst_id, uint8_t status, uint8_t active_preset, uint8_t active_slot,
                             uint8_t decline_reason, uint16_t pacing_ms, int8_t measured_rssi);
    void sendOtaBurstOffer(uint8_t action, uint16_t burst_id, uint8_t flags, uint8_t target_preset, uint8_t target_slot,
                           uint8_t dwell_sec, uint8_t start_delay_ds, uint16_t msg_id, uint8_t total_pkts,
                           int8_t snr_q4, int8_t rssi_dbm, NodeNum to_node, ChannelIndex ch, bool is_direct);
    void sendOtaBurstReply(uint8_t action, uint16_t burst_id, uint8_t selected_preset, uint8_t decline_reason,
                           NodeNum to_node, ChannelIndex ch, bool is_direct);
    bool applyBurstRamTuning(uint8_t target_preset, uint8_t target_slot);
    void revertBurst(uint8_t notify_status, uint8_t decline_reason, bool notify_phone);
    bool canEnterBurstDuty(uint32_t now_ms) const;
    uint8_t sniffQuietestCandidateSlot(uint8_t target_preset, const uint8_t *cands, uint8_t cand_count,
                                       int8_t *measured_rssi_out);
    int32_t stepBurstStateMachine(uint32_t now_ms);
    void sendBasemapAck(uint16_t req_msg_id, uint8_t status, uint8_t state, uint16_t offset_or_total);
    void loadBasemapFromFs();
    bool saveBasemapToFs();
    void clearBasemap(bool remove_fs);
    void sendSurveyReply(uint16_t req_msg_id, bool reset_after_read);
    void resetSurveyCounters();
    void recordAirspacePacket(const meshtastic_MeshPacket *p, bool is_duplicate, uint32_t toa_ms);
    bool checkReconfigureHealth(meshtastic_CriticalErrorCode prev_err, uint32_t prev_err_addr);
    void revertTempPreset(uint8_t reply_to_sub, uint16_t req_msg_id, bool notify_phone);
    bool isBlipHopClientConnected() const;
    void observeInboundDmForRadioAck(const meshtastic_MeshPacket &mp, const uint8_t *bytes, size_t len, uint32_t now_ms);
    void sendRadioDmAckAction(const pm_dm_action_t &action);

    struct AirspaceCounters {
        uint32_t started_ms = 0;
        uint32_t rx_bad_base = 0;
        uint32_t total_rx_pkts = 0;
        uint32_t total_rx_toa_ms = 0;
        uint32_t dup_pkts = 0;
        uint32_t dup_toa_ms = 0;
        uint32_t rebroadcast_pkts = 0;
        uint32_t rebroadcast_toa_ms = 0;
        uint32_t public_broadcast_pkts = 0;
        uint32_t private_group_pkts = 0;
        uint32_t direct_unicast_pkts = 0;
        uint32_t via_mqtt_pkts = 0;
        uint32_t pictomesh_pkts = 0;
        uint32_t pictomesh_toa_ms = 0;
        uint32_t text_pkts = 0;
        uint32_t text_toa_ms = 0;
        uint32_t telemetry_pkts = 0;
        uint32_t telemetry_toa_ms = 0;
        uint32_t position_pkts = 0;
        uint32_t position_toa_ms = 0;
        uint32_t nodeinfo_pkts = 0;
        uint32_t nodeinfo_toa_ms = 0;
        uint32_t control_pkts = 0;
        uint32_t control_toa_ms = 0;
        uint32_t foreign_enc_pkts = 0;
        uint32_t foreign_enc_toa_ms = 0;
        uint32_t other_decoded_pkts = 0;
        uint32_t other_decoded_toa_ms = 0;
    };

    static PictoMeshModule *singleton_;

    /* Static zero-malloc working state in .bss (keeps ~25 KiB off the nRF52840 C++ heap!) */
    static pm_scratch_t scratch_;
    static pm_reasm_t   reasm_;
    static pm_canvas_t  canvas_;
    static uint8_t      basemap_buf_[PM_BASEMAP_MAX_BYTES];
    AirspaceCounters    survey_;

    /* Compact phone-pushed PMBM v1 vector basemap metadata (persisted to /prefs/pm_basemap.bin) */
    uint16_t            basemap_len_ = 0;
    bool                basemap_valid_ = false;
    bool                basemap_fs_checked_ = false;
    pm_basemap_header_t basemap_hdr_ = {};
    uint32_t            basemap_revision_ = 0;

    /* Active chunked BLE basemap upload state */
    bool        bm_rx_active_ = false;
    uint16_t    bm_rx_expected_len_ = 0;
    uint16_t    bm_rx_received_len_ = 0;
    uint32_t    bm_rx_expected_crc_ = 0;
    MapViewport last_view_ = {};

    uint32_t revision_ = 0;
    uint32_t rendered_revision_ = 0;
    uint32_t last_update_ms_ = 0;

    /* RAM-only temporary preset scan state + watchdog (never persisted to flash) */
    bool temp_active_ = false;
    uint32_t temp_expires_ms_ = 0;
    bool scan_probe_window_active_ = false;
    bool scan_probe_saw_tx_ = false;
    uint32_t scan_probe_tx_until_ms_ = 0;
    uint32_t last_probe_ms_by_preset_[10] = {0};
    uint32_t last_quick_commit_ms_ = 0;
    meshtastic_Config_LoRaConfig saved_lora_ = meshtastic_Config_LoRaConfig_init_zero;
    ChannelIndex saved_primary_ch_index_ = 0;
    meshtastic_Channel saved_primary_ch_ = meshtastic_Channel_init_zero;

    /* RAM-only Proposal A Burst Hopping state machine (never written to flash) */
    enum BurstPhase : uint8_t {
        BURST_IDLE = 0,
        BURST_TX_WAIT_OFFER_DONE = 1,
        BURST_TX_WAIT_ACK = 2,
        BURST_TX_WAIT_PONG = 3,
        BURST_TX_ACTIVE = 4,
        BURST_TX_ACK_TAIL = 5,
        BURST_RX_WAIT_ACK_TX = 6,
        BURST_RX_WAIT_PING = 7,
        BURST_RX_ACTIVE = 8,
        BURST_RX_ACK_TAIL = 9,
    };

    struct BurstState {
        BurstPhase phase = BURST_IDLE;
        bool hopped = false;
        bool is_direct = true;
        bool is_no_ack_cue = false;
        bool saw_tx_start = false;
        bool rx_saw_data = false;
        uint16_t burst_id = 0;
        uint16_t msg_id = 0;
        uint8_t total_pkts = 0;
        uint8_t target_preset = 0;
        uint8_t target_slot = 0;
        uint8_t dwell_sec = 10;
        int8_t measured_rssi = -128;
        NodeNum peer_node = 0;
        ChannelIndex channel = 0;
        uint32_t hop_started_ms = 0;
        uint32_t phase_deadline_ms = 0;
        uint32_t hard_deadline_ms = 0;
        uint32_t ping_send_at_ms = 0;
        bool ping_sent = false;
        uint32_t last_hop_end_ms = 0;
        uint32_t duty_window_start_ms = 0;
        uint32_t duty_hopped_ms = 0;
        meshtastic_Config_LoRaConfig saved_lora = meshtastic_Config_LoRaConfig_init_zero;
    };

    BurstState burst_;
    bool burst_policy_enabled_ = true;

    /* Phase 3: 224 B static RAM tracker for radio-side DM partial NACK (0x01) & RADIO_ONLY ACK (0x13) */
    pm_dm_tracker_t dm_tracker_;
    bool bliphop_client_connected_ = false;
};

#endif /* USE_PICTOMESH */
