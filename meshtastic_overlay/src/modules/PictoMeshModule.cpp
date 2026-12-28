/**
 * PictoMeshModule — Meshtastic SinglePortModule Implementation
 */
#include "PictoMeshModule.h"
#ifdef USE_PICTOMESH

#include "Channels.h"
#include "FSCommon.h"
#include "MeshRadio.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "RTC.h"
#include "SPILock.h"
#include "airtime.h"
#include "gps/GeoCoord.h"
#include "main.h"
#include "mesh/RadioLibInterface.h"
#include "mesh/mesh-pb-constants.h"
#include "pm_wire.h"

#if !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)
#include "DoodleWallModule.h"
#endif

#ifdef MESHTASTIC_INCLUDE_INKHUD
#include "graphics/niche/InkHUD/Applets/User/PictoMeshApplet.h"
#include "graphics/niche/InkHUD/InkHUD.h"
#endif

#include <Arduino.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
constexpr uint8_t kExtPktType = 6u; /* PM_PKT_EXT_CONTROL */

/* Local phone <-> radio EXT_CONTROL sub-opcodes (0x80..0x8F reserved for local FW RPCs; never RF) */
constexpr uint8_t kExtBurstPolicy       = 0x80u;
constexpr uint8_t kExtCapsQuery         = 0x81u;
constexpr uint8_t kExtCapsResp          = 0x82u;
constexpr uint8_t kExtTempPresetSet     = 0x83u;
constexpr uint8_t kExtTempPresetRevert  = 0x84u;
constexpr uint8_t kExtQuickPresetCommit = 0x85u;
constexpr uint8_t kExtPresetAck         = 0x86u;
constexpr uint8_t kExtScanProbe         = 0x87u;
constexpr uint8_t kExtSurveyQuery       = 0x88u;
constexpr uint8_t kExtSurveyResp        = 0x89u;
constexpr uint8_t kExtBasemapBegin      = 0x8Au;
constexpr uint8_t kExtBasemapChunk      = 0x8Bu;
constexpr uint8_t kExtBasemapAck        = 0x8Cu;
constexpr uint8_t kExtBurstBegin        = 0x8Du;
constexpr uint8_t kExtBurstReady        = 0x8Eu;
constexpr uint8_t kExtBurstDone         = 0x8Fu;
constexpr uint8_t kExtWallConfig        = 0x90u;
constexpr uint8_t kExtWallStatus        = 0x91u;
constexpr uint8_t kExtReplyWatchdog     = 0xFFu;

constexpr uint8_t kWallActionQuery      = 0x00u;
constexpr uint8_t kWallActionDisable    = 0x01u;
constexpr uint8_t kWallActionEnable     = 0x02u;
constexpr uint8_t kWallActionClear      = 0x03u;

/* Over-the-air EXT_CONTROL burst sub-opcodes (hop_limit=0, want_ack=false) */
constexpr uint8_t kExtOtaBurstOffer     = 0x0Du;
constexpr uint8_t kExtOtaBurstReply     = 0x0Eu;

constexpr uint8_t kBurstOfferActionOffer = 0x01u;
constexpr uint8_t kBurstOfferActionPing  = 0x02u;
constexpr uint8_t kBurstOfferActionDone  = 0x03u;

constexpr uint8_t kBurstReplyActionAck     = 0x01u;
constexpr uint8_t kBurstReplyActionDecline = 0x02u;
constexpr uint8_t kBurstReplyActionPong    = 0x03u;

constexpr uint8_t kBurstFlagNoAckCue = 0x01u;
constexpr uint8_t kBurstFlagIsDirect = 0x02u;
constexpr uint8_t kBurstFlagSniffRssi = 0x04u;

constexpr uint8_t kBurstDeclineNone           = 0x00u;
constexpr uint8_t kBurstDeclineBusy           = 0x01u;
constexpr uint8_t kBurstDeclineLowLink        = 0x02u;
constexpr uint8_t kBurstDeclineDisabledByUser = 0x03u;
constexpr uint8_t kBurstDeclineNotAuthorized  = 0x04u;

constexpr uint8_t kFwBurstStatusReady      = 0x00u;
constexpr uint8_t kFwBurstStatusDeclined   = 0x01u;
constexpr uint8_t kFwBurstStatusTimeout    = 0x02u;
constexpr uint8_t kFwBurstStatusBusy       = 0x03u;
constexpr uint8_t kFwBurstStatusRadioError = 0x04u;
constexpr uint8_t kFwBurstStatusReverted   = 0x05u;
constexpr uint8_t kFwBurstStatusRxActive   = 0x06u;

constexpr uint8_t kFwBurstDoneSendOtaDone    = 0x01u;
constexpr uint8_t kFwBurstDoneAbortImmediate = 0x02u;

constexpr uint32_t kBurstCooldownMs       = 5000UL;
constexpr uint32_t kBurstDutyWindowMs     = 60000UL;
constexpr uint32_t kBurstMaxHopInWindowMs = 18000UL; /* <= 30% hopped duty cap */

constexpr uint8_t kCapQuickPresetSwitch = 0x01u;
constexpr uint8_t kCapTempPresetScan    = 0x02u;
constexpr uint8_t kCapScanProbe         = 0x04u;
constexpr uint8_t kCapAirspaceSurvey    = 0x08u;
constexpr uint8_t kCapVectorBasemap     = 0x10u;
constexpr uint8_t kCapDoodleWall        = 0x20u;
constexpr uint8_t kCapDmRadioAck        = 0x40u;
constexpr uint8_t kCapBurstHop          = 0x80u;

constexpr uint8_t kBasemapStateEmpty     = 0x00u;
constexpr uint8_t kBasemapStateReceiving = 0x01u;
constexpr uint8_t kBasemapStateLoaded    = 0x02u;
constexpr uint8_t kBasemapStateCommitted = 0x03u;

constexpr uint8_t kBasemapModeUpload = 0x00u;
constexpr uint8_t kBasemapModeClear  = 0x01u;
constexpr uint8_t kBasemapModeQuery  = 0x02u;

static const char *kBasemapFsPath = "/prefs/pm_basemap.bin";

constexpr uint8_t kSurveyFlagResetAfterRead = 0x01u;

constexpr uint8_t kStatusOk                        = 0x00u;
constexpr uint8_t kStatusInvalidPreset             = 0x01u;
constexpr uint8_t kStatusRegionBw                  = 0x02u;
constexpr uint8_t kStatusBusy                      = 0x03u;
constexpr uint8_t kStatusRegionChangeRequiresReboot = 0x04u;
constexpr uint8_t kStatusRadioError                = 0x05u;

constexpr uint8_t kTempFlagUsePublicDefault = 0x01u;
constexpr uint32_t kScanProbeCooldownMs = 15UL * 60UL * 1000UL;
constexpr uint32_t kQuickCommitDebounceMs = 2000UL;

uint32_t djb2Hash(const char *str)
{
    uint32_t h = 5381u;
    int c;
    while ((c = (unsigned char)*str++) != 0) {
        h = ((h << 5) + h) + (uint32_t)c;
    }
    return h;
}
} // namespace

PictoMeshModule *PictoMeshModule::singleton_ = nullptr;
pm_scratch_t     PictoMeshModule::scratch_;
pm_reasm_t       PictoMeshModule::reasm_;
pm_canvas_t      PictoMeshModule::canvas_;
uint8_t          PictoMeshModule::basemap_buf_[PM_BASEMAP_MAX_BYTES];

PictoMeshModule::PictoMeshModule()
    : SinglePortModule("PictoMesh", meshtastic_PortNum_PRIVATE_APP),
      concurrency::OSThread("PictoMeshCtl")
{
    /* Allow local phone -> own-radio ToRadio packets (isFromUs && isToUs) for EXT_CONTROL RPCs */
    loopbackOk = true;
    pm_reasm_init(&reasm_);
    pm_dm_tracker_init(&dm_tracker_);
    memset(&canvas_, 0, sizeof(canvas_));
    resetSurveyCounters();
    singleton_ = this;
    /* Sleep completely (0 wakeups) until a temporary preset scan activates the watchdog */
    setIntervalFromNow(INT32_MAX);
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

bool PictoMeshModule::isPresetValidForCurrentRegion(meshtastic_Config_LoRaConfig_ModemPreset preset)
{
    if (!myRegion) return false;
    float bw = 0.0f;
    uint8_t sf = 0, cr = 0;
    modemPresetToParams(preset, myRegion->wideLora, bw, sf, cr);
    if (bw <= 0.0f) return false;
    return (myRegion->freqEnd - myRegion->freqStart) >= (bw / 1000.0f);
}

bool PictoMeshModule::isRadioBusyTx()
{
    return RadioLibInterface::instance && RadioLibInterface::instance->isSending();
}

bool PictoMeshModule::isRadioBusyRxOrTx()
{
    if (!RadioLibInterface::instance) return false;
    return RadioLibInterface::instance->isSending() || RadioLibInterface::instance->isActivelyReceiving();
}

bool PictoMeshModule::isBurstActive()
{
    return singleton_ && singleton_->burst_.hopped;
}

void PictoMeshModule::onPhoneApiDisconnected()
{
    if (singleton_) {
        singleton_->bliphop_client_connected_ = false;
    }
}

bool PictoMeshModule::isBlipHopClientConnected() const
{
    if (!bliphop_client_connected_) return false;
    if (service && service->api_state == MeshService::STATE_DISCONNECTED) {
        return false;
    }
    return true;
}

void PictoMeshModule::sendRadioDmAckAction(const pm_dm_action_t &action)
{
    if (action.kind == PM_DM_ACTION_NONE || !router || !service) return;
    if (temp_active_ || !config.lora.tx_enabled) return;
    /* Never transmit a DM ACK/NACK onto a DIFFERENT peer's active burst slot */
    if (burst_.hopped && burst_.peer_node != action.to_node) return;
    if (!burst_.hopped && airTime && (!airTime->isTxAllowedChannelUtil(false) || !airTime->isTxAllowedAirUtil())) {
        LOG_INFO("PictoMesh: deferred/skipped radio DM ACK due to duty-cycle limit");
        return;
    }

    meshtastic_MeshPacket *p = router->allocForSending();
    if (!p) return;

    size_t encoded = 0u;
    if (action.kind == PM_DM_ACTION_SEND_NACK) {
        encoded = pm_dm_encode_nack(action.msg_id, action.missing_seqs, action.missing_count,
                                    p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes));
    } else if (action.kind == PM_DM_ACTION_SEND_RADIO_ACK) {
        encoded = pm_dm_encode_radio_ack(action.msg_id, action.flags,
                                         p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes));
    }

    if (encoded == 0u) {
        packetPool.release(p);
        return;
    }

    p->to = action.to_node;
    p->channel = action.channel;
    p->want_ack = false;
    p->pki_encrypted = true;
    p->priority = meshtastic_MeshPacket_Priority_RELIABLE;
    if (burst_.hopped) {
        p->hop_limit = 0;
    }
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_PRIVATE_APP;
    p->decoded.payload.size = (pb_size_t)encoded;

    service->sendToMesh(p);
    if (action.kind == PM_DM_ACTION_SEND_NACK) {
        LOG_INFO("PictoMesh: radio DM NACK (0x01) msg=#%u missing=%u to=0x%08lx (%s)",
                 (unsigned)action.msg_id, (unsigned)action.missing_count, (unsigned long)action.to_node,
                 burst_.hopped ? "burst" : "home");
    } else {
        LOG_INFO("PictoMesh: radio DM RADIO_ONLY ACK (0x13) msg=#%u flags=0x%02x to=0x%08lx (%s)",
                 (unsigned)action.msg_id, (unsigned)action.flags, (unsigned long)action.to_node,
                 burst_.hopped ? "burst" : "home");
    }
}

