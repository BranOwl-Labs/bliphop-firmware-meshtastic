/**
 * DoodleWallModule — Board-Agnostic BlipHop "Doodle Wall" Implementation
 */
#include "DoodleWallModule.h"

#if (defined(USE_BLIPHOP_WALL) || defined(USE_PICTOMESH)) && !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)

#include "AirTime.h"
#include "Channels.h"
#include "FSCommon.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "RTC.h"
#include "RadioLibInterface.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include "gps/GeoCoord.h"

#include <string.h>

DoodleWallModule *DoodleWallModule::singleton_ = nullptr;
pm_wall_t         DoodleWallModule::wall_;
pm_wall_entry_t   DoodleWallModule::tx_entry_;

namespace {
constexpr uint32_t kInitialReplyDelayMs = 3500u;  /* Let visitor's own LoRa TX/rebroadcast settle */
constexpr uint32_t kInterDoodleGapMs    = 1500u;  /* Extra pause between separate doodles in a burst */
constexpr uint32_t kMaxTxQueueAgeMs     = 45000u; /* Abort stale reply burst if channel stays jammed */
constexpr uint32_t kQueryReplyCooldownMs = 1500u; /* Rate-limit EXT_QUERY(WALL_STATUS) replies */
constexpr uint32_t kGpsMobilityCheckMs  = 60000u; /* Poll live GPS anchor once per minute while hosting */
constexpr float    kMaxAnchorDriftM     = 500.0f; /* Auto-disable Host Mode if radio moves > 500 m (2 fixes) */
constexpr float    kMaxAirUtilTxPct     = 20.0f;
constexpr float    kMaxChannelUtilPct   = 35.0f;

constexpr const char *kWallCfgPath      = "/prefs/pm_wall_cfg.bin";
constexpr uint16_t kWallPublicRoomId16  = 0x4DD5u; /* SHA-256("bliphop-public-topic-v1:doodle-wall")[0..1] */
constexpr uint8_t  kPktTypeExtControl   = 6u;
constexpr uint8_t  kPktTypeOverlayRoom  = 7u;
constexpr uint8_t  kExtSubQuery         = 0x0Bu;
constexpr uint8_t  kExtSubQueryResp     = 0x0Cu;
constexpr uint16_t kQueryMaskLinkStats  = 0x0001u;
constexpr uint16_t kQueryMaskWallStatus = 0x0008u;
constexpr uint8_t  kQueryTlvLinkStats   = 0x02u;
constexpr uint8_t  kQueryTlvWallStatus  = 0x05u;
constexpr uint8_t  kQueryTlvTargetNode  = 0x06u;

/* Deterministic 16-byte shared "BlipHop" carrier PSK: SHA-256("bliphop-lora-carrier-v1")[0..15] */
constexpr uint8_t kBlipHopCarrierPsk16[16] = {
    0x2Eu, 0x1Au, 0x51u, 0x6Eu, 0xDDu, 0x79u, 0x92u, 0x97u,
    0x81u, 0x34u, 0xDBu, 0x10u, 0x79u, 0xC2u, 0xEDu, 0xC9u,
};

static bool equalsIgnoreCaseAscii(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}
} // namespace

DoodleWallModule::DoodleWallModule()
    : SinglePortModule("BlipHopWall", meshtastic_PortNum_PRIVATE_APP),
      concurrency::OSThread("BlipHopWall")
{
    singleton_ = this;
    memset(&wall_, 0, sizeof(wall_));
    memset(&tx_entry_, 0, sizeof(tx_entry_));
    setIntervalFromNow(5000);
}

DoodleWallModule *DoodleWallModule::instance()
{
    return singleton_;
}

const char *DoodleWallModule::segmentPath(uint8_t seg_id)
{
    return (seg_id == 0u) ? "/prefs/pm_wall0.bin" : "/prefs/pm_wall1.bin";
}

uint32_t DoodleWallModule::fsSegSize(void *ctx, uint8_t seg_id)
{
    (void)ctx;
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    const char *path = segmentPath(seg_id);
    if (!FSCom.exists(path)) return 0u;
    File f = FSCom.open(path, FILE_O_READ);
    if (!f) return 0u;
    uint32_t sz = (uint32_t)f.size();
    f.close();
    return sz;
#else
    (void)seg_id;
    return 0u;
#endif
}

