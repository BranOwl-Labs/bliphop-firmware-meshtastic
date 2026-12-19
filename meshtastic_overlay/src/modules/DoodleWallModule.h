/**
 * DoodleWallModule — Board-Agnostic BlipHop "Doodle Wall" Meshtastic Module
 *
 * Turns ANY Meshtastic repeater (nRF52840, ESP32, ESP32-S3, RP2040, STM32) into a
 * standalone public broadcast guestbook ("Leave a sketch, get a couple back"):
 *
 *   1. Automatically activates on any enabled channel named "BlipHopWall" (11 chars),
 *      "BlipWall", "BHWall", or "DoodleWall" (case-insensitive) — zero custom protobufs
 *      or special admin app required.
 *   2. Caches valid 1..4 packet BlipHop vector/stamp/text doodles ("small ink well")
 *      into a wear-leveled 2-segment FIFO LittleFS ring (/prefs/pm_wall0.bin & pm_wall1.bin).
 *   3. Replies politely (hop_limit = 0, paced OSThread, airUtilTx-gated) with K=2
 *      earlier doodles from other visitors (1 newest + 1 older distinct author),
 *      marked with PM_FLAG_HAS_ORIG_SENDER = wall_node_num so:
 *        - Every stock BlipHop / InkHUD / RG34XX client accepts them on the public channel
 *        - No two Doodle Wall nodes can ever ping-pong loop
 *
 * Guarded by #if defined(USE_BLIPHOP_WALL) || defined(USE_PICTOMESH)
 */
#pragma once

#include "configuration.h"
#if (defined(USE_BLIPHOP_WALL) || defined(USE_PICTOMESH)) && !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)

#include "SinglePortModule.h"
#include "concurrency/OSThread.h"
#include "pm_wall.h"

#include <stdint.h>

#ifndef BLIPHOP_WALL_FLASH_BYTES
#if defined(ARCH_ESP32)
#define BLIPHOP_WALL_FLASH_BYTES (256u * 1024u) /* 256 KB (~550 - 1,400 doodles) */
#else
/* F1: Keep nRF52 LittleFS usage <= 8 KB (well inside the 28 KB filesystem) so Meshtastic never runs out of flash! */
#define BLIPHOP_WALL_FLASH_BYTES (8u * 1024u)   /* 8 KB safe internal LittleFS (~20 - 45 doodles) */
#endif
#endif

class DoodleWallModule : public SinglePortModule, private concurrency::OSThread
{
  public:
    DoodleWallModule();

    static DoodleWallModule *instance();

    uint16_t storedCount() const { return fs_initialized_ ? wall_.index_count : 0u; }
    uint32_t usedBytes() const { return fs_initialized_ ? pm_wall_used_bytes(&wall_) : 0u; }
    uint32_t swapsServed() const { return fs_initialized_ ? wall_.total_swaps_served : 0u; }
    uint32_t latestWallSeq() const {
        if (!fs_initialized_ || wall_.index_count == 0u) return 0u;
        return wall_.index[wall_.index_count - 1u].wall_seq;
    }
    bool     isHostEnabled();
    bool     wasAutoDisabledMoved();
    void     setHostEnabled(bool enabled);
    bool     hasBlipHopChannel() const;
    bool     hasLegacyWallChannel() const;
    void     clearWall();

  protected:
    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;
    int32_t        runOnce() override;

  private:
    void     ensureInitialized();
    void     loadHostConfig();
    bool     saveHostConfig();
    void     captureAnchorFromSelfPosition();
    void     checkGpsMobilityShutoff();
    bool     isBlipHopCarrierChannelIndex(uint8_t ch_idx) const;
    bool     isLegacyWallChannelIndex(uint8_t ch_idx) const;
    bool     handleExtQueryWallStatus(const meshtastic_MeshPacket &mp, const uint8_t *payload, size_t len);
    uint32_t interPacketDelayMs() const;
    bool     isAirspaceCongested() const;

    /* Cross-architecture LittleFS backend callbacks for pm_wall */
    static const char *segmentPath(uint8_t seg_id);
    static uint32_t    fsSegSize(void *ctx, uint8_t seg_id);
    static size_t      fsSegRead(void *ctx, uint8_t seg_id, uint32_t offset, uint8_t *out, size_t len);
    static bool        fsSegAppend(void *ctx, uint8_t seg_id, const uint8_t *data, size_t len);
    static bool        fsSegClear(void *ctx, uint8_t seg_id);

    static DoodleWallModule *singleton_;
    static pm_wall_t         wall_;
    static pm_wall_entry_t   tx_entry_;

    bool     fs_initialized_ = false;
    bool     host_cfg_loaded_ = false;
    bool     host_enabled_ = false;
    bool     has_anchor_ = false;
    bool     auto_disabled_moved_ = false;
    int32_t  anchor_lat_i_ = 0;
    int32_t  anchor_lon_i_ = 0;
    int32_t  last_gps_lat_i_ = 0;
    int32_t  last_gps_lon_i_ = 0;
    uint8_t  moved_fix_streak_ = 0u;
    uint32_t last_gps_check_ms_ = 0u;
    uint32_t last_query_reply_ms_ = 0u;

    /* Paced replay TX queue (zero malloc) */
    bool            tx_active_ = false;
    bool            tx_is_overlay_ = false;
    uint8_t         tx_channel_ = 0u;
    uint16_t        tx_slots_[PM_WALL_MAX_REPLY_ENTRIES] = {};
    uint8_t         tx_slot_count_ = 0u;
    uint8_t         tx_slot_cursor_ = 0u;
    bool            tx_entry_loaded_ = false;
    uint8_t         tx_pkt_cursor_ = 0u;
    uint32_t        tx_started_ms_ = 0u;
    uint32_t        tx_next_ms_ = 0u;
};

#endif