void PictoMeshModule::observeInboundDmForRadioAck(const meshtastic_MeshPacket &mp, const uint8_t *bytes, size_t len,
                                                  uint32_t now_ms)
{
    if (!bytes || len < PM_HEADER_BYTES) return;
    const uint8_t ver = (bytes[2] >> 6) & 0x03u;
    const uint8_t pkt_type = (bytes[2] >> 3) & 0x07u;
    const bool wire_is_direct = (bytes[2] & PM_FLAG_IS_DIRECT) != 0u;
    if (ver != PM_PROTOCOL_VERSION || pkt_type != PM_PKT_CANVAS_DATA || !wire_is_direct) return;

    /* Strictly require an authenticated over-the-air PKI DM addressed directly to us */
    const NodeNum myNum = nodeDB ? nodeDB->getNodeNum() : 0u;
    if (mp.via_mqtt || !mp.pki_encrypted || myNum == 0u || isBroadcast(mp.to) || mp.to != myNum) return;

    const meshtastic_NodeInfoLite *sender_node = nodeDB ? nodeDB->getMeshNode(mp.from) : nullptr;
    if (sender_node && sender_node->is_ignored) return;

    const uint16_t msg_id = (uint16_t)(((uint16_t)bytes[3] << 8) | bytes[4]);
    const uint8_t seq = bytes[5];
    const uint8_t total = bytes[6];
    const bool via_burst = burst_.hopped && burst_.is_direct && mp.from == burst_.peer_node &&
                           (burst_.phase == BURST_RX_ACTIVE || burst_.phase == BURST_RX_WAIT_PING ||
                            burst_.phase == BURST_RX_ACK_TAIL);

    if (pm_dm_tracker_observe_chunk(&dm_tracker_, mp.from, mp.channel, msg_id, seq, total,
                                    via_burst, mp.want_ack, isBlipHopClientConnected(), now_ms)) {
        setIntervalFromNow(50);
    }
}

bool PictoMeshModule::allowOutboundTxDuringBurst(meshtastic_MeshPacket *p)
{
    if (!singleton_ || !singleton_->burst_.hopped) return true;
    if (!p) return false;
    const NodeNum myNum = nodeDB ? nodeDB->getNodeNum() : 0u;
    const bool fromUs = (p->from == 0u) || (myNum != 0u && p->from == myNum);
    if (!fromUs) return false; /* Suppress FloodingRouter rebroadcasts while hopped */
    if (p->which_payload_variant != meshtastic_MeshPacket_decoded_tag) return false;
    if (p->decoded.portnum != meshtastic_PortNum_PRIVATE_APP) return false;
    if (!pm_is_picto_packet(p->decoded.payload.bytes, p->decoded.payload.size)) return false;

    const uint8_t *raw = p->decoded.payload.bytes;
    const size_t raw_len = p->decoded.payload.size;
    const uint8_t pkt_type = (raw_len >= 3u) ? ((raw[2] >> 3) & 0x07u) : 0u;
    const uint8_t ext_sub = (pkt_type == kExtPktType && raw_len >= 8u) ? raw[7] : 0u;

    /* Half-duplex RX protection: while receiving an inbound burst, never let unrelated phone
     * chat/reaction/profile TX fire on the burst slot and deafen incoming burst chunks! */
    if (singleton_->burst_.phase == BURST_RX_WAIT_PING || singleton_->burst_.phase == BURST_RX_ACTIVE) {
        if (pkt_type != kExtPktType || ext_sub != kExtOtaBurstReply) {
            return false;
        }
    } else if (singleton_->burst_.phase == BURST_RX_ACK_TAIL) {
        /* Ack tail allows only fast NACK (pktType=1) or EXT_CONTROL (e.g. EXT_DM_ACK / burst reply). */
        if (pkt_type != 1u && pkt_type != kExtPktType) {
            return false;
        }
    }

    /* Enforce zero ReliableRouter ghost retransmissions and zero repeater flooding on burst slot */
    p->want_ack = false;
    p->hop_limit = 0;

    if (singleton_->burst_.phase == BURST_TX_ACTIVE) {
        const uint32_t idle_ms = (singleton_->burst_.target_preset == meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO ||
                                  singleton_->burst_.target_preset == meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST)
                                     ? 2500UL
                                     : 4500UL;
        singleton_->burst_.phase_deadline_ms = millis() + idle_ms;
    }
    return true;
}

uint8_t PictoMeshModule::presetSpeedRank(uint8_t preset)
{
    switch (preset) {
    case meshtastic_Config_LoRaConfig_ModemPreset_VERY_LONG_SLOW: return 0u;
    case meshtastic_Config_LoRaConfig_ModemPreset_LONG_SLOW:      return 1u;
    case meshtastic_Config_LoRaConfig_ModemPreset_LONG_MODERATE:  return 2u;
    case meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST:      return 3u;
    case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW:    return 4u;
    case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST:    return 5u;
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW:     return 6u;
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST:     return 7u;
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO:    return 8u;
    default:                                                      return 3u;
    }
}

uint16_t PictoMeshModule::burstPacingMsForPreset(uint8_t preset)
{
    switch (preset) {
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO: return 140u;
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST:  return 280u;
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW:  return 480u;
    case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST: return 750u;
    case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW: return 1300u;
    default:                                                   return 2200u;
    }
}

uint8_t PictoMeshModule::computeCurrentSlot1Based()
{
    if (!myRegion) return (uint8_t)(config.lora.channel_num & 0xFFu);
    float bw = 0.0f;
    uint8_t sf = 0, cr = 0;
    if (config.lora.use_preset) {
        modemPresetToParams(config.lora.modem_preset, myRegion->wideLora, bw, sf, cr);
    } else {
        bw = (config.lora.bandwidth > 0) ? (float)config.lora.bandwidth : 250.0f;
    }
    if (bw <= 0.0f) return 0;
    uint32_t numChannels = (uint32_t)floor((myRegion->freqEnd - myRegion->freqStart) / (myRegion->spacing + (bw / 1000.0f)));
    if (numChannels == 0) return 0;
    const char *channelName = channels.getName(channels.getPrimaryIndex());
    uint32_t zeroBased = (config.lora.channel_num ? (config.lora.channel_num - 1u) : djb2Hash(channelName)) % numChannels;
    return (uint8_t)((zeroBased + 1u) & 0xFFu);
}

bool PictoMeshModule::checkReconfigureHealth(meshtastic_CriticalErrorCode prev_err, uint32_t prev_err_addr)
{
    const bool new_err = (error_code != meshtastic_CriticalErrorCode_NONE) &&
                         (error_code != prev_err || error_address != prev_err_addr);
    if (new_err) {
        LOG_ERROR("PictoMesh: radio reconfigure raised critical error %d (addr=%lu); scheduling safe reboot",
                  (int)error_code, (unsigned long)error_address);
        rebootAtMsec = millis() + 2000UL;
        return false;
    }
    return true;
}

int32_t PictoMeshModule::runOnce()
{
    const uint32_t now = millis();
    int32_t burst_next = INT32_MAX;
    if (burst_.phase != BURST_IDLE) {
        burst_next = stepBurstStateMachine(now);
    }

    /* Phase 3: Poll radio-side DM NACK / RADIO_ONLY ACK timers (zero wakeups when idle) */
    const bool suppress_burst_tx = (burst_.phase == BURST_RX_ACTIVE || burst_.phase == BURST_RX_WAIT_PING);
    pm_dm_action_t dm_act = {};
    uint32_t dm_next_ms = 0u;
    bool burst_needs_ack_tail = false;
    if (pm_dm_tracker_poll(&dm_tracker_, isBlipHopClientConnected(), suppress_burst_tx, now,
                           &dm_act, &dm_next_ms, &burst_needs_ack_tail)) {
        sendRadioDmAckAction(dm_act);
    } else if (burst_needs_ack_tail && burst_.phase == BURST_RX_ACTIVE && burst_.is_direct) {
        /* Fallback if BURST_OFFER(DONE) dropped on RF after seq == total - 1: enter ACK tail & emit now */
        burst_.phase = BURST_RX_ACK_TAIL;
        burst_.phase_deadline_ms = now + 700UL;
        if (pm_dm_tracker_poll(&dm_tracker_, isBlipHopClientConnected(), false, now,
                               &dm_act, &dm_next_ms, nullptr)) {
            sendRadioDmAckAction(dm_act);
        }
        if (burst_next > 60) burst_next = 60;
    }
    const int32_t dm_next = (dm_next_ms > 0u) ? (int32_t)((dm_next_ms > 60000u) ? 60000u : dm_next_ms) : INT32_MAX;
    int32_t next_ms = (burst_next < dm_next) ? burst_next : dm_next;

    if (!temp_active_) {
        scan_probe_window_active_ = false;
        scan_probe_saw_tx_ = false;
        return next_ms;
    }

    /* Close brief single-probe TX window as soon as the probe finishes TX or window expires */
    if (scan_probe_window_active_) {
        const bool tx_now = isRadioBusyTx();
        if (tx_now) {
            scan_probe_saw_tx_ = true;
        }
        const bool expired = (int32_t)(now - scan_probe_tx_until_ms_) >= 0;
        if ((scan_probe_saw_tx_ && !tx_now) || expired) {
            config.lora.tx_enabled = false;
            scan_probe_window_active_ = false;
            scan_probe_saw_tx_ = false;
            LOG_INFO("PictoMesh: closed scan probe TX window (passive RX resumed)");
        }
    }

    int32_t temp_next = scan_probe_window_active_ ? 200 : 500;
    if ((int32_t)(now - temp_expires_ms_) >= 0) {
        if (isRadioBusyTx()) {
            temp_next = 250; /* Let any in-flight probe finish cleanly before reverting */
        } else {
            LOG_INFO("PictoMesh: temp preset TTL expired, reverting to home preset");
            revertTempPreset(kExtReplyWatchdog, 1u, true);
            temp_next = INT32_MAX;
        }
    }
    return (next_ms < temp_next) ? next_ms : temp_next;
}

void PictoMeshModule::sendLocalExtReply(uint16_t msg_id, const uint8_t *body, size_t body_len)
{
    if (!service || !nodeDB) return;
    if (7u + body_len > sizeof(meshtastic_Data_payload_t::bytes)) return;

    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p) return;

    const NodeNum myNum = nodeDB->getNodeNum();
    p->from = myNum;
    p->to = myNum;
    p->want_ack = false;
    p->hop_limit = 0;
    p->decoded.portnum = meshtastic_PortNum_PRIVATE_APP;

    uint8_t *out = p->decoded.payload.bytes;
    out[0] = 0x50u; /* 'P' */
    out[1] = 0x4Du; /* 'M' */
    /* ver=1 (0x40) | pktType=6 (0x30) | hasOrigSender=0 | isDirect=1 (0x02) | deflated=0 */
    out[2] = (uint8_t)((1u << 6) | (kExtPktType << 3) | 0x02u);
    out[3] = (uint8_t)((msg_id >> 8) & 0xFFu);
    out[4] = (uint8_t)(msg_id & 0xFFu);
    out[5] = 0u; /* seq */
    out[6] = 1u; /* total */
    if (body_len > 0 && body) {
        memcpy(out + 7u, body, body_len);
    }
    p->decoded.payload.size = (pb_size_t)(7u + body_len);

    service->sendToPhone(p);
}

void PictoMeshModule::sendCapsReply(uint16_t req_msg_id)
{
    const uint8_t home_preset = temp_active_ ? (uint8_t)saved_lora_.modem_preset : (uint8_t)config.lora.modem_preset;
    const uint8_t max_burst = isPresetValidForCurrentRegion(meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO)
        ? (uint8_t)meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO
        : (uint8_t)meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST;

    uint8_t resp[10];
    resp[0] = kExtCapsResp;
    resp[1] = 1u; /* protoVersion */
    uint8_t caps = (uint8_t)(kCapQuickPresetSwitch | kCapTempPresetScan | kCapScanProbe |
                             kCapAirspaceSurvey | kCapDmRadioAck | kCapBurstHop);
#ifdef MESHTASTIC_INCLUDE_INKHUD
    caps |= kCapVectorBasemap;
#endif
#if !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)
    caps |= kCapDoodleWall;
#endif
    resp[2] = caps;
    resp[3] = (uint8_t)config.lora.region;
    resp[4] = (uint8_t)config.lora.modem_preset;
    resp[5] = home_preset;
    resp[6] = temp_active_ ? 1u : 0u;
    resp[7] = max_burst;
    resp[8] = computeCurrentSlot1Based();
    resp[9] = (uint8_t)config.lora.hop_limit;
    sendLocalExtReply(req_msg_id, resp, sizeof(resp));
    sendWallStatusReply(req_msg_id);
}