size_t DoodleWallModule::fsSegRead(void *ctx, uint8_t seg_id, uint32_t offset, uint8_t *out, size_t len)
{
    (void)ctx;
#ifdef FSCom
    if (!out || len == 0u) return 0u;
    concurrency::LockGuard g(spiLock);
    const char *path = segmentPath(seg_id);
    if (!FSCom.exists(path)) return 0u;
    File f = FSCom.open(path, FILE_O_READ);
    if (!f) return 0u;
    if (offset > 0u && !f.seek(offset)) {
        f.close();
        return 0u;
    }
    size_t got = (size_t)f.read(out, len);
    f.close();
    return got;
#else
    (void)seg_id; (void)offset; (void)out; (void)len;
    return 0u;
#endif
}

bool DoodleWallModule::fsSegAppend(void *ctx, uint8_t seg_id, const uint8_t *data, size_t len)
{
    (void)ctx;
#ifdef FSCom
    if (!data || len == 0u) return false;
    concurrency::LockGuard g(spiLock);
    const char *path = segmentPath(seg_id);
#if defined(ARCH_NRF52) || defined(ARCH_STM32WL)
    File f = FSCom.open(path, FILE_O_WRITE);
    if (!f) return false;
    f.seek(f.size());
#else
    File f = FSCom.open(path, "a");
    if (!f) return false;
#endif
    size_t written = (size_t)f.write(data, len);
    f.flush();
    f.close();
    return written == len;
#else
    (void)seg_id; (void)data; (void)len;
    return false;
#endif
}

bool DoodleWallModule::fsSegClear(void *ctx, uint8_t seg_id)
{
    (void)ctx;
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    const char *path = segmentPath(seg_id);
    if (FSCom.exists(path)) {
        return FSCom.remove(path);
    }
    return true;
#else
    (void)seg_id;
    return false;
#endif
}

void DoodleWallModule::ensureInitialized()
{
    loadHostConfig();
    if (fs_initialized_) return;
    pm_wall_storage_t io;
    io.ctx        = this;
    io.seg_size   = fsSegSize;
    io.seg_read   = fsSegRead;
    io.seg_append = fsSegAppend;
    io.seg_clear  = fsSegClear;
    pm_wall_init(&wall_, &io, BLIPHOP_WALL_FLASH_BYTES);
    fs_initialized_ = true;
    LOG_INFO("BlipHopWall: ready (host=%d, %u doodles cached, %lu/%lu B flash)",
             (int)host_enabled_,
             (unsigned)wall_.index_count,
             (unsigned long)pm_wall_used_bytes(&wall_),
             (unsigned long)BLIPHOP_WALL_FLASH_BYTES);
}

void DoodleWallModule::loadHostConfig()
{
    if (host_cfg_loaded_) return;
#if defined(BLIPHOP_WALL_HOST_DEFAULT) && (BLIPHOP_WALL_HOST_DEFAULT != 0)
    host_enabled_ = true;
#else
    host_enabled_ = false;
#endif
    has_anchor_ = false;
    auto_disabled_moved_ = false;
    anchor_lat_i_ = 0;
    anchor_lon_i_ = 0;
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists(kWallCfgPath)) {
        File f = FSCom.open(kWallCfgPath, FILE_O_READ);
        if (f) {
            uint8_t buf[12] = {};
            size_t got = (size_t)f.read(buf, sizeof(buf));
            if (got >= 4u && buf[0] == 'W' && buf[1] == 'C') {
                if (buf[2] == 1u) {
                    host_enabled_ = (buf[3] & 0x01u) != 0u;
                } else if (buf[2] == 2u && got >= 12u) {
                    host_enabled_ = (buf[3] & 0x01u) != 0u;
                    has_anchor_ = (buf[3] & 0x02u) != 0u;
                    auto_disabled_moved_ = (buf[3] & 0x04u) != 0u;
                    anchor_lat_i_ = (int32_t)(((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
                                              ((uint32_t)buf[6] << 8) | (uint32_t)buf[7]);
                    anchor_lon_i_ = (int32_t)(((uint32_t)buf[8] << 24) | ((uint32_t)buf[9] << 16) |
                                              ((uint32_t)buf[10] << 8) | (uint32_t)buf[11]);
                }
            }
            f.close();
        }
    }
#endif
    host_cfg_loaded_ = true;
}

bool DoodleWallModule::saveHostConfig()
{
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists(kWallCfgPath)) {
        FSCom.remove(kWallCfgPath);
    }
#if defined(ARCH_NRF52) || defined(ARCH_STM32WL)
    File f = FSCom.open(kWallCfgPath, FILE_O_WRITE);
#else
    File f = FSCom.open(kWallCfgPath, FILE_O_WRITE, true);
#endif
    if (!f) return false;
    uint8_t flags = (host_enabled_ ? 0x01u : 0x00u) |
                    (has_anchor_ ? 0x02u : 0x00u) |
                    (auto_disabled_moved_ ? 0x04u : 0x00u);
    uint8_t buf[12];
    buf[0] = 'W';
    buf[1] = 'C';
    buf[2] = 2u;
    buf[3] = flags;
    buf[4] = (uint8_t)(((uint32_t)anchor_lat_i_ >> 24) & 0xFFu);
    buf[5] = (uint8_t)(((uint32_t)anchor_lat_i_ >> 16) & 0xFFu);
    buf[6] = (uint8_t)(((uint32_t)anchor_lat_i_ >> 8) & 0xFFu);
    buf[7] = (uint8_t)((uint32_t)anchor_lat_i_ & 0xFFu);
    buf[8] = (uint8_t)(((uint32_t)anchor_lon_i_ >> 24) & 0xFFu);
    buf[9] = (uint8_t)(((uint32_t)anchor_lon_i_ >> 16) & 0xFFu);
    buf[10] = (uint8_t)(((uint32_t)anchor_lon_i_ >> 8) & 0xFFu);
    buf[11] = (uint8_t)((uint32_t)anchor_lon_i_ & 0xFFu);
    size_t wrote = (size_t)f.write(buf, sizeof(buf));
    f.flush();
    f.close();
    return wrote == sizeof(buf);
#else
    return true;
#endif
}

