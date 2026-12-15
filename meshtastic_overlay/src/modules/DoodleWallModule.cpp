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

#include <string.h>

DoodleWallModule *DoodleWallModule::singleton_ = nullptr;
pm_wall_t         DoodleWallModule::wall_;
pm_wall_entry_t   DoodleWallModule::tx_entry_;

namespace {
constexpr uint32_t kInitialReplyDelayMs = 3500u;  /* Let visitor's own LoRa TX/rebroadcast settle */
constexpr uint32_t kInterDoodleGapMs    = 1500u;  /* Extra pause between separate doodles in a burst */
constexpr uint32_t kMaxTxQueueAgeMs     = 45000u; /* Abort stale reply burst if channel stays jammed */
constexpr float    kMaxAirUtilTxPct     = 20.0f;
constexpr float    kMaxChannelUtilPct   = 35.0f;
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
    if (fs_initialized_) return;
    pm_wall_storage_t io;
    io.ctx        = this;
    io.seg_size   = fsSegSize;
    io.seg_read   = fsSegRead;
    io.seg_append = fsSegAppend;
    io.seg_clear  = fsSegClear;
    pm_wall_init(&wall_, &io, BLIPHOP_WALL_FLASH_BYTES);
    fs_initialized_ = true;
    LOG_INFO("BlipHopWall: ready (%u doodles cached, %lu/%lu B flash)",
             (unsigned)wall_.index_count,
             (unsigned long)pm_wall_used_bytes(&wall_),
             (unsigned long)BLIPHOP_WALL_FLASH_BYTES);
}

void DoodleWallModule::clearWall()
{
    ensureInitialized();
    pm_wall_clear(&wall_);
    tx_active_ = false;
    tx_entry_loaded_ = false;
    LOG_INFO("BlipHopWall: cleared cache");
}

bool DoodleWallModule::isWallChannelIndex(uint8_t ch_idx) const
{
    const meshtastic_Channel &ch = channels.getByIndex(ch_idx);
    if (ch.role == meshtastic_Channel_Role_DISABLED) return false;
    return pm_wall_is_wall_channel_name(ch.settings.name);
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
    /* Strictly passive broadcast listener on BlipHopWall channel:
     *   - Ignore local/self packets (never reply to ourselves)
     *   - Ignore unicast DMs (public broadcast channel guestbook only)
     *   - Ignore non-wall channels
     * Always returns ProcessMessage::CONTINUE so normal routing, phone BLE, and InkHUD work normally. */
    if (!nodeDB) return ProcessMessage::CONTINUE;
    const NodeNum myNum = nodeDB->getNodeNum();
    if (mp.from == 0 || mp.from == myNum) return ProcessMessage::CONTINUE;
    if (!isBroadcast(mp.to)) return ProcessMessage::CONTINUE;
    if (mp.which_payload_variant != meshtastic_MeshPacket_decoded_tag) return ProcessMessage::CONTINUE;
    if (!isWallChannelIndex(mp.channel)) return ProcessMessage::CONTINUE;

    const uint8_t *payload = mp.decoded.payload.bytes;
    const size_t   len     = mp.decoded.payload.size;
    if (len < 7u || payload[0] != 0x50u || payload[1] != 0x4Du) {
        return ProcessMessage::CONTINUE;
    }

    ensureInitialized();

    const uint32_t now_ms = millis();
    const uint32_t epoch_sec = (uint32_t)getValidTime(RTCQualityFromNet);
    bool should_reply = false;

    pm_wall_ingest_status_t st = pm_wall_ingest_packet(
        &wall_,
        (uint32_t)mp.from,
        payload,
        len,
        now_ms,
        epoch_sec,
        &should_reply);

    if (st == PM_WALL_INGEST_COMMITTED) {
        LOG_INFO("BlipHopWall: stored doodle from !%08lx (total=%u, used=%lu B)",
                 (unsigned long)mp.from,
                 (unsigned)wall_.index_count,
                 (unsigned long)pm_wall_used_bytes(&wall_));
    } else if (st == PM_WALL_INGEST_RATE_LIMITED) {
        LOG_INFO("BlipHopWall: rate-limited duplicate author !%08lx", (unsigned long)mp.from);
    }

    if (should_reply && !tx_active_ && config.lora.tx_enabled) {
        size_t n = pm_wall_select_replies(&wall_, (uint32_t)mp.from, now_ms, tx_slots_, PM_WALL_DEFAULT_REPLY_COUNT);
        if (n > 0u) {
            tx_active_       = true;
            tx_channel_      = mp.channel;
            tx_slot_count_   = (uint8_t)n;
            tx_slot_cursor_  = 0u;
            tx_entry_loaded_ = false;
            tx_pkt_cursor_   = 0u;
            tx_started_ms_   = now_ms;
            tx_next_ms_      = now_ms + kInitialReplyDelayMs;
            LOG_INFO("BlipHopWall: queued %u cached doodle(s) in reply to !%08lx on ch=%u",
                     (unsigned)n, (unsigned long)mp.from, (unsigned)mp.channel);
            setIntervalFromNow(500);
        }
    }

    return ProcessMessage::CONTINUE;
}

int32_t DoodleWallModule::runOnce()
{
    if (!fs_initialized_) {
        /* Lazy-init once FSCom is mounted, then sleep indefinitely until a wall reply is queued */
        ensureInitialized();
        return tx_active_ ? 500 : INT32_MAX;
    }

    if (!tx_active_) {
        return INT32_MAX;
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

        if (rlen > 0u && rlen <= sizeof(meshtastic_Data_payload_t::bytes)) {
            meshtastic_MeshPacket *p = allocDataPacket();
            if (p) {
                p->to        = NODENUM_BROADCAST;
                p->channel   = tx_channel_;
                p->hop_limit = 0;
                p->want_ack  = false;
                p->decoded.portnum      = meshtastic_PortNum_PRIVATE_APP;
                p->decoded.payload.size = (pb_size_t)rlen;
                memcpy(p->decoded.payload.bytes, replay, rlen);
                service->sendToMesh(p, RX_SRC_LOCAL);
                LOG_INFO("BlipHopWall: sent seq=%lu pkt %u/%u (%u B) hop=0",
                         (unsigned long)tx_entry_.wall_seq,
                         (unsigned)(tx_pkt_cursor_ + 1u),
                         (unsigned)tx_entry_.pkt_count,
                         (unsigned)rlen);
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