void PictoMeshModule::sendWallStatusReply(uint16_t req_msg_id)
{
    uint8_t flags = 0u;
    uint16_t cached = 0u;
    uint8_t max_pkts = 4u;
    uint32_t latest_seq = 0u;
#if !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)
    if (DoodleWallModule *wall = DoodleWallModule::instance()) {
        if (wall->isHostEnabled()) flags |= 0x01u;
        if (wall->hasBlipHopChannel()) flags |= 0x02u;
        if (wall->wasAutoDisabledMoved()) flags |= 0x08u;
        cached = wall->storedCount();
        max_pkts = (uint8_t)PM_WALL_MAX_PKTS_PER_ENTRY;
        latest_seq = wall->latestWallSeq();
    }
#endif
    uint8_t resp[9];
    resp[0] = kExtWallStatus;
    resp[1] = flags;
    resp[2] = (uint8_t)((cached >> 8) & 0xFFu);
    resp[3] = (uint8_t)(cached & 0xFFu);
    resp[4] = max_pkts;
    resp[5] = (uint8_t)((latest_seq >> 24) & 0xFFu);
    resp[6] = (uint8_t)((latest_seq >> 16) & 0xFFu);
    resp[7] = (uint8_t)((latest_seq >> 8) & 0xFFu);
    resp[8] = (uint8_t)(latest_seq & 0xFFu);
    sendLocalExtReply(req_msg_id, resp, sizeof(resp));
}

void PictoMeshModule::sendPresetAck(uint16_t req_msg_id, uint8_t reply_to_sub, uint8_t status)
{
    uint8_t resp[8];
    resp[0] = kExtPresetAck;
    resp[1] = reply_to_sub;
    resp[2] = status;
    resp[3] = (uint8_t)config.lora.region;
    resp[4] = (uint8_t)config.lora.modem_preset;
    resp[5] = computeCurrentSlot1Based();
    resp[6] = temp_active_ ? 1u : 0u;
    resp[7] = (uint8_t)config.lora.hop_limit;
    sendLocalExtReply(req_msg_id, resp, sizeof(resp));
}

PictoMeshModule::MapViewport PictoMeshModule::computeMapViewport(float aspect)
{
    MapViewport vp = {};
    if (!nodeDB) return vp;
    if (aspect < 0.5f) aspect = 250.0f / 122.0f;

    meshtastic_NodeInfoLite *ourNode = nodeDB->getMeshNode(nodeDB->getNodeNum());
    const bool hasSelf = (ourNode && nodeDB->hasValidPosition(ourNode));

    float anchorLat = 0.0f;
    float anchorLng = 0.0f;
    if (hasSelf) {
        anchorLat = ourNode->position.latitude_i * 1e-7f;
        anchorLng = ourNode->position.longitude_i * 1e-7f;
    } else {
        std::vector<float> lats, lngs;
        for (uint32_t i = 0; i < nodeDB->getNumMeshNodes(); i++) {
            meshtastic_NodeInfoLite *n = nodeDB->getMeshNodeByIndex(i);
            if (!nodeDB->hasValidPosition(n)) continue;
            lats.push_back(n->position.latitude_i * 1e-7f);
            lngs.push_back(n->position.longitude_i * 1e-7f);
        }
        if (lats.empty()) return vp;
        std::sort(lats.begin(), lats.end());
        std::sort(lngs.begin(), lngs.end());
        anchorLat = lats[lats.size() / 2];
        anchorLng = lngs[lngs.size() / 2];
    }

    struct Pt {
        float em;
        float nm;
        float dist;
    };
    std::vector<Pt> allPts, directPts;
    for (uint32_t i = 0; i < nodeDB->getNumMeshNodes(); i++) {
        meshtastic_NodeInfoLite *n = nodeDB->getMeshNodeByIndex(i);
        if (!nodeDB->hasValidPosition(n)) continue;
        if (n->num == nodeDB->getNodeNum()) continue;
        float nLat = n->position.latitude_i * 1e-7f;
        float nLng = n->position.longitude_i * 1e-7f;
        float d = GeoCoord::latLongToMeter(anchorLat, anchorLng, nLat, nLng);
        float b = GeoCoord::bearing(anchorLat, anchorLng, nLat, nLng);
        Pt pt = {sinf(b) * d, cosf(b) * d, d};
        allPts.push_back(pt);
        if (n->is_favorite || (n->has_hops_away && n->hops_away <= 1u)) {
            directPts.push_back(pt);
        }
    }

    const std::vector<Pt> &pool = (directPts.size() >= 2u) ? directPts : allPts;
    if (pool.empty()) {
        vp.valid = true;
        vp.center_lat_e7 = (int32_t)lroundf(anchorLat * 1e7f);
        vp.center_lng_e7 = (int32_t)lroundf(anchorLng * 1e7f);
        vp.half_w_m = 6000u;
        vp.half_h_m = (uint16_t)lroundf(6000.0f / aspect);
        return vp;
    }

    std::vector<float> dists;
    dists.reserve(pool.size());
    for (const Pt &p : pool) dists.push_back(p.dist);
    std::sort(dists.begin(), dists.end());
    const float fence = std::max(dists[dists.size() / 2] * 2.5f, 5000.0f);

    float minE = hasSelf ? 0.0f : 1e9f;
    float maxE = hasSelf ? 0.0f : -1e9f;
    float minN = hasSelf ? 0.0f : 1e9f;
    float maxN = hasSelf ? 0.0f : -1e9f;
    bool any = hasSelf;
    for (const Pt &p : pool) {
        if (p.dist <= fence) {
            minE = std::min(minE, p.em);
            maxE = std::max(maxE, p.em);
            minN = std::min(minN, p.nm);
            maxN = std::max(maxN, p.nm);
            any = true;
        }
    }
    if (!any) return vp;

    const float midE = (minE + maxE) * 0.5f;
    const float midN = (minN + maxN) * 0.5f;
    const float latRad = anchorLat * (3.14159265f / 180.0f);
    const float mPerDegLat = 111132.92f - 559.82f * cosf(2.0f * latRad);
    const float mPerDegLon = std::max(1000.0f, 111412.84f * cosf(latRad));
    const float cLat = anchorLat + (midN / mPerDegLat);
    const float cLng = anchorLng + (midE / mPerDegLon);

    float outW = std::max(2400.0f, (maxE - minE) * 1.18f);
    float outH = std::max(1200.0f, (maxN - minN) * 1.18f);
    if (outW / outH > aspect) {
        outH = outW / aspect;
    } else {
        outW = outH * aspect;
    }

    uint32_t hw = (uint32_t)lroundf(outW * 0.5f);
    uint32_t hh = (uint32_t)lroundf(outH * 0.5f);
    if (hw > 60000u) hw = 60000u;
    if (hh > 45000u) hh = 45000u;

    vp.valid = true;
    vp.center_lat_e7 = (int32_t)lroundf(cLat * 1e7f);
    vp.center_lng_e7 = (int32_t)lroundf(cLng * 1e7f);
    vp.half_w_m = (uint16_t)hw;
    vp.half_h_m = (uint16_t)hh;
    return vp;
}

void PictoMeshModule::setLastRenderedViewport(float center_lat, float center_lng, uint32_t width_m, uint32_t height_m)
{
    last_view_.valid = (width_m >= 500u && height_m >= 250u && (center_lat != 0.0f || center_lng != 0.0f));
    last_view_.center_lat_e7 = (int32_t)lroundf(center_lat * 1e7f);
    last_view_.center_lng_e7 = (int32_t)lroundf(center_lng * 1e7f);
    uint32_t hw = width_m / 2u;
    uint32_t hh = height_m / 2u;
    last_view_.half_w_m = (uint16_t)((hw > 60000u) ? 60000u : hw);
    last_view_.half_h_m = (uint16_t)((hh > 45000u) ? 45000u : hh);
}

void PictoMeshModule::sendBasemapAck(uint16_t req_msg_id, uint8_t status, uint8_t state, uint16_t offset_or_total)
{
    /* Prefer the exact viewport last rendered on screen (handles both Map and Favorites Map!),
     * falling back to computing directly from nodeDB if MapApplet hasn't rendered yet since boot. */
    MapViewport vp = last_view_.valid ? last_view_ : computeMapViewport(250.0f / 122.0f);

    uint8_t resp[21];
    const uint16_t feats = basemap_valid_ ? basemap_hdr_.feature_count : 0u;
    const uint16_t radius = basemap_valid_ ? basemap_hdr_.radius_m : 0u;
    resp[0] = kExtBasemapAck;
    resp[1] = status;
    resp[2] = state;
    resp[3] = (uint8_t)((offset_or_total >> 8) & 0xFFu);
    resp[4] = (uint8_t)(offset_or_total & 0xFFu);
    resp[5] = (uint8_t)((feats >> 8) & 0xFFu);
    resp[6] = (uint8_t)(feats & 0xFFu);
    resp[7] = (uint8_t)((radius >> 8) & 0xFFu);
    resp[8] = (uint8_t)(radius & 0xFFu);

    const uint32_t lat_u = vp.valid ? (uint32_t)vp.center_lat_e7 : 0u;
    const uint32_t lng_u = vp.valid ? (uint32_t)vp.center_lng_e7 : 0u;
    resp[9]  = (uint8_t)((lat_u >> 24) & 0xFFu);
    resp[10] = (uint8_t)((lat_u >> 16) & 0xFFu);
    resp[11] = (uint8_t)((lat_u >> 8) & 0xFFu);
    resp[12] = (uint8_t)(lat_u & 0xFFu);
    resp[13] = (uint8_t)((lng_u >> 24) & 0xFFu);
    resp[14] = (uint8_t)((lng_u >> 16) & 0xFFu);
    resp[15] = (uint8_t)((lng_u >> 8) & 0xFFu);
    resp[16] = (uint8_t)(lng_u & 0xFFu);
    resp[17] = (uint8_t)((vp.half_w_m >> 8) & 0xFFu);
    resp[18] = (uint8_t)(vp.half_w_m & 0xFFu);
    resp[19] = (uint8_t)((vp.half_h_m >> 8) & 0xFFu);
    resp[20] = (uint8_t)(vp.half_h_m & 0xFFu);
    sendLocalExtReply(req_msg_id, resp, sizeof(resp));
}

void PictoMeshModule::loadBasemapFromFs()
{
    basemap_fs_checked_ = true;
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    if (!FSCom.exists(kBasemapFsPath)) {
        return;
    }
    File f = FSCom.open(kBasemapFsPath, FILE_O_READ);
    if (!f) {
        return;
    }
    size_t sz = (size_t)f.size();
    if (sz >= PM_BASEMAP_HEADER_BYTES && sz <= PM_BASEMAP_MAX_BYTES) {
        size_t n = f.read(basemap_buf_, sz);
        pm_basemap_header_t hdr = {};
        if (n == sz && pm_basemap_validate(basemap_buf_, n, &hdr)) {
            basemap_len_ = (uint16_t)n;
            basemap_hdr_ = hdr;
            basemap_valid_ = true;
            basemap_revision_++;
            LOG_INFO("PictoMesh: loaded vector basemap (%u B, %u features, r=%um)",
                     (unsigned)basemap_len_, (unsigned)hdr.feature_count, (unsigned)hdr.radius_m);
        }
    }
    f.close();
#endif
}

bool PictoMeshModule::saveBasemapToFs()
{
#ifdef FSCom
    if (!basemap_valid_ || basemap_len_ < PM_BASEMAP_HEADER_BYTES) return false;
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists(kBasemapFsPath)) {
        FSCom.remove(kBasemapFsPath);
    }
    File f = FSCom.open(kBasemapFsPath, FILE_O_WRITE);
    if (!f) {
        LOG_ERROR("PictoMesh: failed to open %s for write", kBasemapFsPath);
        return false;
    }
    size_t written = f.write(basemap_buf_, basemap_len_);
    f.flush();
    f.close();
    if (written != basemap_len_) {
        FSCom.remove(kBasemapFsPath);
        return false;
    }
    return true;
#else
    return false;
#endif
}

void PictoMeshModule::clearBasemap(bool remove_fs)
{
    basemap_valid_ = false;
    basemap_len_ = 0;
    memset(&basemap_hdr_, 0, sizeof(basemap_hdr_));
    bm_rx_active_ = false;
    bm_rx_expected_len_ = 0;
    bm_rx_received_len_ = 0;
    bm_rx_expected_crc_ = 0;
    basemap_revision_++;
#ifdef FSCom
    if (remove_fs) {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists(kBasemapFsPath)) {
            FSCom.remove(kBasemapFsPath);
        }
    }