void DoodleWallModule::captureAnchorFromSelfPosition()
{
    has_anchor_ = false;
    anchor_lat_i_ = 0;
    anchor_lon_i_ = 0;
    moved_fix_streak_ = 0u;
    if (!nodeDB) return;
    meshtastic_NodeInfoLite *ourNode = nodeDB->getMeshNode(nodeDB->getNodeNum());
    if (ourNode &&
        nodeDB->hasValidPosition(ourNode) &&
        ourNode->position.location_source != meshtastic_Position_LocSource_LOC_MANUAL) {
        has_anchor_ = true;
        anchor_lat_i_ = ourNode->position.latitude_i;
        anchor_lon_i_ = ourNode->position.longitude_i;
        last_gps_lat_i_ = anchor_lat_i_;
        last_gps_lon_i_ = anchor_lon_i_;
    }
}

void DoodleWallModule::checkGpsMobilityShutoff()
{
    if (!host_enabled_ || !nodeDB) return;
    const uint32_t now_ms = millis();
    if (last_gps_check_ms_ != 0u && (now_ms - last_gps_check_ms_) < 15000u) return;
    last_gps_check_ms_ = now_ms;

    meshtastic_NodeInfoLite *ourNode = nodeDB->getMeshNode(nodeDB->getNodeNum());
    if (!ourNode || !nodeDB->hasValidPosition(ourNode)) return;
    /* Stationary repeaters configured with a manual Fixed Position never auto-disable */
    if (ourNode->position.location_source == meshtastic_Position_LocSource_LOC_MANUAL) return;

    const int32_t cur_lat_i = ourNode->position.latitude_i;
    const int32_t cur_lon_i = ourNode->position.longitude_i;
    if (!has_anchor_) {
        has_anchor_ = true;
        anchor_lat_i_ = cur_lat_i;
        anchor_lon_i_ = cur_lon_i;
        last_gps_lat_i_ = cur_lat_i;
        last_gps_lon_i_ = cur_lon_i;
        saveHostConfig();
        return;
    }

    const float dist_m = GeoCoord::latLongToMeter(
        anchor_lat_i_ * 1e-7f, anchor_lon_i_ * 1e-7f,
        cur_lat_i * 1e-7f, cur_lon_i * 1e-7f);
    if (dist_m > kMaxAnchorDriftM) {
        if (moved_fix_streak_ == 0u || cur_lat_i != last_gps_lat_i_ || cur_lon_i != last_gps_lon_i_) {
            moved_fix_streak_++;
        }
        last_gps_lat_i_ = cur_lat_i;
        last_gps_lon_i_ = cur_lon_i;
        if (moved_fix_streak_ >= 2u) {
            host_enabled_ = false;
            auto_disabled_moved_ = true;
            tx_active_ = false;
            tx_entry_loaded_ = false;
            saveHostConfig();
            LOG_INFO("BlipHopWall: radio moved %.0fm (>500m) from anchor — auto-disabled Host Mode", dist_m);
        }
    } else {
        moved_fix_streak_ = 0u;
        last_gps_lat_i_ = cur_lat_i;
        last_gps_lon_i_ = cur_lon_i;
    }
}

bool DoodleWallModule::isHostEnabled()
{
    loadHostConfig();
    return host_enabled_;
}

bool DoodleWallModule::wasAutoDisabledMoved()
{
    loadHostConfig();
    return auto_disabled_moved_;
}

void DoodleWallModule::setHostEnabled(bool enabled)
{
    ensureInitialized();
    host_enabled_ = enabled;
    auto_disabled_moved_ = false;
    moved_fix_streak_ = 0u;
    if (enabled) {
        captureAnchorFromSelfPosition();
        setIntervalFromNow(kGpsMobilityCheckMs);
    }
    saveHostConfig();
    LOG_INFO("BlipHopWall: host mode %s (anchor=%d)", host_enabled_ ? "ENABLED" : "DISABLED", (int)has_anchor_);
}

void DoodleWallModule::clearWall()
{
    ensureInitialized();
    pm_wall_clear(&wall_);
    tx_active_ = false;
    tx_entry_loaded_ = false;
    LOG_INFO("BlipHopWall: cleared cache");
}

bool DoodleWallModule::isBlipHopCarrierChannelIndex(uint8_t ch_idx) const
{
    const meshtastic_Channel &ch = channels.getByIndex(ch_idx);
    if (ch.role == meshtastic_Channel_Role_DISABLED) return false;
    if (!equalsIgnoreCaseAscii(ch.settings.name, "BlipHop")) return false;
    if (ch.settings.psk.size != sizeof(kBlipHopCarrierPsk16)) return false;
    return memcmp(ch.settings.psk.bytes, kBlipHopCarrierPsk16, sizeof(kBlipHopCarrierPsk16)) == 0;
}

bool DoodleWallModule::isLegacyWallChannelIndex(uint8_t ch_idx) const
{
    const meshtastic_Channel &ch = channels.getByIndex(ch_idx);
    if (ch.role == meshtastic_Channel_Role_DISABLED) return false;
    return pm_wall_is_wall_channel_name(ch.settings.name);
}

bool DoodleWallModule::hasBlipHopChannel() const
{
    for (uint8_t i = 0u; i < MAX_NUM_CHANNELS; i++) {
        if (isBlipHopCarrierChannelIndex(i)) return true;
    }
    return false;
}

bool DoodleWallModule::hasLegacyWallChannel() const
{
    for (uint8_t i = 0u; i < MAX_NUM_CHANNELS; i++) {
        if (isLegacyWallChannelIndex(i)) return true;
    }
    return false;
}