#else
    (void)remove_fs;
#endif
}

const uint8_t *PictoMeshModule::basemapData(size_t *len_out, pm_basemap_header_t *hdr_out)
{
    if (!basemap_fs_checked_ && !bm_rx_active_) {
        loadBasemapFromFs();
    }
    if (!basemap_valid_ || basemap_len_ < PM_BASEMAP_HEADER_BYTES) {
        if (len_out) *len_out = 0;
        return nullptr;
    }
    if (len_out) *len_out = basemap_len_;
    if (hdr_out) *hdr_out = basemap_hdr_;
    return basemap_buf_;
}

void PictoMeshModule::resetSurveyCounters()
{
    memset(&survey_, 0, sizeof(survey_));
    survey_.started_ms = millis();
    survey_.rx_bad_base = RadioLibInterface::instance ? RadioLibInterface::instance->rxBad : 0u;
}

void PictoMeshModule::observeAirspacePacket(const meshtastic_MeshPacket *p, bool is_duplicate, uint32_t toa_ms)
{
    if (singleton_ && p) {
        singleton_->recordAirspacePacket(p, is_duplicate, toa_ms);
    }
}

void PictoMeshModule::recordAirspacePacket(const meshtastic_MeshPacket *p, bool is_duplicate, uint32_t toa_ms)
{
    if (!p) return;
    /* Do not pollute home-slot airspace survey counters with transient off-slot burst traffic */
    if (burst_.hopped) return;
    /* Ignore self-originated & phone->radio local loopback RPCs (from == 0 or myNodeNum) */
    if (p->from == 0u || (nodeDB && p->from == nodeDB->getNodeNum())) return;

    survey_.total_rx_pkts++;
    survey_.total_rx_toa_ms += toa_ms;

    if (p->hop_start > 0u && p->hop_limit < p->hop_start) {
        survey_.rebroadcast_pkts++;
        survey_.rebroadcast_toa_ms += toa_ms;
    }
    if (p->via_mqtt) {
        survey_.via_mqtt_pkts++;
    }

    if (is_duplicate) {
        survey_.dup_pkts++;
        survey_.dup_toa_ms += toa_ms;
        return;
    }

    const bool is_bcast = isBroadcast(p->to);
    if (p->which_payload_variant == meshtastic_MeshPacket_decoded_tag) {
        if (!is_bcast) {
            survey_.direct_unicast_pkts++;
        } else if (isPrivateEncryptedChannel(p->channel)) {
            survey_.private_group_pkts++;
        } else {
            survey_.public_broadcast_pkts++;
        }

        const meshtastic_PortNum port = p->decoded.portnum;
        if (port == meshtastic_PortNum_PRIVATE_APP &&
            pm_is_picto_packet(p->decoded.payload.bytes, p->decoded.payload.size)) {
            survey_.pictomesh_pkts++;
            survey_.pictomesh_toa_ms += toa_ms;
        } else if (port == meshtastic_PortNum_TEXT_MESSAGE_APP ||
                   port == meshtastic_PortNum_TEXT_MESSAGE_COMPRESSED_APP ||
                   port == meshtastic_PortNum_ALERT_APP) {
            survey_.text_pkts++;
            survey_.text_toa_ms += toa_ms;
        } else if (port == meshtastic_PortNum_TELEMETRY_APP) {
            survey_.telemetry_pkts++;
            survey_.telemetry_toa_ms += toa_ms;
        } else if (port == meshtastic_PortNum_POSITION_APP ||
                   port == meshtastic_PortNum_WAYPOINT_APP) {
            survey_.position_pkts++;
            survey_.position_toa_ms += toa_ms;
        } else if (port == meshtastic_PortNum_NODEINFO_APP ||
                   port == meshtastic_PortNum_NODE_STATUS_APP) {
            survey_.nodeinfo_pkts++;
            survey_.nodeinfo_toa_ms += toa_ms;
        } else if (port == meshtastic_PortNum_ROUTING_APP ||
                   port == meshtastic_PortNum_TRACEROUTE_APP ||
                   port == meshtastic_PortNum_ADMIN_APP ||
                   port == meshtastic_PortNum_STORE_FORWARD_APP ||
                   port == meshtastic_PortNum_NEIGHBORINFO_APP ||
                   port == meshtastic_PortNum_KEY_VERIFICATION_APP) {
            survey_.control_pkts++;
            survey_.control_toa_ms += toa_ms;
        } else {
            survey_.other_decoded_pkts++;
            survey_.other_decoded_toa_ms += toa_ms;
        }
    } else {
        /* Could not decrypt with our channel keys -> foreign encrypted group or foreign PKI DM */
        if (!is_bcast) {
            survey_.direct_unicast_pkts++;
        } else {
            survey_.private_group_pkts++;
        }
        survey_.foreign_enc_pkts++;
        survey_.foreign_enc_toa_ms += toa_ms;
    }
}

static void putBe32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)((v >> 24) & 0xFFu);
    dst[1] = (uint8_t)((v >> 16) & 0xFFu);
    dst[2] = (uint8_t)((v >> 8) & 0xFFu);
    dst[3] = (uint8_t)(v & 0xFFu);
}

void PictoMeshModule::sendSurveyReply(uint16_t req_msg_id, bool reset_after_read)
{
    const uint32_t now = millis();
    const uint32_t window_sec = (uint32_t)(now - survey_.started_ms) / 1000UL;
    const uint32_t cur_rx_bad = RadioLibInterface::instance ? RadioLibInterface::instance->rxBad : survey_.rx_bad_base;
    const uint32_t rx_bad_delta = (cur_rx_bad >= survey_.rx_bad_base) ? (cur_rx_bad - survey_.rx_bad_base) : 0u;

    uint8_t resp[118];
    resp[0] = kExtSurveyResp;
    resp[1] = 1u; /* version */
    resp[2] = (uint8_t)config.lora.region;
    resp[3] = (uint8_t)config.lora.modem_preset;
    resp[4] = computeCurrentSlot1Based();
    resp[5] = temp_active_ ? 1u : 0u;

    putBe32(resp + 6,   window_sec);
    putBe32(resp + 10,  survey_.total_rx_pkts);
    putBe32(resp + 14,  survey_.total_rx_toa_ms);
    putBe32(resp + 18,  rx_bad_delta);
    putBe32(resp + 22,  survey_.dup_pkts);
    putBe32(resp + 26,  survey_.dup_toa_ms);
    putBe32(resp + 30,  survey_.rebroadcast_pkts);
    putBe32(resp + 34,  survey_.rebroadcast_toa_ms);
    putBe32(resp + 38,  survey_.public_broadcast_pkts);
    putBe32(resp + 42,  survey_.private_group_pkts);
    putBe32(resp + 46,  survey_.direct_unicast_pkts);
    putBe32(resp + 50,  survey_.via_mqtt_pkts);
    putBe32(resp + 54,  survey_.pictomesh_pkts);
    putBe32(resp + 58,  survey_.pictomesh_toa_ms);
    putBe32(resp + 62,  survey_.text_pkts);
    putBe32(resp + 66,  survey_.text_toa_ms);
    putBe32(resp + 70,  survey_.telemetry_pkts);
    putBe32(resp + 74,  survey_.telemetry_toa_ms);
    putBe32(resp + 78,  survey_.position_pkts);
    putBe32(resp + 82,  survey_.position_toa_ms);
    putBe32(resp + 86,  survey_.nodeinfo_pkts);
    putBe32(resp + 90,  survey_.nodeinfo_toa_ms);
    putBe32(resp + 94,  survey_.control_pkts);
    putBe32(resp + 98,  survey_.control_toa_ms);
    putBe32(resp + 102, survey_.foreign_enc_pkts);
    putBe32(resp + 106, survey_.foreign_enc_toa_ms);
    putBe32(resp + 110, survey_.other_decoded_pkts);
    putBe32(resp + 114, survey_.other_decoded_toa_ms);

    sendLocalExtReply(req_msg_id, resp, sizeof(resp));
    if (reset_after_read) {
        resetSurveyCounters();
    }
}

void PictoMeshModule::revertTempPreset(uint8_t reply_to_sub, uint16_t req_msg_id, bool notify_phone)
{
    uint8_t status = kStatusOk;
    if (temp_active_) {
        config.lora = saved_lora_;
        meshtastic_Channel &primary = channels.getByIndex(saved_primary_ch_index_);
        primary = saved_primary_ch_;
        temp_active_ = false;
        temp_expires_ms_ = 0;
        scan_probe_window_active_ = false;
        scan_probe_saw_tx_ = false;

        const auto prev_err = error_code;
        const uint32_t prev_err_addr = error_address;
        channels.onConfigChanged();
        initRegion();
        if (service) {
            service->configChanged.notifyObservers(NULL);
        }
        if (!checkReconfigureHealth(prev_err, prev_err_addr)) {
            status = kStatusRadioError;
        }
        LOG_INFO("PictoMesh: reverted RAM preset to %u (slot=%u, tx=%d)", (unsigned)config.lora.modem_preset,
                 (unsigned)computeCurrentSlot1Based(), (int)config.lora.tx_enabled);
    }
    if (notify_phone) {
        sendPresetAck(req_msg_id, reply_to_sub, status);
    }
}

void PictoMeshModule::handleLocalExtControl(uint16_t req_msg_id, const uint8_t *body, size_t body_len)
{
    if (!body || body_len < 1u) return;
    /* Any valid local phone -> own-radio BlipHop EXT_CONTROL RPC confirms BlipHop is the active PhoneAPI client */
    bliphop_client_connected_ = true;
    const uint8_t sub = body[0];

    if (sub == kExtCapsQuery) {
        sendCapsReply(req_msg_id);
        return;
    }

    if (sub == kExtWallConfig) {
#if !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)
        if (DoodleWallModule *wall = DoodleWallModule::instance()) {
            const uint8_t action = (body_len >= 2u) ? body[1] : kWallActionQuery;
            if (action == kWallActionDisable) {
                wall->setHostEnabled(false);
            } else if (action == kWallActionEnable) {
                wall->setHostEnabled(true);
            } else if (action == kWallActionClear) {
                wall->clearWall();
            }
        }
#endif
        sendWallStatusReply(req_msg_id);
        return;
    }

    if (sub == kExtBurstPolicy) {
        if (body_len >= 2u) {
            burst_policy_enabled_ = (body[1] != 0u);
            LOG_INFO("PictoMesh: burst hopping policy set to %s", burst_policy_enabled_ ? "ENABLED" : "DISABLED");
        }
        return;
    }

    if (sub == kExtBurstBegin) {
        if (body_len < 18u) {
            sendBurstReadyEvent(0u, kFwBurstStatusRadioError, (uint8_t)config.lora.modem_preset,
                                computeCurrentSlot1Based(), kBurstDeclineNone, 0u, -128);
            return;
        }
        const uint16_t burst_id = (uint16_t)(((uint16_t)body[1] << 8) | body[2]);
        const uint8_t flags = body[3];
        const uint8_t req_preset = body[4];
        uint8_t req_slot = body[5];
        uint8_t dwell_sec = body[6];
        if (dwell_sec < 4u) dwell_sec = 4u;
        if (dwell_sec > 30u) dwell_sec = 30u;
        const uint16_t msg_id = (uint16_t)(((uint16_t)body[7] << 8) | body[8]);
        const uint8_t total_pkts = body[9];
        const NodeNum to_node = ((uint32_t)body[10] << 24) | ((uint32_t)body[11] << 16) |
                                ((uint32_t)body[12] << 8) | (uint32_t)body[13];
        const ChannelIndex ch = (ChannelIndex)body[14];
        const int8_t snr_q4 = (int8_t)body[15];
        const int8_t rssi_dbm = (int8_t)body[16];
        const uint8_t cand_count = body[17];

        if (!burst_policy_enabled_) {
            sendBurstReadyEvent(burst_id, kFwBurstStatusDeclined, (uint8_t)config.lora.modem_preset,
                                computeCurrentSlot1Based(), kBurstDeclineDisabledByUser, 0u, -128);
            return;
        }
        if (temp_active_ || burst_.phase != BURST_IDLE || isRadioBusyRxOrTx() ||
            !config.lora.use_preset || !config.lora.tx_enabled ||
            config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET) {
            sendBurstReadyEvent(burst_id, kFwBurstStatusBusy, (uint8_t)config.lora.modem_preset,
                                computeCurrentSlot1Based(), kBurstDeclineBusy, 0u, -128);
            return;
        }
        const uint32_t now_ms = millis();
        if (!canEnterBurstDuty(now_ms)) {
            sendBurstReadyEvent(burst_id, kFwBurstStatusBusy, (uint8_t)config.lora.modem_preset,
                                computeCurrentSlot1Based(), kBurstDeclineBusy, 0u, -128);
            return;
        }
        if (req_preset > 9u || !isPresetValidForCurrentRegion((meshtastic_Config_LoRaConfig_ModemPreset)req_preset)) {
            sendBurstReadyEvent(burst_id, kFwBurstStatusDeclined, (uint8_t)config.lora.modem_preset,
                                computeCurrentSlot1Based(), kBurstDeclineLowLink, 0u, -128);
            return;
        }

        const bool is_direct = (flags & kBurstFlagIsDirect) != 0u;
        const bool is_no_ack_cue = (flags & kBurstFlagNoAckCue) != 0u;
        if (!is_direct && !isPrivateEncryptedChannel(ch)) {
            sendBurstReadyEvent(burst_id, kFwBurstStatusDeclined, (uint8_t)config.lora.modem_preset,
                                computeCurrentSlot1Based(), kBurstDeclineNotAuthorized, 0u, -128);
            return;
        }

        /* Optional ~2ms/slot pre-offer instant RSSI sniff across clean candidates to dodge local emitters */
        int8_t measured_rssi = -128;
        if ((flags & kBurstFlagSniffRssi) != 0u && cand_count > 0u && body_len >= (size_t)(18u + cand_count)) {
            uint8_t best = sniffQuietestCandidateSlot(req_preset, body + 18u, cand_count, &measured_rssi);
            if (best > 0u) {
                req_slot = best;
            }
        }

        burst_.burst_id = burst_id;
        burst_.msg_id = msg_id;
        burst_.total_pkts = total_pkts;
        burst_.target_preset = req_preset;
        burst_.target_slot = req_slot;
        burst_.dwell_sec = dwell_sec;
        burst_.measured_rssi = measured_rssi;
        burst_.peer_node = to_node;
        burst_.channel = ch;
        burst_.is_direct = is_direct;
        burst_.is_no_ack_cue = is_no_ack_cue;
        burst_.hopped = false;
        burst_.saw_tx_start = false;
        burst_.ping_sent = false;
        burst_.saved_lora = config.lora;

        const uint8_t ota_flags = is_no_ack_cue ? kBurstFlagNoAckCue : 0u;
        const uint8_t start_delay_ds = is_no_ack_cue ? 8u : 1u;
        sendOtaBurstOffer(kBurstOfferActionOffer, burst_id, ota_flags, req_preset, req_slot,
                          dwell_sec, start_delay_ds, msg_id, total_pkts, snr_q4, rssi_dbm,
                          to_node, ch, is_direct);

        if (is_no_ack_cue) {
            burst_.phase = BURST_TX_WAIT_OFFER_DONE;
            burst_.phase_deadline_ms = now_ms + 2200UL;
            burst_.hard_deadline_ms = now_ms + ((uint32_t)dwell_sec * 1000UL) + 4000UL;
        } else {
            burst_.phase = BURST_TX_WAIT_ACK;
            burst_.phase_deadline_ms = now_ms + 2600UL;
            burst_.hard_deadline_ms = now_ms + ((uint32_t)dwell_sec * 1000UL) + 5000UL;
        }
        setIntervalFromNow(40);
        LOG_INFO("PictoMesh: burst #%u initiated (%s, preset=%u, slot=%u, sniff=%ddBm)",
                 (unsigned)burst_id, is_no_ack_cue ? "group-cue" : "dm-ack",
                 (unsigned)req_preset, (unsigned)req_slot, (int)measured_rssi);
        return;
    }

    if (sub == kExtBurstDone) {
        if (body_len < 4u) return;
        const uint16_t burst_id = (uint16_t)(((uint16_t)body[1] << 8) | body[2]);
        const uint8_t done_flags = body[3];
        if (burst_.phase == BURST_IDLE || (burst_id != 0u && burst_.burst_id != burst_id)) {
            return;
        }
        const bool abort_now = (done_flags & kFwBurstDoneAbortImmediate) != 0u;
        const bool send_ota = (done_flags & kFwBurstDoneSendOtaDone) != 0u;
        if (!abort_now && burst_.hopped && burst_.phase == BURST_TX_ACTIVE) {
            if (send_ota) {
                sendOtaBurstOffer(kBurstOfferActionDone, burst_.burst_id,
                                  burst_.is_no_ack_cue ? kBurstFlagNoAckCue : 0u,
                                  burst_.target_preset, burst_.target_slot, burst_.dwell_sec, 0u,
                                  burst_.msg_id, burst_.total_pkts, 0, -128,
                                  burst_.peer_node, burst_.channel, burst_.is_direct);
            }
            /* Hold fast slot briefly so DM receiver can return EXT_DM_ACK at 0 LongFast airtime */
            burst_.phase = BURST_TX_ACK_TAIL;
            burst_.phase_deadline_ms = millis() + (burst_.is_direct ? 750UL : 350UL);
            setIntervalFromNow(50);
            return;
        }
        revertBurst(kFwBurstStatusReverted, kBurstDeclineNone, true);
        return;
    }

    if (sub == kExtSurveyQuery) {
        const bool reset_after = (body_len >= 2u) && ((body[1] & kSurveyFlagResetAfterRead) != 0u);
        sendSurveyReply(req_msg_id, reset_after);
        return;
    }

    if (sub == kExtTempPresetRevert) {
        if (isRadioBusyTx()) {
            sendPresetAck(req_msg_id, kExtTempPresetRevert, kStatusBusy);
            return;
        }
        revertTempPreset(kExtTempPresetRevert, req_msg_id, true);
        return;
    }

    if (sub == kExtTempPresetSet) {
        if (body_len < 6u) {
            sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusInvalidPreset);
            return;
        }
        if (config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET) {
            sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusRegionChangeRequiresReboot);
            return;
        }
        if (isRadioBusyTx() || burst_.phase != BURST_IDLE) {
            sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusBusy);
            return;
        }
        const uint8_t raw_preset = body[1];
        const uint8_t req_slot = body[2];
        const uint8_t flags = body[3];
        uint16_t ttl_sec = (uint16_t)(((uint16_t)body[4] << 8) | body[5]);
        if (ttl_sec < 5u) ttl_sec = 5u;
        if (ttl_sec > 90u) ttl_sec = 90u;

        if (raw_preset > 9u) {
            sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusInvalidPreset);
            return;
        }
        const auto target_preset = (meshtastic_Config_LoRaConfig_ModemPreset)raw_preset;
        if (!isPresetValidForCurrentRegion(target_preset)) {
            sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusRegionBw);
            return;
        }

        if (!temp_active_) {
            saved_lora_ = config.lora;
            saved_primary_ch_index_ = channels.getPrimaryIndex();
            saved_primary_ch_ = channels.getByIndex(saved_primary_ch_index_);
            temp_active_ = true;
        }

        /* Hardening Guard 1: strictly passive RX-only during temp dwells (zero accidental rebroadcasts/telemetry) */
        scan_probe_window_active_ = false;
        scan_probe_saw_tx_ = false;
        config.lora.tx_enabled = false;
        config.lora.use_preset = true;
        config.lora.modem_preset = target_preset;
        config.lora.channel_num = req_slot; /* 0 = preset default public slot */

        if ((flags & kTempFlagUsePublicDefault) != 0u) {
            meshtastic_Channel &primary = channels.getByIndex(saved_primary_ch_index_);
            primary.settings.name[0] = '\0';
            primary.settings.psk.size = 1;
            primary.settings.psk.bytes[0] = 1u; /* Default AQ== public key (RAM only) */
        }

        const auto prev_err = error_code;
        const uint32_t prev_err_addr = error_address;
        channels.onConfigChanged();
        if (service) {
            service->configChanged.notifyObservers(NULL);
        }
        if (!checkReconfigureHealth(prev_err, prev_err_addr)) {
            sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusRadioError);
            return;
        }
        temp_expires_ms_ = millis() + ((uint32_t)ttl_sec * 1000UL);
        setIntervalFromNow(500);

        LOG_INFO("PictoMesh: RAM passive temp preset=%u slot=%u ttl=%us", (unsigned)raw_preset,
                 (unsigned)computeCurrentSlot1Based(), (unsigned)ttl_sec);
        sendPresetAck(req_msg_id, kExtTempPresetSet, kStatusOk);
        return;
    }

    if (sub == kExtScanProbe) {
        /* Polite 1-shot hop_limit=1 NODEINFO(want_response=true) probe allowed ONLY during active temp scan */
        if (!temp_active_ || !saved_lora_.tx_enabled || !service || !nodeDB) {
            sendPresetAck(req_msg_id, kExtScanProbe, kStatusInvalidPreset);
            return;
        }
        if (isRadioBusyTx()) {
            sendPresetAck(req_msg_id, kExtScanProbe, kStatusBusy);
            return;
        }
        if (airTime && (!airTime->isTxAllowedChannelUtil(false) || !airTime->isTxAllowedAirUtil())) {
            LOG_INFO("PictoMesh: skipped scan probe due to airtime/duty-cycle limit");
            sendPresetAck(req_msg_id, kExtScanProbe, kStatusBusy);
            return;
        }
        const uint8_t cur_preset = (uint8_t)config.lora.modem_preset;
        const uint32_t now_probe_ms = millis();
        if (cur_preset < 10u && last_probe_ms_by_preset_[cur_preset] != 0u &&
            (uint32_t)(now_probe_ms - last_probe_ms_by_preset_[cur_preset]) < kScanProbeCooldownMs) {
            LOG_INFO("PictoMesh: preset=%u probed <15m ago; keeping sweep silent", (unsigned)cur_preset);
            sendPresetAck(req_msg_id, kExtScanProbe, kStatusBusy);
            return;
        }

        meshtastic_MeshPacket *p = router ? router->allocForSending() : nullptr;
        if (!p) {
            sendPresetAck(req_msg_id, kExtScanProbe, kStatusBusy);
            return;
        }

        meshtastic_User u = owner;
        if (u.is_licensed && u.public_key.size > 0) {
            memset(u.public_key.bytes, 0, sizeof(u.public_key.bytes));
            u.public_key.size = 0;
        }
        snprintf(u.id, sizeof(u.id), "%s", nodeDB->getNodeId().c_str());

        p->to = NODENUM_BROADCAST;
        p->channel = saved_primary_ch_index_;
        p->hop_limit = 1;
        p->want_ack = false;
        p->priority = meshtastic_MeshPacket_Priority_DEFAULT;
        p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
        p->decoded.portnum = meshtastic_PortNum_NODEINFO_APP;
        p->decoded.want_response = true;
        p->decoded.payload.size = (pb_size_t)pb_encode_to_bytes(
            p->decoded.payload.bytes, sizeof(p->decoded.payload.bytes), &meshtastic_User_msg, &u);

        /* Open brief TX window strictly for this 1 probe; runOnce() closes tx_enabled=false right after TX */
        const uint32_t window_ms =
            (config.lora.modem_preset == meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST ||
             config.lora.modem_preset == meshtastic_Config_LoRaConfig_ModemPreset_LONG_MODERATE ||
             config.lora.modem_preset == meshtastic_Config_LoRaConfig_ModemPreset_LONG_SLOW)
                ? 4500UL
                : 2200UL;
        config.lora.tx_enabled = true;
        scan_probe_window_active_ = true;
        scan_probe_saw_tx_ = false;
        scan_probe_tx_until_ms_ = millis() + window_ms;
        setIntervalFromNow(200);

        service->sendToMesh(p);
        if (cur_preset < 10u) {
            last_probe_ms_by_preset_[cur_preset] = now_probe_ms ? now_probe_ms : 1u;
        }
        LOG_INFO("PictoMesh: sent 1-hop scan NODEINFO probe on preset=%u (tx window=%lums)",
                 (unsigned)config.lora.modem_preset, (unsigned long)window_ms);
        sendPresetAck(req_msg_id, kExtScanProbe, kStatusOk);
        return;
    }

    if (sub == kExtQuickPresetCommit) {
        if (body_len < 5u) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusInvalidPreset);
            return;
        }
        const uint8_t req_region = body[1];
        const uint8_t raw_preset = body[2];
        const uint8_t req_hop = body[3];
        const uint8_t req_slot = body[4];

        if (raw_preset > 9u) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusInvalidPreset);
            return;
        }
        if (isRadioBusyTx()) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusBusy);
            return;
        }

        /* Hardening Guard 2: actual region changes (or UNSET -> region) must use stock rebooting AdminMessage */
        const uint8_t active_region = temp_active_ ? (uint8_t)saved_lora_.region : (uint8_t)config.lora.region;
        if (active_region == (uint8_t)meshtastic_Config_LoRaConfig_RegionCode_UNSET ||
            (req_region != 0u && req_region != active_region)) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusRegionChangeRequiresReboot);
            return;
        }

        /* Restore any temporary primary channel & tx_enabled override before persisting permanent config */
        if (temp_active_) {
            meshtastic_Channel &primary = channels.getByIndex(saved_primary_ch_index_);
            primary = saved_primary_ch_;
            config.lora = saved_lora_;
            temp_active_ = false;
            temp_expires_ms_ = 0;
            scan_probe_window_active_ = false;
            scan_probe_saw_tx_ = false;
        }

        const auto target_preset = (meshtastic_Config_LoRaConfig_ModemPreset)raw_preset;
        if (!isPresetValidForCurrentRegion(target_preset)) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusRegionBw);
            return;
        }

        /* Skip redundant flash writes if target config is already active */
        const bool same_preset = config.lora.use_preset && (config.lora.modem_preset == target_preset);
        const bool same_slot = (config.lora.channel_num == req_slot);
        const bool same_hop = (req_hop == 0u || config.lora.hop_limit == req_hop);
        if (same_preset && same_slot && same_hop) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusOk);
            return;
        }
        const uint32_t now_commit_ms = millis();
        if (last_quick_commit_ms_ != 0u && (uint32_t)(now_commit_ms - last_quick_commit_ms_) < kQuickCommitDebounceMs) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusBusy);
            return;
        }

        config.lora.use_preset = true;
        config.lora.modem_preset = target_preset;
        config.lora.channel_num = req_slot; /* 0 = auto default slot for preset */
        if (req_hop >= 1u && req_hop <= 7u) {
            config.lora.hop_limit = req_hop;
        }

        const auto prev_err = error_code;
        const uint32_t prev_err_addr = error_address;
        if (service) {
            /* Applies live via RadioInterface::reconfigure() + saves SEGMENT_CONFIG to flash with zero reboot */
            service->reloadConfig(SEGMENT_CONFIG);
        }
        if (!checkReconfigureHealth(prev_err, prev_err_addr)) {
            sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusRadioError);
            return;
        }
        last_quick_commit_ms_ = now_commit_ms ? now_commit_ms : 1u;

        LOG_INFO("PictoMesh: quick-committed region=%u preset=%u hop=%u slot=%u", (unsigned)config.lora.region,
                 (unsigned)config.lora.modem_preset, (unsigned)config.lora.hop_limit,
                 (unsigned)computeCurrentSlot1Based());
        sendPresetAck(req_msg_id, kExtQuickPresetCommit, kStatusOk);
        return;
    }

    if (sub == kExtBasemapBegin) {
        if (!basemap_fs_checked_ && !bm_rx_active_) {
            loadBasemapFromFs();
        }
        if (body_len < 8u) {
            sendBasemapAck(req_msg_id, kStatusInvalidPreset, basemap_valid_ ? kBasemapStateLoaded : kBasemapStateEmpty, basemap_len_);
            return;
        }
        const uint16_t total_len = (uint16_t)(((uint16_t)body[1] << 8) | body[2]);
        const uint32_t crc32 = ((uint32_t)body[3] << 24) | ((uint32_t)body[4] << 16) |
                               ((uint32_t)body[5] << 8) | (uint32_t)body[6];
        const uint8_t mode = body[7];

        if (mode == kBasemapModeQuery) {
            sendBasemapAck(req_msg_id, kStatusOk, basemap_valid_ ? kBasemapStateLoaded : kBasemapStateEmpty, basemap_len_);
            return;
        }
        if (mode == kBasemapModeClear) {
            clearBasemap(true);
            LOG_INFO("PictoMesh: cleared vector basemap");
#ifdef MESHTASTIC_INCLUDE_INKHUD
            if (auto *hud = NicheGraphics::InkHUD::InkHUD::getInstance()) {
                hud->forceUpdate(NicheGraphics::Drivers::EInk::UpdateTypes::FULL, true, true);
            }
#endif
            sendBasemapAck(req_msg_id, kStatusOk, kBasemapStateEmpty, 0u);
            return;
        }
        if (total_len < PM_BASEMAP_HEADER_BYTES || total_len > PM_BASEMAP_MAX_BYTES) {
            sendBasemapAck(req_msg_id, kStatusInvalidPreset, basemap_valid_ ? kBasemapStateLoaded : kBasemapStateEmpty, basemap_len_);
            return;
        }
        basemap_valid_ = false;
        basemap_len_ = 0;
        bm_rx_active_ = true;
        bm_rx_expected_len_ = total_len;
        bm_rx_received_len_ = 0;
        bm_rx_expected_crc_ = crc32;
        LOG_INFO("PictoMesh: basemap upload begin (%u B, crc=0x%08lx)", (unsigned)total_len, (unsigned long)crc32);
        sendBasemapAck(req_msg_id, kStatusOk, kBasemapStateReceiving, 0u);
        return;
    }

    if (sub == kExtBasemapChunk) {
        if (!bm_rx_active_ || body_len < 4u) {
            sendBasemapAck(req_msg_id, kStatusInvalidPreset, kBasemapStateEmpty, 0u);
            return;
        }
        const uint16_t offset = (uint16_t)(((uint16_t)body[1] << 8) | body[2]);
        const uint16_t chunk_len = (uint16_t)(body_len - 3u);
        if (offset != bm_rx_received_len_ || (uint32_t)offset + (uint32_t)chunk_len > (uint32_t)bm_rx_expected_len_) {
            sendBasemapAck(req_msg_id, kStatusInvalidPreset, kBasemapStateReceiving, bm_rx_received_len_);
            return;
        }
        memcpy(basemap_buf_ + offset, body + 3u, chunk_len);
        bm_rx_received_len_ = (uint16_t)(offset + chunk_len);

        if (bm_rx_received_len_ < bm_rx_expected_len_) {
            sendBasemapAck(req_msg_id, kStatusOk, kBasemapStateReceiving, bm_rx_received_len_);
            return;
        }

        /* Final chunk arrived: verify CRC-32 and strict PMBM structural bounds */
        bm_rx_active_ = false;
        const uint32_t actual_crc = pm_basemap_crc32(basemap_buf_, bm_rx_expected_len_);
        pm_basemap_header_t hdr = {};
        if (actual_crc != bm_rx_expected_crc_ || !pm_basemap_validate(basemap_buf_, bm_rx_expected_len_, &hdr)) {
            LOG_ERROR("PictoMesh: basemap commit failed (crc=0x%08lx exp=0x%08lx)",
                      (unsigned long)actual_crc, (unsigned long)bm_rx_expected_crc_);
            basemap_valid_ = false;
            basemap_len_ = 0;
            loadBasemapFromFs(); /* Restore prior valid basemap if present */
            sendBasemapAck(req_msg_id, kStatusRadioError, basemap_valid_ ? kBasemapStateLoaded : kBasemapStateEmpty, basemap_len_);
            return;
        }

        basemap_len_ = bm_rx_expected_len_;
        basemap_hdr_ = hdr;
        basemap_valid_ = true;
        basemap_revision_++;
        saveBasemapToFs();
        LOG_INFO("PictoMesh: committed vector basemap (%u B, %u features, r=%um)",
                 (unsigned)basemap_len_, (unsigned)hdr.feature_count, (unsigned)hdr.radius_m);
#ifdef MESHTASTIC_INCLUDE_INKHUD
        if (auto *hud = NicheGraphics::InkHUD::InkHUD::getInstance()) {
            hud->forceUpdate(NicheGraphics::Drivers::EInk::UpdateTypes::FULL, true, true);
        }
#endif
        sendBasemapAck(req_msg_id, kStatusOk, kBasemapStateCommitted, basemap_len_);
        return;
    }
}