bool DoodleWallModule::handleExtQueryWallStatus(const meshtastic_MeshPacket &mp, const uint8_t *payload, size_t len)
{
    /* PM header (7 B) + sub (1 B) + queryId (2 B) + wantMask (2 B) = 12 B min */
    if (len < 12u) return false;
    const uint8_t b2 = payload[2];
    const uint8_t ver = (uint8_t)((b2 >> 6) & 0x03u);
    const uint8_t pkt_type = (uint8_t)((b2 >> 3) & 0x07u);
    const bool has_orig = (b2 & 0x04u) != 0u;
    const uint8_t seq = payload[5];
    const uint8_t total = payload[6];
    if (ver != 1u || pkt_type != kPktTypeExtControl || has_orig || seq != 0u || total != 1u) return false;
    if (payload[7] != kExtSubQuery) return false;

    const uint16_t query_id = (uint16_t)(((uint16_t)payload[8] << 8) | payload[9]);
    const uint16_t want_mask = (uint16_t)(((uint16_t)payload[10] << 8) | payload[11]);
    if ((want_mask & kQueryMaskWallStatus) == 0u) return false;

    const NodeNum myNum = nodeDB ? nodeDB->getNodeNum() : 0u;
    size_t pos = 12u;
    while (pos + 2u <= len) {
        const uint8_t tag = payload[pos];
        const uint8_t tlen = payload[pos + 1u];
        pos += 2u;
        if (pos + tlen > len) return false;
        if (tag == kQueryTlvTargetNode && tlen == 4u) {
            const uint32_t target = ((uint32_t)payload[pos] << 24) |
                                    ((uint32_t)payload[pos + 1u] << 16) |
                                    ((uint32_t)payload[pos + 2u] << 8) |
                                    (uint32_t)payload[pos + 3u];
            if (target != 0u && target != (uint32_t)myNum) {
                return true; /* Query targeted a different node */
            }
        }
        pos += tlen;
    }

    const uint32_t now_ms = millis();
    if (!config.lora.tx_enabled || isAirspaceCongested()) return true;
    if (last_query_reply_ms_ != 0u && (now_ms - last_query_reply_ms_) < kQueryReplyCooldownMs) return true;
    last_query_reply_ms_ = now_ms;

    ensureInitialized();

    const bool want_link = (want_mask & kQueryMaskLinkStats) != 0u;
    const uint16_t granted = (uint16_t)(kQueryMaskWallStatus | (want_link ? kQueryMaskLinkStats : 0u));
    const uint16_t cached = wall_.index_count;
    const uint32_t latest_seq = latestWallSeq();

    uint8_t out[40];
    size_t out_len = 0u;
    out[out_len++] = 0x50u; /* 'P' */
    out[out_len++] = 0x4Du; /* 'M' */
    out[out_len++] = (uint8_t)((1u << 6) | (kPktTypeExtControl << 3) | 0x02u); /* isDirect=1 */
    const uint16_t resp_msg_id = (query_id != 0u) ? query_id : 1u;
    out[out_len++] = (uint8_t)((resp_msg_id >> 8) & 0xFFu);
    out[out_len++] = (uint8_t)(resp_msg_id & 0xFFu);
    out[out_len++] = 0u; /* seq */
    out[out_len++] = 1u; /* total */
    out[out_len++] = kExtSubQueryResp;
    out[out_len++] = (uint8_t)((query_id >> 8) & 0xFFu);
    out[out_len++] = (uint8_t)(query_id & 0xFFu);
    out[out_len++] = (uint8_t)((granted >> 8) & 0xFFu);
    out[out_len++] = (uint8_t)(granted & 0xFFu);

    if (want_link) {
        int snr_q4 = (int)(mp.rx_snr * 4.0f);
        if (snr_q4 < -127) snr_q4 = -127;
        if (snr_q4 > 127) snr_q4 = 127;
        int rssi_b = (mp.rx_rssi < -128) ? -128 : (mp.rx_rssi > -1 ? 0 : mp.rx_rssi);
        uint8_t hops = 255u;
        if (mp.hop_start >= mp.hop_limit && mp.hop_start > 0u) {
            hops = (uint8_t)(mp.hop_start - mp.hop_limit);
        }
        out[out_len++] = kQueryTlvLinkStats;
        out[out_len++] = 5u;
        out[out_len++] = 1u; /* QUERY_TRANSPORT_MESHTASTIC_LORA */
        out[out_len++] = (uint8_t)((int8_t)snr_q4);
        out[out_len++] = (uint8_t)((int8_t)rssi_b);
        out[out_len++] = hops;
        out[out_len++] = (uint8_t)config.lora.modem_preset;
    }

    out[out_len++] = kQueryTlvWallStatus;
    out[out_len++] = 7u;
    out[out_len++] = (uint8_t)((cached >> 8) & 0xFFu);
    out[out_len++] = (uint8_t)(cached & 0xFFu);
    out[out_len++] = (uint8_t)PM_WALL_MAX_PKTS_PER_ENTRY;
    out[out_len++] = (uint8_t)((latest_seq >> 24) & 0xFFu);
    out[out_len++] = (uint8_t)((latest_seq >> 16) & 0xFFu);
    out[out_len++] = (uint8_t)((latest_seq >> 8) & 0xFFu);
    out[out_len++] = (uint8_t)(latest_seq & 0xFFu);

    if (service) {
        meshtastic_MeshPacket *p = allocDataPacket();
        if (p) {
            p->to        = NODENUM_BROADCAST;
            p->channel   = mp.channel;
            p->hop_limit = 0;
            p->want_ack  = false;
            p->decoded.portnum      = meshtastic_PortNum_PRIVATE_APP;
            p->decoded.payload.size = (pb_size_t)out_len;
            memcpy(p->decoded.payload.bytes, out, out_len);
            service->sendToMesh(p, RX_SRC_LOCAL);
            LOG_INFO("BlipHopWall: answered EXT_QUERY(id=%u) from !%08lx (cached=%u, ch=%u)",
                     (unsigned)query_id, (unsigned long)mp.from, (unsigned)cached, (unsigned)mp.channel);
        }
    }
    return true;
}