void PictoMeshModule::sendBurstReadyEvent(uint16_t burst_id, uint8_t status, uint8_t active_preset, uint8_t active_slot,
                                          uint8_t decline_reason, uint16_t pacing_ms, int8_t measured_rssi)
{
    uint8_t resp[10];
    resp[0] = kExtBurstReady;
    resp[1] = (uint8_t)((burst_id >> 8) & 0xFFu);
    resp[2] = (uint8_t)(burst_id & 0xFFu);
    resp[3] = status;
    resp[4] = active_preset;
    resp[5] = active_slot;
    resp[6] = decline_reason;
    resp[7] = (uint8_t)((pacing_ms >> 8) & 0xFFu);
    resp[8] = (uint8_t)(pacing_ms & 0xFFu);
    resp[9] = (uint8_t)measured_rssi;
    sendLocalExtReply(burst_id ? burst_id : 1u, resp, sizeof(resp));
}

void PictoMeshModule::sendOtaBurstOffer(uint8_t action, uint16_t burst_id, uint8_t flags, uint8_t target_preset,
                                        uint8_t target_slot, uint8_t dwell_sec, uint8_t start_delay_ds, uint16_t msg_id,
                                        uint8_t total_pkts, int8_t snr_q4, int8_t rssi_dbm, NodeNum to_node,
                                        ChannelIndex ch, bool is_direct)
{
    if (!router || !service) return;
    meshtastic_MeshPacket *p = router->allocForSending();
    if (!p) return;

    p->to = is_direct ? to_node : NODENUM_BROADCAST;
    p->channel = ch;
    p->hop_limit = 0;
    p->want_ack = false;
    p->pki_encrypted = is_direct;
    p->priority = meshtastic_MeshPacket_Priority_RELIABLE;
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_PRIVATE_APP;

    uint8_t *out = p->decoded.payload.bytes;
    out[0] = 0x50u; /* 'P' */
    out[1] = 0x4Du; /* 'M' */
    out[2] = (uint8_t)((1u << 6) | (kExtPktType << 3) | (is_direct ? 0x02u : 0x00u));
    out[3] = (uint8_t)((burst_id >> 8) & 0xFFu);
    out[4] = (uint8_t)(burst_id & 0xFFu);
    out[5] = 0u;
    out[6] = 1u;
    out[7] = kExtOtaBurstOffer;
    out[8] = action;
    out[9] = (uint8_t)((burst_id >> 8) & 0xFFu);
    out[10] = (uint8_t)(burst_id & 0xFFu);
    out[11] = flags;
    out[12] = target_preset;
    out[13] = target_slot;
    out[14] = dwell_sec;
    out[15] = start_delay_ds;
    out[16] = (uint8_t)((msg_id >> 8) & 0xFFu);
    out[17] = (uint8_t)(msg_id & 0xFFu);
    out[18] = total_pkts;
    out[19] = (uint8_t)snr_q4;
    out[20] = (uint8_t)rssi_dbm;
    p->decoded.payload.size = 21u;

    service->sendToMesh(p);
}

void PictoMeshModule::sendOtaBurstReply(uint8_t action, uint16_t burst_id, uint8_t selected_preset, uint8_t decline_reason,
                                        NodeNum to_node, ChannelIndex ch, bool is_direct)
{
    if (!router || !service) return;
    meshtastic_MeshPacket *p = router->allocForSending();
    if (!p) return;

    p->to = to_node;
    p->channel = ch;
    p->hop_limit = 0;
    p->want_ack = false;
    p->pki_encrypted = is_direct;
    p->priority = meshtastic_MeshPacket_Priority_RELIABLE;
    p->which_payload_variant = meshtastic_MeshPacket_decoded_tag;
    p->decoded.portnum = meshtastic_PortNum_PRIVATE_APP;

    uint8_t *out = p->decoded.payload.bytes;
    out[0] = 0x50u;
    out[1] = 0x4Du;
    out[2] = (uint8_t)((1u << 6) | (kExtPktType << 3) | (is_direct ? 0x02u : 0x00u));
    out[3] = (uint8_t)((burst_id >> 8) & 0xFFu);
    out[4] = (uint8_t)(burst_id & 0xFFu);
    out[5] = 0u;
    out[6] = 1u;
    out[7] = kExtOtaBurstReply;
    out[8] = action;
    out[9] = (uint8_t)((burst_id >> 8) & 0xFFu);
    out[10] = (uint8_t)(burst_id & 0xFFu);
    out[11] = selected_preset;
    out[12] = decline_reason;
    p->decoded.payload.size = 13u;

    service->sendToMesh(p);
}