uint32_t DoodleWallModule::interPacketDelayMs() const
{
    if (!config.lora.use_preset) return 2000u;
    switch (config.lora.modem_preset) {
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO:
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST:
    case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW:
        return 450u;
    case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST:
    case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW:
        return 1200u;
    default:
        return 2800u; /* LongFast / LongModerate / LongSlow polite pacing */
    }
}

bool DoodleWallModule::isAirspaceCongested() const
{
    if (!airTime) return false;
    if (airTime->utilizationTXPercent() > kMaxAirUtilTxPct) return true;
    if (airTime->channelUtilizationPercent() > kMaxChannelUtilPct) return true;
    return false;
}

ProcessMessage DoodleWallModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    /* Strictly passive listener on BlipHop (when host_enabled_) or legacy BlipHopWall channel:
     *   - Ignore local/self packets (never reply to ourselves)
     *   - Ignore unicast DMs (public guestbook only, except EXT_QUERY_WALL_STATUS on BlipHop/BlipHopWall)
     *   - Ignore non-wall channels
     * Always returns ProcessMessage::CONTINUE so normal routing, phone BLE, and InkHUD work normally. */
    if (!nodeDB) return ProcessMessage::CONTINUE;
    const NodeNum myNum = nodeDB->getNodeNum();
    if (mp.from == 0 || mp.from == myNum) return ProcessMessage::CONTINUE;
    if (mp.which_payload_variant != meshtastic_MeshPacket_decoded_tag) return ProcessMessage::CONTINUE;

    const bool is_bliphop_ch = isBlipHopCarrierChannelIndex(mp.channel);
    const bool is_legacy_ch  = !is_bliphop_ch && isLegacyWallChannelIndex(mp.channel);
    if (!is_bliphop_ch && !is_legacy_ch) return ProcessMessage::CONTINUE;
    if (is_bliphop_ch && !isHostEnabled()) return ProcessMessage::CONTINUE;

    const uint8_t *payload = mp.decoded.payload.bytes;
    const size_t   len     = mp.decoded.payload.size;
    if (len < 7u || payload[0] != 0x50u || payload[1] != 0x4Du) {
        return ProcessMessage::CONTINUE;
    }

    /* 1. Handle EXT_QUERY(WALL_STATUS) verification pings (hop_limit=0 reply on same channel) */
    if ((isBroadcast(mp.to) || mp.to == myNum) && handleExtQueryWallStatus(mp, payload, len)) {
        return ProcessMessage::CONTINUE;
    }

    /* 2. Guestbook doodle ingest requires broadcast */
    if (!isBroadcast(mp.to)) return ProcessMessage::CONTINUE;

    const uint8_t *ingest_ptr = payload;
    size_t         ingest_len = len;
    uint8_t        unwrapped_buf[PM_WALL_MAX_PKT_BYTES];

    if (is_bliphop_ch) {
        /* v2 unified single-channel mode: strictly accept PKT_OVERLAY_ROOM Mode 0 (Public)
         * with hasOrig == 0, roomId16 == 0x4DD5 ("doodle-wall"), and innerPktType == CANVAS_DATA (0).
         * All private encrypted BlipHop Groups (Mode 1/2) and other rooms are ignored. */
        if (len < 10u) return ProcessMessage::CONTINUE;
        const uint8_t b2 = payload[2];
        const uint8_t ver = (uint8_t)((b2 >> 6) & 0x03u);
        const uint8_t pkt_type = (uint8_t)((b2 >> 3) & 0x07u);
        const bool has_orig = (b2 & 0x04u) != 0u;
        const uint8_t mode = (uint8_t)(b2 & 0x03u);
        if (ver != 1u || pkt_type != kPktTypeOverlayRoom || has_orig || mode != 0u) {
            return ProcessMessage::CONTINUE;
        }
        const uint16_t room_id = (uint16_t)(((uint16_t)payload[7] << 8) | payload[8]);
        if (room_id != kWallPublicRoomId16) return ProcessMessage::CONTINUE;
        const uint8_t inner_flags = payload[9];
        if ((inner_flags & 0xF0u) != 0u) return ProcessMessage::CONTINUE;
        const uint8_t inner_pkt_type = (uint8_t)((inner_flags >> 1) & 0x07u);
        const bool inner_deflated = (inner_flags & 0x01u) != 0u;
        if (inner_pkt_type != 0u) return ProcessMessage::CONTINUE;

        const size_t body_len = len - 10u;
        if (7u + body_len > sizeof(unwrapped_buf)) return ProcessMessage::CONTINUE;
        unwrapped_buf[0] = 0x50u;
        unwrapped_buf[1] = 0x4Du;
        unwrapped_buf[2] = (uint8_t)((1u << 6) | (inner_deflated ? 0x01u : 0x00u));
        unwrapped_buf[3] = payload[3]; /* msgId hi */
        unwrapped_buf[4] = payload[4]; /* msgId lo */
        unwrapped_buf[5] = payload[5]; /* seq */
        unwrapped_buf[6] = payload[6]; /* total */
        if (body_len > 0u) {
            memcpy(unwrapped_buf + 7u, payload + 10u, body_len);
        }
        ingest_ptr = unwrapped_buf;
        ingest_len = 7u + body_len;
    }

    ensureInitialized();

    const uint32_t now_ms = millis();
    const uint32_t epoch_sec = (uint32_t)getValidTime(RTCQualityFromNet);
    bool should_reply = false;

    pm_wall_ingest_status_t st = pm_wall_ingest_packet(
        &wall_,
        (uint32_t)mp.from,
        ingest_ptr,
        ingest_len,
        now_ms,
        epoch_sec,
        &should_reply);

    if (st == PM_WALL_INGEST_COMMITTED) {
        LOG_INFO("BlipHopWall: stored doodle from !%08lx (total=%u, used=%lu B, overlay=%d)",
                 (unsigned long)mp.from,
                 (unsigned)wall_.index_count,
                 (unsigned long)pm_wall_used_bytes(&wall_),
                 (int)is_bliphop_ch);
    } else if (st == PM_WALL_INGEST_RATE_LIMITED) {
        LOG_INFO("BlipHopWall: rate-limited duplicate author !%08lx", (unsigned long)mp.from);
    }

    if (should_reply && !tx_active_ && config.lora.tx_enabled) {
        size_t n = pm_wall_select_replies(&wall_, (uint32_t)mp.from, now_ms, tx_slots_, PM_WALL_DEFAULT_REPLY_COUNT);
        if (n > 0u) {
            tx_active_       = true;
            tx_is_overlay_   = is_bliphop_ch;
            tx_channel_      = mp.channel;
            tx_slot_count_   = (uint8_t)n;
            tx_slot_cursor_  = 0u;
            tx_entry_loaded_ = false;
            tx_pkt_cursor_   = 0u;
            tx_started_ms_   = now_ms;
            tx_next_ms_      = now_ms + kInitialReplyDelayMs;
            LOG_INFO("BlipHopWall: queued %u cached doodle(s) in reply to !%08lx on ch=%u (overlay=%d)",
                     (unsigned)n, (unsigned long)mp.from, (unsigned)mp.channel, (int)tx_is_overlay_);
            setIntervalFromNow(500);
        }
    }

    return ProcessMessage::CONTINUE;
}