bool PictoMeshModule::canEnterBurstDuty(uint32_t now_ms) const
{
    if (burst_.last_hop_end_ms != 0u && (uint32_t)(now_ms - burst_.last_hop_end_ms) < kBurstCooldownMs) {
        return false;
    }
    if (burst_.duty_window_start_ms != 0u && (uint32_t)(now_ms - burst_.duty_window_start_ms) < kBurstDutyWindowMs) {
        if (burst_.duty_hopped_ms >= kBurstMaxHopInWindowMs) {
            return false;
        }
    }
    return true;
}

uint8_t PictoMeshModule::sniffQuietestCandidateSlot(uint8_t target_preset, const uint8_t *cands, uint8_t cand_count,
                                                    int8_t *measured_rssi_out)
{
    if (measured_rssi_out) *measured_rssi_out = -128;
    if (!cands || cand_count == 0u || !RadioLibInterface::instance || !service) return 0u;
    if (isRadioBusyRxOrTx()) return cands[0];

    const uint8_t n = (cand_count > 4u) ? 4u : cand_count;
    const meshtastic_Config_LoRaConfig saved = config.lora;
    uint8_t best_slot = cands[0];
    int16_t best_rssi = 0;
    bool got_valid = false;

    const auto prev_err = error_code;
    const uint32_t prev_err_addr = error_address;

    for (uint8_t i = 0u; i < n; i++) {
        if (cands[i] == 0u) continue;
        config.lora.use_preset = true;
        config.lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)target_preset;
        config.lora.channel_num = cands[i];
        config.lora.tx_enabled = false;
        service->configChanged.notifyObservers(NULL);
        delay(2);
        const int16_t rssi = RadioLibInterface::instance->sampleInstantRssi();
        if (rssi > -128 && rssi < 0) {
            if (!got_valid || rssi < best_rssi) {
                best_rssi = rssi;
                best_slot = cands[i];
                got_valid = true;
            }
        }
    }

    /* Restore home slot cleanly before transmitting BURST_OFFER */
    config.lora = saved;
    service->configChanged.notifyObservers(NULL);
    checkReconfigureHealth(prev_err, prev_err_addr);

    if (measured_rssi_out && got_valid) {
        *measured_rssi_out = (int8_t)((best_rssi < -127) ? -127 : best_rssi);
    }
    return best_slot;
}

bool PictoMeshModule::applyBurstRamTuning(uint8_t target_preset, uint8_t target_slot)
{
    if (!service) return false;
    const auto prev_err = error_code;
    const uint32_t prev_err_addr = error_address;

    config.lora.use_preset = true;
    config.lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)target_preset;
    config.lora.channel_num = target_slot; /* 0 keeps default slot (e.g. single-slot EU_868) */
    service->configChanged.notifyObservers(NULL);

    if (!checkReconfigureHealth(prev_err, prev_err_addr)) {
        return false;
    }
    burst_.hopped = true;
    burst_.hop_started_ms = millis();
    return true;
}

void PictoMeshModule::revertBurst(uint8_t notify_status, uint8_t decline_reason, bool notify_phone)
{
    const uint16_t old_burst_id = burst_.burst_id;
    const bool was_hopped = burst_.hopped;
    const uint32_t now_ms = millis();

    if (was_hopped) {
        if (RadioLibInterface::instance) {
            RadioLibInterface::instance->flushPendingTxQueue();
        }
        config.lora = burst_.saved_lora;
        const auto prev_err = error_code;
        const uint32_t prev_err_addr = error_address;
        if (service) {
            service->configChanged.notifyObservers(NULL);
        }
        if (!checkReconfigureHealth(prev_err, prev_err_addr)) {
            notify_status = kFwBurstStatusRadioError;
        }
        const uint32_t hop_dur = (uint32_t)(now_ms - burst_.hop_started_ms);
        if (burst_.duty_window_start_ms == 0u || (uint32_t)(now_ms - burst_.duty_window_start_ms) >= kBurstDutyWindowMs) {
            burst_.duty_window_start_ms = now_ms ? now_ms : 1u;
            burst_.duty_hopped_ms = hop_dur;
        } else {
            burst_.duty_hopped_ms += hop_dur;
        }
        burst_.last_hop_end_ms = now_ms ? now_ms : 1u;
        LOG_INFO("PictoMesh: burst #%u reverted to home preset=%u slot=%u (hopped %lums)",
                 (unsigned)old_burst_id, (unsigned)config.lora.modem_preset,
                 (unsigned)computeCurrentSlot1Based(), (unsigned long)hop_dur);
    }

    burst_.phase = BURST_IDLE;
    burst_.hopped = false;
    burst_.saw_tx_start = false;
    burst_.rx_saw_data = false;
    burst_.ping_sent = false;
    burst_.burst_id = 0;

    if (notify_phone) {
        sendBurstReadyEvent(old_burst_id, notify_status, (uint8_t)config.lora.modem_preset,
                            computeCurrentSlot1Based(), decline_reason, 0u, -128);
    }
}

int32_t PictoMeshModule::stepBurstStateMachine(uint32_t now_ms)
{
    if (burst_.phase == BURST_IDLE) return INT32_MAX;

    if (burst_.hard_deadline_ms != 0u && (int32_t)(now_ms - burst_.hard_deadline_ms) >= 0) {
        if (isRadioBusyTx()) return 60;
        LOG_WARN("PictoMesh: burst #%u hard watchdog expired", (unsigned)burst_.burst_id);
        revertBurst(kFwBurstStatusTimeout, kBurstDeclineNone, true);
        return INT32_MAX;
    }

    const bool phase_expired = (burst_.phase_deadline_ms != 0u) && ((int32_t)(now_ms - burst_.phase_deadline_ms) >= 0);

    switch (burst_.phase) {
    case BURST_TX_WAIT_OFFER_DONE: {
        const bool tx_now = isRadioBusyTx();
        if (tx_now) burst_.saw_tx_start = true;
        if ((burst_.saw_tx_start && !tx_now) || phase_expired) {
            if (tx_now) return 40;
            if (!applyBurstRamTuning(burst_.target_preset, burst_.target_slot)) {
                revertBurst(kFwBurstStatusRadioError, kBurstDeclineNone, true);
                return INT32_MAX;
            }
            burst_.phase = BURST_TX_ACTIVE;
            burst_.phase_deadline_ms = now_ms + 3500UL;
            const uint16_t pacing = burstPacingMsForPreset(burst_.target_preset);
            sendBurstReadyEvent(burst_.burst_id, kFwBurstStatusReady, burst_.target_preset,
                                computeCurrentSlot1Based(), kBurstDeclineNone, pacing, burst_.measured_rssi);
            return 100;
        }
        return 40;
    }
    case BURST_TX_WAIT_ACK:
        if (phase_expired) {
            LOG_INFO("PictoMesh: burst #%u timed out waiting for BURST_REPLY(ACK)", (unsigned)burst_.burst_id);
            revertBurst(kFwBurstStatusTimeout, kBurstDeclineNone, true);
            return INT32_MAX;
        }
        return 60;

    case BURST_TX_WAIT_PONG:
        if (!burst_.ping_sent && (int32_t)(now_ms - burst_.ping_send_at_ms) >= 0) {
            burst_.ping_sent = true;
            sendOtaBurstOffer(kBurstOfferActionPing, burst_.burst_id, 0u, burst_.target_preset, burst_.target_slot,
                              burst_.dwell_sec, 0u, burst_.msg_id, burst_.total_pkts, 0, -128,
                              burst_.peer_node, burst_.channel, true);
        }
        if (phase_expired) {
            if (isRadioBusyTx()) return 40;
            LOG_INFO("PictoMesh: burst #%u timed out waiting for BURST_PONG; reverting", (unsigned)burst_.burst_id);
            revertBurst(kFwBurstStatusTimeout, kBurstDeclineLowLink, true);
            return INT32_MAX;
        }
        return 40;

    case BURST_TX_ACTIVE:
        if (phase_expired) {
            if (isRadioBusyTx()) return 60;
            revertBurst(kFwBurstStatusReverted, kBurstDeclineNone, true);
            return INT32_MAX;
        }
        return 100;

    case BURST_TX_ACK_TAIL:
    case BURST_RX_ACK_TAIL:
        if (phase_expired) {
            if (isRadioBusyTx()) return 50;
            revertBurst(kFwBurstStatusReverted, kBurstDeclineNone, true);
            return INT32_MAX;
        }
        return 60;

    case BURST_RX_WAIT_ACK_TX: {
        const bool tx_now = isRadioBusyTx();
        if (tx_now) burst_.saw_tx_start = true;
        if ((burst_.saw_tx_start && !tx_now) || phase_expired) {
            if (tx_now) return 40;
            if (!applyBurstRamTuning(burst_.target_preset, burst_.target_slot)) {
                revertBurst(kFwBurstStatusRadioError, kBurstDeclineNone, true);
                return INT32_MAX;
            }
            burst_.phase = BURST_RX_WAIT_PING;
            burst_.phase_deadline_ms = now_ms + 1300UL;
            sendBurstReadyEvent(burst_.burst_id, kFwBurstStatusRxActive, burst_.target_preset,
                                computeCurrentSlot1Based(), kBurstDeclineNone, 0u, -128);
            return 50;
        }
        return 40;
    }
    case BURST_RX_WAIT_PING:
    case BURST_RX_ACTIVE:
        if (phase_expired) {
            if (isRadioBusyTx()) return 50;
            revertBurst(kFwBurstStatusReverted, kBurstDeclineNone, true);
            return INT32_MAX;
        }
        return 80;

    default:
        return INT32_MAX;
    }
}