int32_t DoodleWallModule::runOnce()
{
    if (!fs_initialized_) {
        /* Lazy-init once FSCom is mounted, then poll every 60s while hosting for GPS mobility shutoff */
        ensureInitialized();
        if (tx_active_) return 500;
        return host_enabled_ ? (int32_t)kGpsMobilityCheckMs : INT32_MAX;
    }

    if (host_enabled_) {
        checkGpsMobilityShutoff();
    }

    if (!tx_active_) {
        return host_enabled_ ? (int32_t)kGpsMobilityCheckMs : INT32_MAX;
    }

    const uint32_t now_ms = millis();
    if (!config.lora.tx_enabled || (now_ms - tx_started_ms_) > kMaxTxQueueAgeMs) {
        LOG_INFO("BlipHopWall: ending replay burst (tx_enabled=%d)", (int)config.lora.tx_enabled);
        tx_active_ = false;
        tx_entry_loaded_ = false;
        return INT32_MAX;
    }

    if ((int32_t)(now_ms - tx_next_ms_) < 0) {
        uint32_t rem = tx_next_ms_ - now_ms;
        return (rem > 500u) ? 500 : (int32_t)rem;
    }

    if (isAirspaceCongested()) {
        tx_next_ms_ = now_ms + 3000u;
        return 1000;
    }

    if (RadioLibInterface::instance && RadioLibInterface::instance->isSending()) {
        return 300;
    }

    if (!tx_entry_loaded_) {
        while (tx_slot_cursor_ < tx_slot_count_) {
            if (pm_wall_load_entry(&wall_, tx_slots_[tx_slot_cursor_], &tx_entry_)) {
                tx_entry_loaded_ = true;
                tx_pkt_cursor_ = 0u;
                break;
            }
            tx_slot_cursor_++;
        }
        if (!tx_entry_loaded_) {
            tx_active_ = false;
            return INT32_MAX;
        }
    }

    /* Emit one replay packet with hop_limit=0 and HAS_ORIG_SENDER=myNum (loop guard!) */
    if (service && nodeDB && tx_pkt_cursor_ < tx_entry_.pkt_count) {
        uint8_t replay[PM_WALL_MAX_REPLAY_PKT_BYTES];
        const NodeNum myNum = nodeDB->getNodeNum();
        size_t rlen = pm_wall_build_replay_pkt(
            tx_entry_.pkts[tx_pkt_cursor_],
            tx_entry_.pkt_lens[tx_pkt_cursor_],
            (uint32_t)myNum,
            tx_entry_.wall_seq,
            replay,
            sizeof(replay));

        if (rlen > 0u) {
            const uint8_t *wire_ptr = replay;
            size_t         wire_len = rlen;
            uint8_t        overlay_replay[PM_WALL_MAX_REPLAY_PKT_BYTES + 3u];

            if (tx_is_overlay_ && rlen >= 11u && (rlen + 3u) <= sizeof(overlay_replay)) {
                /* Wrap replay into PKT_OVERLAY_ROOM Mode 0 (Public) with hasOrig=1, origSender=myNum, roomId=0x4DD5 */
                const bool inner_deflated = (replay[2] & 0x01u) != 0u;
                overlay_replay[0] = 0x50u;
                overlay_replay[1] = 0x4Du;
                overlay_replay[2] = (uint8_t)((1u << 6) | (kPktTypeOverlayRoom << 3) | 0x04u); /* hasOrig=1, mode=0 */
                memcpy(overlay_replay + 3u, replay + 3u, 8u); /* msgId(2) + seq + total + origSender(4) */
                overlay_replay[11] = (uint8_t)((kWallPublicRoomId16 >> 8) & 0xFFu);
                overlay_replay[12] = (uint8_t)(kWallPublicRoomId16 & 0xFFu);
                overlay_replay[13] = inner_deflated ? 0x01u : 0x00u; /* innerPktType=0 (CANVAS_DATA) */
                const size_t body_len = rlen - 11u;
                if (body_len > 0u) {
                    memcpy(overlay_replay + 14u, replay + 11u, body_len);
                }
                wire_ptr = overlay_replay;
                wire_len = 14u + body_len;
            }

            if (wire_len <= sizeof(meshtastic_Data_payload_t::bytes)) {
                meshtastic_MeshPacket *p = allocDataPacket();
                if (p) {
                    p->to        = NODENUM_BROADCAST;
                    p->channel   = tx_channel_;
                    p->hop_limit = 0;
                    p->want_ack  = false;
                    p->decoded.portnum      = meshtastic_PortNum_PRIVATE_APP;
                    p->decoded.payload.size = (pb_size_t)wire_len;
                    memcpy(p->decoded.payload.bytes, wire_ptr, wire_len);
                    service->sendToMesh(p, RX_SRC_LOCAL);
                    LOG_INFO("BlipHopWall: sent seq=%lu pkt %u/%u (%u B) hop=0 overlay=%d",
                             (unsigned long)tx_entry_.wall_seq,
                             (unsigned)(tx_pkt_cursor_ + 1u),
                             (unsigned)tx_entry_.pkt_count,
                             (unsigned)wire_len,
                             (int)tx_is_overlay_);
                }
            }
        }
    }

    tx_pkt_cursor_++;
    uint32_t delay_ms = interPacketDelayMs();
    if (tx_pkt_cursor_ >= tx_entry_.pkt_count) {
        tx_entry_loaded_ = false;
        tx_slot_cursor_++;
        delay_ms += kInterDoodleGapMs;
        if (tx_slot_cursor_ >= tx_slot_count_) {
            tx_active_ = false;
            return INT32_MAX;
        }
    }

    tx_next_ms_ = millis() + delay_ms;
    return 300;
}

#endif