void PictoMeshModule::handleOtaBurstControl(const meshtastic_MeshPacket &mp, const uint8_t *body, size_t body_len)
{
    if (!body || body_len < 6u) return;
    const uint8_t sub = body[0];
    const uint32_t now_ms = millis();
    const NodeNum myNum = nodeDB ? nodeDB->getNodeNum() : 0u;
    const bool is_direct = !isBroadcast(mp.to);

    if (sub == kExtOtaBurstOffer && body_len >= 14u) {
        const uint8_t action = body[1];
        const uint16_t burst_id = (uint16_t)(((uint16_t)body[2] << 8) | body[3]);
        const uint8_t flags = body[4];
        const uint8_t target_preset = body[5];
        const uint8_t target_slot = body[6];
        uint8_t dwell_sec = body[7];
        if (dwell_sec < 4u) dwell_sec = 4u;
        if (dwell_sec > 30u) dwell_sec = 30u;
        const uint16_t msg_id = (uint16_t)(((uint16_t)body[9] << 8) | body[10]);
        const uint8_t total_pkts = body[11];
        const bool is_no_ack_cue = (flags & kBurstFlagNoAckCue) != 0u;

        if (action == kBurstOfferActionPing) {
            if (burst_.phase == BURST_RX_WAIT_PING && burst_.burst_id == burst_id && mp.from == burst_.peer_node) {
                sendOtaBurstReply(kBurstReplyActionPong, burst_id, burst_.target_preset, kBurstDeclineNone,
                                  mp.from, mp.channel, true);
                burst_.phase = BURST_RX_ACTIVE;
                const uint32_t idle_ms = (burst_.target_preset == meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO ||
                                          burst_.target_preset == meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST)
                                             ? 2200UL
                                             : 4500UL;
                burst_.phase_deadline_ms = now_ms + idle_ms;
                setIntervalFromNow(50);
            }
            return;
        }

        if (action == kBurstOfferActionDone) {
            if ((burst_.phase == BURST_RX_ACTIVE || burst_.phase == BURST_RX_WAIT_PING) &&
                burst_.burst_id == burst_id && mp.from == burst_.peer_node) {
                burst_.phase = BURST_RX_ACK_TAIL;
                burst_.phase_deadline_ms = now_ms + (burst_.is_direct ? 700UL : 200UL);
                /* Phase 3: Instant < 5ms fast-slot partial NACK rescue (even if phone is connected)
                 * or RADIO_ONLY complete ACK (0x13) if no BlipHop phone is connected. */
                if (burst_.is_direct && burst_.msg_id != 0u) {
                    pm_dm_action_t act = {};
                    if (pm_dm_tracker_on_burst_done(&dm_tracker_, mp.from, burst_.msg_id,
                                                    isBlipHopClientConnected(), now_ms, &act)) {
                        sendRadioDmAckAction(act);
                    }
                }
                setIntervalFromNow(50);
            }
            return;
        }

        if (action != kBurstOfferActionOffer) return;

        /* Auth guard: reject offers on public/default-PSK channels or from ignored peers */
        const bool is_authed = mp.pki_encrypted || isPrivateEncryptedChannel(mp.channel);
        const meshtastic_NodeInfoLite *sender_node = nodeDB ? nodeDB->getMeshNode(mp.from) : nullptr;
        const bool is_ignored = sender_node && sender_node->is_ignored;
        if (!is_authed || is_ignored) {
            if (is_direct && !is_no_ack_cue) {
                sendOtaBurstReply(kBurstReplyActionDecline, burst_id, (uint8_t)config.lora.modem_preset,
                                  kBurstDeclineNotAuthorized, mp.from, mp.channel, true);
            }
            return;
        }
        if (!burst_policy_enabled_) {
            if (is_direct && !is_no_ack_cue) {
                sendOtaBurstReply(kBurstReplyActionDecline, burst_id, (uint8_t)config.lora.modem_preset,
                                  kBurstDeclineDisabledByUser, mp.from, mp.channel, true);
            }
            return;
        }

        /* Glare tie-breaker: lower senderNodeNum wins if both sides sent OFFER simultaneously */
        if (burst_.phase == BURST_TX_WAIT_ACK && mp.from < myNum) {
            LOG_INFO("PictoMesh: burst glare resolved in favor of lower peer 0x%08lx", (unsigned long)mp.from);
            revertBurst(kFwBurstStatusBusy, kBurstDeclineBusy, true);
        }

        if (temp_active_ || burst_.phase != BURST_IDLE || !config.lora.use_preset ||
            !canEnterBurstDuty(now_ms)) {
            if (is_direct && !is_no_ack_cue) {
                sendOtaBurstReply(kBurstReplyActionDecline, burst_id, (uint8_t)config.lora.modem_preset,
                                  kBurstDeclineBusy, mp.from, mp.channel, true);
            }
            return;
        }

        /* Receiver link-margin voting on inbound OFFER */
        uint8_t selected_preset = target_preset;
        if (selected_preset > 9u || !isPresetValidForCurrentRegion((meshtastic_Config_LoRaConfig_ModemPreset)selected_preset)) {
            selected_preset = (uint8_t)meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST;
        }
        if (!is_no_ack_cue) {
            uint8_t rx_max_preset = (uint8_t)config.lora.modem_preset;
            if (mp.rx_rssi > -98 && mp.rx_snr > 4.0f &&
                isPresetValidForCurrentRegion(meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO)) {
                rx_max_preset = (uint8_t)meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO;
            } else if (mp.rx_rssi > -106 && mp.rx_snr > -2.0f) {
                rx_max_preset = (uint8_t)meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST;
            } else if (mp.rx_rssi > -114 && mp.rx_snr > -8.0f) {
                rx_max_preset = (uint8_t)meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST;
            }
            if (presetSpeedRank(rx_max_preset) < presetSpeedRank(selected_preset)) {
                selected_preset = rx_max_preset;
            }
            const uint8_t home_preset = (uint8_t)config.lora.modem_preset;
            const bool is_same_preset_clean_slot = (selected_preset == home_preset) && (target_slot != 0u) &&
                                                   (target_slot != computeCurrentSlot1Based());
            if (presetSpeedRank(selected_preset) < presetSpeedRank(home_preset) ||
                (selected_preset == home_preset && !is_same_preset_clean_slot)) {
                sendOtaBurstReply(kBurstReplyActionDecline, burst_id, home_preset, kBurstDeclineLowLink,
                                  mp.from, mp.channel, true);
                return;
            }
        }

        burst_.burst_id = burst_id;
        burst_.msg_id = msg_id;
        burst_.total_pkts = total_pkts;
        burst_.target_preset = selected_preset;
        burst_.target_slot = target_slot;
        burst_.dwell_sec = dwell_sec;
        burst_.peer_node = mp.from;
        burst_.channel = mp.channel;
        burst_.is_direct = is_direct;
        burst_.is_no_ack_cue = is_no_ack_cue;
        burst_.hopped = false;
        burst_.saw_tx_start = false;
        burst_.rx_saw_data = false;
        burst_.saved_lora = config.lora;
        burst_.hard_deadline_ms = now_ms + ((uint32_t)dwell_sec * 1000UL) + 4000UL;

        if (is_no_ack_cue) {
            /* Small-group fire-and-go: hop immediately and wait up to 3.0s for seq=0 */
            if (!applyBurstRamTuning(selected_preset, target_slot)) {
                revertBurst(kFwBurstStatusRadioError, kBurstDeclineNone, true);
                return;
            }
            burst_.phase = BURST_RX_ACTIVE;
            burst_.phase_deadline_ms = now_ms + 3000UL;
            sendBurstReadyEvent(burst_id, kFwBurstStatusRxActive, selected_preset,
                                computeCurrentSlot1Based(), kBurstDeclineNone, 0u, -128);
            setIntervalFromNow(60);
        } else {
            /* Negotiated 1:1 DM: reply ACK on home slot, then hop as soon as ACK TX finishes */
            sendOtaBurstReply(kBurstReplyActionAck, burst_id, selected_preset, kBurstDeclineNone,
                              mp.from, mp.channel, true);
            burst_.phase = BURST_RX_WAIT_ACK_TX;
            burst_.phase_deadline_ms = now_ms + 1600UL;
            setIntervalFromNow(40);
        }
        return;
    }

    if (sub == kExtOtaBurstReply && body_len >= 6u) {
        const uint8_t action = body[1];
        const uint16_t burst_id = (uint16_t)(((uint16_t)body[2] << 8) | body[3]);
        const uint8_t selected_preset = body[4];
        const uint8_t decline_reason = body[5];

        if (burst_.burst_id != burst_id || mp.from != burst_.peer_node) return;

        if (action == kBurstReplyActionDecline && burst_.phase == BURST_TX_WAIT_ACK) {
            LOG_INFO("PictoMesh: burst #%u declined by peer (reason=%u)", (unsigned)burst_id, (unsigned)decline_reason);
            revertBurst(kFwBurstStatusDeclined, decline_reason, true);
            return;
        }
        if (action == kBurstReplyActionAck && burst_.phase == BURST_TX_WAIT_ACK) {
            if (selected_preset <= 9u &&
                isPresetValidForCurrentRegion((meshtastic_Config_LoRaConfig_ModemPreset)selected_preset)) {
                burst_.target_preset = selected_preset;
            }
            if (!applyBurstRamTuning(burst_.target_preset, burst_.target_slot)) {
                revertBurst(kFwBurstStatusRadioError, kBurstDeclineNone, true);
                return;
            }
            burst_.phase = BURST_TX_WAIT_PONG;
            burst_.ping_sent = false;
            burst_.ping_send_at_ms = now_ms + 120UL; /* Give receiver ~120ms to finish ACK TX & hop */
            burst_.phase_deadline_ms = now_ms + 1100UL;
            setIntervalFromNow(40);
            return;
        }
        if (action == kBurstReplyActionPong && burst_.phase == BURST_TX_WAIT_PONG) {
            burst_.phase = BURST_TX_ACTIVE;
            burst_.phase_deadline_ms = now_ms + 3500UL;
            const uint16_t pacing = burstPacingMsForPreset(burst_.target_preset);
            sendBurstReadyEvent(burst_.burst_id, kFwBurstStatusReady, burst_.target_preset,
                                computeCurrentSlot1Based(), kBurstDeclineNone, pacing, burst_.measured_rssi);
            setIntervalFromNow(80);
            return;
        }
    }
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

    /* Check for local phone -> own-radio EXT_CONTROL RPC (pktType == 6) */
    const uint8_t ver = (bytes[2] >> 6) & 0x03u;
    const uint8_t pkt_type = (bytes[2] >> 3) & 0x07u;
    if (ver == 1u && pkt_type == kExtPktType) {
        const NodeNum myNum = nodeDB ? nodeDB->getNodeNum() : 0u;
        /* M8: Require genuine local Phone-API origin (zero RF RSSI/SNR, not via MQTT, zero hops)
         * so a remote RF or MQTT sender spoofing from == myNum && to == myNum cannot invoke
         * privileged radio-reconfiguration or basemap-overwrite RPCs. */
        const bool is_local_origin = !mp.via_mqtt &&
                                     mp.rx_rssi == 0 &&
                                     mp.rx_snr == 0.0f &&
                                     mp.hop_limit == 0u &&
                                     mp.hop_start == 0u;
        const bool is_local_self = is_local_origin &&
                                   (myNum != 0u) &&
                                   (mp.to == myNum) &&
                                   (mp.from == 0u || mp.from == myNum);
        if (is_local_self && len >= 8u) {
            const uint16_t req_msg_id = (uint16_t)(((uint16_t)bytes[3] << 8) | bytes[4]);
            handleLocalExtControl(req_msg_id, bytes + 7u, len - 7u);
            /* Consume local RPC so it never transmits over RF or echoes back as normal traffic */
            return ProcessMessage::STOP;
        }
        /* Handle over-the-air Burst Hopping control frames (0x0D OFFER / 0x0E REPLY, hop_limit == 0) */
        if (!is_local_origin && !mp.via_mqtt && len >= 13u &&
            (myNum == 0u || mp.from != myNum) &&
            (bytes[7] == kExtOtaBurstOffer || bytes[7] == kExtOtaBurstReply)) {
            handleOtaBurstControl(mp, bytes + 7u, len - 7u);
            return ProcessMessage::STOP; /* Handled autonomously in firmware; never clutter BLE feed */
        }
        return ProcessMessage::CONTINUE;
    }

    /* Because loopbackOk == true, ignore our own outbound locally-generated packets */
    if (nodeDB && (mp.from == 0u || mp.from == nodeDB->getNodeNum())) {
        return ProcessMessage::CONTINUE;
    }

    const uint32_t now_ms = millis();
    /* Extend rolling burst idle watchdog whenever an active burst receives peer data */
    if (burst_.phase == BURST_RX_ACTIVE && mp.from == burst_.peer_node) {
        burst_.rx_saw_data = true;
        const uint32_t idle_ms = (burst_.target_preset == meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO ||
                                  burst_.target_preset == meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST)
                                     ? 2200UL
                                     : 4500UL;
        burst_.phase_deadline_ms = now_ms + idle_ms;
    }
    observeInboundDmForRadioAck(mp, bytes, len, now_ms);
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

    /* L4: Ignore duplicate LoRa rebroadcasts so they do not bump revision_ or thrash e-ink. */
    if (res.status == PM_OK && res.slot_index >= 0 && !res.is_duplicate) {
        revision_++;
        last_update_ms_ = now_ms;
#ifdef MESHTASTIC_INCLUDE_INKHUD
        NicheGraphics::InkHUD::PictoMeshApplet::notifyNewPacket();
#endif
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

bool PictoMeshModule::latestIsPrivateOrDirect() const
{
    const pm_reasm_slot_t *slot = pm_reasm_latest(&reasm_);
    if (!slot) return false;
    return slot->is_direct || isPrivateEncryptedChannel(slot->channel);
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
        summary_out->has_visual = (slot->tlv_count > 0u) || slot->has_base_ref;
        summary_out->is_complete = pm_reasm_slot_is_complete(slot);
        summary_out->is_canceled = slot->is_canceled;
        summary_out->is_direct = slot->is_direct;
        summary_out->is_sensitive = slot->meta.is_sensitive;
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
