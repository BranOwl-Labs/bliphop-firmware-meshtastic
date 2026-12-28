# Meshtastic Stock Firmware Modification Log

> **Upstream Base:** `meshtastic/firmware` `v2.7.26.54e0d8d` (`.meshtastic-upstream`)
> **Snapshot Diffstat:** `33` stock files modified + `6` standalone overlay C++ files + `lib/bliphop_core/` C99 library
> **Related Docs:** [README.md](README.md) · [PORTING_AND_HAZARDS.md](PORTING_AND_HAZARDS.md)

This document is the single source of truth for every modification made to stock Meshtastic firmware, how it is stored and applied by [`tools/apply_overlay.py`](tools/apply_overlay.py), and which changes are clean upstream PR candidates for `meshtastic/firmware`.

**Sections:** [1. Storage, Rebase & Upstream Matrix](#1-storage-rebase--upstream-matrix) · [2. File-by-File Breakdown](#2-detailed-file-by-file-breakdown) · [3. Chronological Changelog](#3-chronological-changelog) · [4. Upstream Parity & PR Assessment](#4-upstream-parity--pr-assessment-vs-develop-566e23b) · [5. Upstream Rebase Checklist](#5-upstream-rebase-checklist)

---

## 1. Storage, Rebase & Upstream Matrix

Files fall into three storage buckets:

- **Upstream-only patch (`meshtastic_overlay/upstream_hooks.patch`):** Small targeted edits applied idempotently to `.meshtastic-upstream` by `tools/apply_overlay.py`; refresh when bumping `UPSTREAM_MESHTASTIC_COMMIT`.
- **Overlay-mirrored (`meshtastic_overlay/`):** Authoritative file copy lives in this repo and is copied over `.meshtastic-upstream` by `tools/apply_overlay.py`.
- **Standalone (`lib/bliphop_core/` & new modules/applets):** Zero upstream merge conflicts.

| # | Upstream Path | Category | Storage Mode | Upstream PR Status | Diff (`+ / -`) |
| :-: | :--- | :--- | :--- | :--- | :---: |
| 1 | `src/platform/nrf52/NRF52Bluetooth.cpp` | BLE BAS & `ToRadio` fix | **Upstream patch** | **PR candidate** (rebase on `develop`) | `+78 / -6` |
| 2 | `src/nimble/NimbleBluetooth.cpp` | BLE BAS & `ToRadio` fix (ESP32) | **Upstream patch** | **PR candidate** (`ToRadio` + throttle; rebase on `develop`) | `+60 / -6` |
| 3 | `src/Power.cpp`, `src/main.{h,cpp}`, `src/mesh/NodeDB.{h,cpp}`, `src/modules/AdminModule.cpp`, `src/platform/nrf52/BLEDfuSecure.cpp` | Push battery `%` to BLE + DFU/reboot/6h NodeDB & InkHUD persistence flush | **Upstream patch** | **PR candidate** (DFU/reboot/6h flush); battery push already upstream | `+92 / -4` |
| 3b | `src/modules/TextMessageModule.{h,cpp}`, `src/modules/ExternalNotificationModule.cpp`, `src/mesh/MeshService.cpp`, `src/graphics/niche/InkHUD/Applets/User/ThreadedMessage/ThreadedMessageApplet.cpp` | Suppress local UI/buzzer alerts for orphaned emoji tapbacks (still forwarded to PhoneAPI) | **Upstream patch** | **PR candidate** (clean, zero extra RAM) | `+44 / -3` |
| 4 | `src/graphics/niche/InkHUD/Applets/System/BatteryIcon/BatteryIconApplet.{h,cpp}` | Hysteresis + `+` charging icon | **Overlay-mirrored** | **Ready** (0 conflicts on `develop`) | `+31 / -11` |
| 5 | `src/graphics/niche/InkHUD/Applets/User/Positions/PositionsApplet.{h,cpp}` | `60 s` map refresh cooldown | **Overlay-mirrored** | **Ready** (0 conflicts on `develop`) | `+12 / -3` |
| 6 | `src/mesh/SX126xInterface.cpp` | `reconfigure()` `0x8B5` + burst guard | **Upstream patch** | **Already upstream** (`0x8B5`); burst guard BlipHop-only | `+15 / -1` |
| 7 | `src/graphics/niche/InkHUD/AppletFont.cpp` | Inline `16×16` emojis | **Overlay-mirrored** | **Feature PR** (decouple `pm_emoji`; 0 conflicts) | `+45 / -0` |
| 8 | `src/graphics/niche/InkHUD/Applet.{h,cpp}` | Inline `16×16` emojis | **Overlay-mirrored** | **Feature PR** (decouple `pm_emoji`; `NodeInfoLite` API update) | `+200 / -6` |
| 9 | `src/graphics/niche/InkHUD/Applets/Bases/Map/MapApplet.{h,cpp}` | Map overhaul + vector basemap | **Overlay-mirrored** | **Needs merge** with upstream SD maps & waypoints | `+782 / -441` |
| 10 | `src/modules/Modules.cpp` | Module instantiation | **Upstream patch** | BlipHop only (`#ifdef` gated) | `+12 / -0` |
| 11 | `src/mesh/Router.cpp` | Airspace survey + burst TX gate | **Upstream patch** | BlipHop only (`#ifdef` gated) | `+17 / -0` |
| 11b | `src/mesh/PhoneAPI.cpp` | Clear `bliphop_client_connected_` on client disconnect (`PhoneAPI::close`) | **Upstream patch** | BlipHop only (`#ifdef` gated) | `+6 / -0` |
| 12 | `src/mesh/RadioLibInterface.{h,cpp}` | Burst RSSI sniff & queue flush | **Upstream patch** | BlipHop only | `+21 / -0` |
| 13 | `variants/nrf52840/heltec_mesh_pocket/platformio.ini` | `-D USE_PICTOMESH` | **Upstream patch** | BlipHop only | `+2 / -0` |
| 14 | `variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h` | Register `PictoMeshApplet` | **Upstream patch** | BlipHop only (`#ifdef` gated) | `+6 / -0` |
| 15 | `userPrefs.jsonc` | OEM branding prefs | **Overlay-mirrored** | BlipHop only | `+5 / -5` |
| 16 | `src/graphics/niche/InkHUD/Applets/System/Logo/LogoApplet.cpp` | OEM logo on shutdown too | **Overlay-mirrored** | BlipHop only | `+31 / -27` |

*(Rows 1–16 represent **`33` individual stock files** when `.h`/`.cpp` pairs and grouped persistence/tapback files are counted separately.)*

---

## 2. Detailed File-by-File Breakdown

### A. Stock Upstream Bug Fixes (Upstream PR Candidates)

These fixes resolve real bugs in stock Meshtastic `v2.7.26` and benefit all users even without BlipHop enabled.

#### 1. `src/platform/nrf52/NRF52Bluetooth.cpp` & `src/nimble/NimbleBluetooth.cpp`
- **Issue 1 — Android Connected Devices permanently shows `"0% battery remaining"`:**
  - *Stock behavior:* nRF52 initialized BLE Battery Service (`0x2A19`) to `0%` and `updateBatteryLevel()` only called `blebas.write()` (never `blebas.notify()`). ESP32 (`NimbleBluetooth.cpp`) did not seed the initial GATT value before connecting and sent unthrottled notifications on every call.
  - *Modification:*
    - Seeds GATT `0x2A19` immediately at BLE setup/connect with the real battery percentage (`bleBasInitialized` guard on nRF52).
    - Keeps local GATT RAM fresh when disconnected (`0 mA` radio cost).
    - While connected, sends rate-limited notifications at most **once per 5 minutes** (`kBasMinNotifyIntervalMs = 300000`) when charge changes by **`>= 2%`** (or **`>= 1%`** when `<= 15%`), resetting `lastBasNotified` on connect/disconnect and verifying notify return status (`std::atomic<uint8_t>` + `NIMBLE_TWO`/v1 handling on ESP32).
- **Issue 2 — Silent BLE `ToRadio` duplicate / prefix packet drops:**
  - *Stock behavior:* Both `NRF52Bluetooth::onToRadioWrite()` and `NimbleBluetoothToRadioCallback::onWrite()` ran `memcmp(lastToRadio, data, len)` without checking `len == lastToRadioLen` or elapsed time, silently discarding consecutive identical packets or shorter prefix-matching writes.
  - *Modification:* Added `lastToRadioLen` and `lastToRadioMs` (cleared on disconnect and on oversized writes). Only drops a write as a BLE duplicate when `len == lastToRadioLen`, bytes match, and `(millis() - lastToRadioMs) < 250 ms`.

#### 2. `src/Power.cpp`, `src/main.{h,cpp}`, `src/mesh/NodeDB.{h,cpp}`, `src/modules/AdminModule.cpp`, `src/platform/nrf52/BLEDfuSecure.cpp`
- **Issue 1 — GPS-less boards rarely or never push battery updates to BLE:**
  - *Stock behavior:* `updateBatteryLevel()` was only triggered inside `MeshService::refreshLocalMeshNode()` (primarily driven by GPS/position refreshes).
  - *Modification:* Included `BluetoothCommon.h` and added a `#if !defined(ARCH_PORTDUINO)`-guarded hook after `newStatus.notifyObservers(&powerStatus2)` in `Power::readPowerStatus()`:
    ```cpp
    #if !defined(ARCH_PORTDUINO)
    if (hasBattery == OptTrue) {
        updateBatteryLevel(powerStatus2.getBatteryChargePercent());
    }
    #endif
    ```
    Reuses the existing periodic ADC sample with **zero extra ADC reads**; rate limiting is enforced inside `NRF52Bluetooth.cpp` and `NimbleBluetooth.cpp`.
- **Issue 2 — DFU reflash & reboots lose deferred `NodeDB` entries and InkHUD message history:**
  - *Stock behavior:* BLE DFU (`BLEDfuSecure.cpp`) and USB UF2 DFU (`AdminModule.cpp`) jumped straight into the bootloader without notifying reboot observers or flushing `NodeDB`. `Power::reboot()` skipped `NodeDB` and `messageStore.saveToFlash()`. Throttled `NodeDB` updates (`Defer NodeDB saveToDisk for now`) had no retry/periodic flush.
  - *Modification:*
    - Added `nodeDbDirty` tracking + `flushDirtyNodeDb()` + `maybePeriodicNodeDbFlush()` (flushes dirty `NodeDB` at most once every **6 hours**, zero extra flash writes when clean).
    - `Power::reboot()` and `AdminModule` (`enter_dfu_mode_request`) flush dirty `NodeDB`, `messageStore` (when `HAS_SCREEN`), and `notifyReboot` (saving InkHUD `MessageStore` + `latestMessage`) before resetting.
    - `BLEDfuSecure.cpp` defers the `NRF_POWER->GPREGRET = 0xB1; NVIC_SystemReset();` jump by `150 ms` to `Power::powerCommandsCheck()` on the main loop (`dfuRebootAtMsec` + `runASAP = true`), so LittleFS/SPI flushes execute safely outside the SoftDevice GATT callback while preserving bootloader `peer_data @0x20007F80`.

#### 3. `src/modules/TextMessageModule.{h,cpp}`, `src/modules/ExternalNotificationModule.cpp`, `src/mesh/MeshService.cpp`, `src/graphics/niche/InkHUD/Applets/User/ThreadedMessage/ThreadedMessageApplet.cpp`
- **Issue — Orphaned Meshtastic emoji tapbacks (`decoded.emoji != 0 && decoded.reply_id != 0`) trigger radio alarms and overwrite InkHUD messages:**
  - *Stock behavior:* When a node receives a Port 1 emoji tapback reacting to an older or unheard message whose `reply_id` was never seen by this radio, `ExternalNotificationModule` still rings the piezo buzzer/alarm and `TextMessageModule` / InkHUD (`Events`, `NotificationApplet`, `AllMessageApplet`, `DMApplet`, `ThreadedMessageApplet`) still wakes the screen and displays a standalone emoji (e.g. `👎`) with no parent message context.
  - *Modification:*
    - Added `TextMessageModule::recordPacketId(uint32_t id)` and `TextMessageModule::isOrphanedTapback(const meshtastic_MeshPacket &mp)` (checks `decoded.emoji != 0 && decoded.reply_id != 0 && !recentlySeen(mp.decoded.reply_id)` against the existing 50-entry `textPacketList` ring buffer; zero extra RAM).
    - `MeshService::sendToMesh()` calls `recordPacketId()` for outgoing non-emoji text payloads so tapbacks reacting to our own recently sent messages are recognized as non-orphaned.
    - `TextMessageModule::handleReceived()`, `ExternalNotificationModule::handleReceived()`, and `InkHUD::ThreadedMessageApplet::handleReceived()` suppress local UI/screen-wake/buzzer notifications for orphaned tapbacks while returning `ProcessMessage::CONTINUE` so PhoneAPI / BLE still delivers the packet to connected phone apps (which may have the older parent message in persistent history).

#### 4. `src/mesh/SX126xInterface.cpp` *(5-line `reconfigure()` hunk is upstreamable)*
- **Issue — Live `reconfigure()` silently drops RX sensitivity:**
  - *Modification:* Re-applies `lora.setRxBoostedGainMode(config.lora.sx126x_rx_boosted_gain)` and undocumented register `0x8B5` bit 0 (with `LOG_WARN` on SPI error) inside `SX126xInterface::reconfigure()`.
  - *(BlipHop-only hunk in the same file: `#ifdef USE_PICTOMESH` check in `resetAGC()` to avoid resetting AGC mid-burst.)*

---

### B. InkHUD Display, Power & Stability Upgrades (MeshPocket Overlay)

#### 4. `src/graphics/niche/InkHUD/Applets/User/Positions/PositionsApplet.{h,cpp}`
- **Problem:** In dense urban meshes (~80+ nodes), stock `PositionsApplet` called `requestAutoshow()` on incoming `POSITION` packets and continuously redrew the e-ink display.
- **Modification:** Removed `requestAutoshow()` on routine background `POSITION` packets and added a **`60 s` minimum refresh cooldown** (`lastRefreshMs`), only redrawing when foregrounded or when the local node moves **`> 50 m`**.

#### 5. `src/graphics/niche/InkHUD/Applets/System/BatteryIcon/BatteryIconApplet.{h,cpp}`
- **Problem:** ADC noise near 5% bucket boundaries caused repeated e-ink redraw flicker, and the icon did not clearly show USB-C charging.
- **Modification:** Added **`±2%` hysteresis** (`>= 7%` signed delta from the displayed 10% bucket, avoiding Arduino `abs()` macro) and a crisp **`+` charging indicator** with a 1 px white halo.

#### 6. `src/graphics/niche/InkHUD/Applets/Bases/Map/MapApplet.{h,cpp}`
- **Problem:** Stock InkHUD map packed 200+ km multi-hop outliers into a `250 × 122` bounding box, allocated 6 `std::vector`s on the heap every render, contained `assert()` crash traps, and could divide by zero when `hop_limit == 0` or `width/height == 0`.
- **Modification:**
  - Outlier-proof `{ourNode} ∪ {local inliers}` viewport auto-scaling, proximity cluster badges, hop-weighted node markers, radar rings, North arrow, and scale bar.
  - Renders on-demand `<= 4 KB` `PMBM` v1 `DELTA8` vector basemaps (`/prefs/pm_basemap.bin`, `#ifdef USE_PICTOMESH` guarded).
  - **Zero per-render heap allocations:** Replaced all `std::vector` temporaries with a single shared `.bss` `MapScratch` union (`kMaxMapMarkers = 128`, `kMaxMapClusters = 64`), saving `2,176 B` RAM over separate arrays.
  - Removed `assert()` traps, Arduino `max()`/`map()` macros, and guarded `hop_limit == 0` and `width/height == 0` divisions.

#### 7. `src/graphics/niche/InkHUD/AppletFont.cpp` & `Applet.{h,cpp}` (Inline `16×16` Monochrome Emojis)
- **Problem:** Stock InkHUD maps every non-extended-ASCII UTF-8 character to `0x1A` (`SUB`), rendering emojis blank and falling back emoji short names to hex IDs.
- **Modification (`#ifdef USE_PICTOMESH` guarded, zero heap allocation):**
  - `AppletFont::decodeUTF8()` resolves UTF-8 scalars via `pm_emoji_lookup()` (**`200` unique `16×16` sprites + `86` explicit aliases + `5` Unicode category fallbacks** for unknown smileys, foods, flags, nature, and animals), collapses adjacent Regional Indicator country-flag pairs into a single `🚩`, strips `U+FE0E`/`U+FE0F`, skin-tone modifiers (`U+1F3FB..U+1F3FF`), and flag tags (`U+E0020..U+E007F`), and emits a **7-bit-clean, idempotent 2-byte escape token** (`0x1C..0x1F` + `0x30..0x6F`). Stock single-byte `0x1C..0x1F` remaps are guarded under `#ifndef USE_PICTOMESH` to prevent token-prefix collisions.
  - `Applet::{measureTextWithEmojis, printTextWithEmojis, drawEmojiGlyph}` intercept `printAt()`, `getTextWidth()`, and `printWrapped()`, vertically centering `16×16` sprites, advancing wrapped emoji lines by `max(lineHeight(), PM_EMOJI_HEIGHT + 1)` so `fontSmall` never clips vertically, and blitting via `drawPixel(..., textcolor)` so rotation, crop, and inverted banners work automatically across all applets.
  - `Applet::parseShortName()` guards empty parsed strings and renders emoji short names directly.

#### 8. `src/graphics/niche/InkHUD/Applets/System/Logo/LogoApplet.cpp` & `userPrefs.jsonc`
- Sets `USERPREFS_OEM_TEXT = "BlipHop"` and Signal Buddy `56 × 64` XBM bitmap in [`meshtastic_overlay/userPrefs.pictomesh.json`](meshtastic_overlay/userPrefs.pictomesh.json), and updates `LogoApplet::onRender()` to display the OEM logo on shutdown and reboot screens too.

---

### C. BlipHop Core Wiring Hooks (`#ifdef` Gated)

- **`variants/nrf52840/heltec_mesh_pocket/platformio.ini`:** Adds `-D USE_PICTOMESH` for `heltec-mesh-pocket-{5000,10000}-inkhud`. *(Other boards inject `-DUSE_PICTOMESH` or `-DUSE_BLIPHOP_WALL` via `PLATFORMIO_BUILD_FLAGS`.)*
- **`src/modules/Modules.cpp`:** Instantiates `PictoMeshModule` (`#ifdef USE_PICTOMESH`) and `DoodleWallModule` (`USE_BLIPHOP_WALL || USE_PICTOMESH`) in `setupModules()`.
- **`src/mesh/Router.cpp`:** Calls `PictoMeshModule::allowOutboundTxDuringBurst(p)` in `Router::send()` and `PictoMeshModule::observeAirspacePacket(...)` in `handleReceived()` / `perhapsHandleReceived()`.
- **`src/mesh/RadioLibInterface.{h,cpp}`:** Adds `sampleInstantRssi()` (idle RX noise sniff) and `flushPendingTxQueue()` (clean burst revert).
- **`variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h`:** Registers `InkHUD::PictoMeshApplet` at top auto-show priority under `#ifdef USE_PICTOMESH`.

---

### D. New Standalone Files (Zero Stock Conflicts)

- **`lib/bliphop_core/`** — Portable zero-`malloc` C99 core: `pm_types.h`, `pm_wire.{h,c}`, `pm_inflate.{h,c}`, `pm_reasm.{h,c}`, `pm_dm_ack.{h,c}`, `pm_jbig.{h,c}`, `pm_jbig_enc.{h,c}`, `pm_emoji.{h,c}`, `pm_emoji_16x16_data.h`, `pm_render.{h,c}`, `pm_basemap.{h,c}`, `pm_wall.{h,c}`, `pm_font5x7.h`, `pm_stamps_24x24.h`.
- **`src/modules/PictoMeshModule.{h,cpp}`** — Passive BlipHop `PRIVATE_APP` receiver + local `EXT_CONTROL` RPCs (capabilities query with `kCapDoodleWall = 0x20` & `FW_CAP_BURST_HOP = 0x80`, zero-reboot preset quick-switch, RAM preset scanner + quiet probe, RAM-only burst hopping, passive airspace survey, `PMBM` v1 basemap storage). Buffers (~25 KB) live in static `.bss`; sleeps `INT32_MAX` when idle.
- **`src/modules/DoodleWallModule.{h,cpp}`** — Board-agnostic public guestbook repeater activating on `BlipHopWall` / `BlipWall` / `BHWall` / `DoodleWall` (`1–4` pkt cap, 2-segment LittleFS FIFO ring, `hop_limit = 0` paced swaps). Buffers (~6.5 KB) live in static `.bss`; sleeps `INT32_MAX` when idle.
- **`src/graphics/niche/InkHUD/Applets/User/PictoMeshApplet.{h,cpp}`** — Event-driven (`INT32_MAX` idle sleep) `250 × 122` e-ink drawing/photo viewer with `2 s` mid-stream debounce and full refresh every `8` partial updates.

---

## 3. Chronological Changelog

### 2026-12-28 — Phase 3 Radio-Side DM Chunk NACK (`0x01`) & `RADIO_ONLY` ACK (`0x13`) (`v2.7.26-bliphop.8`)
- **Zero-`malloc` DM Tracker (`lib/bliphop_core/{include/pm_dm_ack.h, src/pm_dm_ack.c, test/test_pm_dm_ack.c}`):**
  - Added `224 B` static-RAM 8-slot active-DM tracker (`64`-chunk split bitmap per `(sender, msgId)`) with bit-exact encoders for `EXT_SUBTYPE_DM_ACK (0x01)` partial NACKs (`missingCount >= 1`, strictly rejecting `0` so firmware can never forge a `✓ 📱` App ACK) and `EXT_SUBTYPE_DM_RADIO_ACK (0x13)` `RADIO_ONLY` complete receipts (`flags = 0x01` when received over burst-hop).
- **Client Detection & Burst Integration (`PictoMeshModule.{h,cpp}`, `src/mesh/PhoneAPI.cpp`):**
  - Sets `bliphop_client_connected_` on any valid local BlipHop `EXT_CONTROL` RPC (`CAPS_QUERY 0x81`, etc.) and clears it synchronously in `PhoneAPI::close()` (6-line `#ifdef USE_PICTOMESH` hook in `upstream_hooks.patch`). Advertises `kCapDmRadioAck = 0x40` in `CAPS_RESP`.
  - When a BlipHop phone is connected on `LongFast`, firmware stays quiet and lets the phone emit genuine end-to-end `EXT_DM_ACK` (`✓ 📱`); during an active Burst-Hop fast slot (`BURST_OFFER(DONE)` → `BURST_RX_ACK_TAIL`, with `250 ms` fallback if `DONE` drops), firmware immediately rescues dropped chunks with a `< 5 ms` partial NACK (`0x01, missing=[...]`).
  - When no BlipHop phone is connected (BLE off / standalone InkHUD / stock Meshtastic app), firmware emits partial NACKs (`0x01`, max 2 retries, duty-cycle guarded) and emits `EXT_SUBTYPE_DM_RADIO_ACK (0x13)` (`want_ack = false`) once all chunks are cached (`✓ 📻 <shortName>`).
- **Verification:** `test_pm_dm_ack`, `test_bliphop_core`, and `test_pm_wall` (`126/126`) pass under `-std=c99 -Wall -Wextra -Werror`; PlatformIO builds pass for `heltec-mesh-pocket-5000-inkhud` (`RAM 53.8%` `133,764 B`, `Flash 87.7%` `715,008 B`) and `tracker-t1000-e` (`RAM 50.4%` `125,500 B`, `Flash 63.7%` `518,956 B`).

### 2026-12-27 — 1-Bit E-Ink Pattern Fills (`OP_FILL`) & Orphaned Emoji Tapback Suppression (`v2.7.26-bliphop.7`)
- **Upstream Orphaned Tapback Fix (`TextMessageModule.{h,cpp}`, `ExternalNotificationModule.cpp`, `MeshService.cpp`, `ThreadedMessageApplet.cpp`):**
  - Suppresses local buzzer/alarm (`ExternalNotificationModule`), screen wake, OLED `MessageStore`, and InkHUD notifications/applets (`Events`, `NotificationApplet`, `AllMessageApplet`, `DMApplet`, `ThreadedMessageApplet`) for incoming Port 1 emoji tapbacks (`decoded.emoji != 0 && decoded.reply_id != 0`) whose target `reply_id` is not in `TextMessageModule`'s 50-entry recent text cache (including our own recently sent text IDs recorded in `MeshService::sendToMesh()`).
  - Always returns `ProcessMessage::CONTINUE` and keeps `recordPacketId(mp.id)` for `FloodingRouter` deduplication so PhoneAPI / BLE still forwards the packet to BlipHop / Meshtastic mobile clients unchanged.
- **1-Bit E-Ink `OP_FILL` Policy (`lib/bliphop_core/src/pm_render.c`, `test_bliphop_core.c`):**
  - Skips 100% solid fills (`patternId == 0`) on monochrome e-ink so pen strokes stay legible instead of flooding black, while rendering all 5 repeating 1-bit pattern fills (`Crosshatch 6×6`, `Stripes 4×4`, `Polka Dots 8×8`, `Brick 8×8`, `Sparkles 12×12`) using `scratch->jbig_1bpp.probs` (`0 B` extra static RAM).
- **Verification:** `test_bliphop_core` & `test_pm_wall` (`126/126`) pass under `-std=c99 -Wall -Wextra -Werror`; PlatformIO builds pass for `heltec-mesh-pocket-5000-inkhud` (`RAM 53.8%` `133,764 B`, `Flash 87.4%` `712,576 B`) and `tracker-t1000-e` (`RAM 50.4%` `125,500 B`, `Flash 63.4%` `516,540 B`).

### 2026-12-27 — InkHUD `PictoMeshApplet` Split Layout & UTF-8 Emoji Rendering (`v2.7.26-bliphop.6`)
- **`PictoMeshApplet.cpp`, `PictoMeshModule.{h,cpp}`:** Fixed `€`/`Ÿ` mojibake by running `parse()` on sender labels and transcripts; split pure text / `[Voice Xs]` messages into full-width Format (1) (top metadata bar + body) and drawings/photos/remixes into Format (2) (metadata left + full-height `122×122` canvas right, stripped redundant `#msgId` and `OK`).

### 2026-12-27 — DFU/Reboot & 6h `NodeDB` Persistence Flush, `BURST_RX_ACTIVE` Guard & `OP_BASE_REF` Remix Badge (`v2.7.26-bliphop.5`)
- **Upstream Persistence Fix (`Power.cpp`, `main.{h,cpp}`, `NodeDB.{h,cpp}`, `AdminModule.cpp`, `BLEDfuSecure.cpp`):**
  - Added `nodeDbDirty` tracking (`getOrCreateMeshNode`, throttled `updateUser`, `updateFrom` `rx_time`), `NodeDB::flushDirtyNodeDb()`, and `NodeDB::maybePeriodicNodeDbFlush()` (dirty-gated 6-hour interval).
  - Flushes dirty `NodeDB`, `messageStore` (`HAS_SCREEN`), and `notifyReboot` (InkHUD `MessageStore` + `latestMessage`) before `Power::reboot()`, USB UF2/Serial DFU (`AdminModule`), and BLE OTA DFU (`BLEDfuSecure` defers `GPREGRET=0xB1; NVIC_SystemReset()` by `150 ms` to `Power::powerCommandsCheck()` on the main loop so LittleFS writes run safely outside SoftDevice callbacks).
- **Half-Duplex Burst Guard (`PictoMeshModule.cpp`):** `allowOutboundTxDuringBurst()` now blocks unrelated outbound RF packets during `BURST_RX_WAIT_PING` / `BURST_RX_ACTIVE` (allowing only burst replies `0x0E`) and restricts `BURST_RX_ACK_TAIL` to NACK/EXT_CONTROL.
- **Delta Remix InkHUD Badge & Wall Guard (`lib/bliphop_core/`, `PictoMeshApplet.cpp`):** Added `PM_OP_BASE_REF (0x0Du)`, centered `"REMIX / ON PHONE"` badge early-return rendering, sidebar caption, and uncompressed + raw-DEFLATE rejection of `OP_BASE_REF` (and raster/audio) in `pm_wall.c`.
- **Verification:** `test_bliphop_core` & `test_pm_wall` (`126/126`) pass; PlatformIO builds pass for `heltec-mesh-pocket-5000-inkhud` (`RAM 53.8%`, `Flash 87.2%`) and `tracker-t1000-e` (`RAM 50.4%`, `Flash 63.3%`).

### 2026-12-27 — Unified `OP_STROKE_PACK (0x0B)` (`packFlags` / `halfRes128` + Mirror-X)
- **`lib/bliphop_core/src/pm_render.c`:** Updated zero-`malloc` `render_stroke_pack()` to match the unified pre-1.0 `OP_STROKE_PACK (0x0B)` (`PACK_VERSION = 0`) wire header: 3-byte header `(hdr, packFlags, attrLen)` rejecting unknown `packFlags` bits (`~0x01`), `halfRes128` (`packFlags & 0x01`) `0..127` coordinate clamping with `(64, 64)` initial cursor, per-stroke adaptive 1-bit `mirrorX` flag (`mirror_flag = {6, 2}`), and symmetric Mirror-X rendering with vertical midline seam bridging (0 B static RAM increase; `bliphop_core` total remains `22,908 B` / `22.37 KB`).
- **`lib/bliphop_core/test/{test_bliphop_core.c, fixtures/}`:** Regenerated `dark_slate_multipkt.pmbin` and `stroke_pack_and_fill.pmbin`, added golden fixture `stroke_pack_mirror_128.pmbin`, and added C99 assertions for `halfRes128`, left/right Mirror-X symmetry + seam bridging, and rejection of unknown `packFlags`.
- **Verification:** `test_bliphop_core` & `test_pm_wall` (`126/126`) pass under `-std=c99 -Wall -Wextra -Werror`; `heltec-mesh-pocket-10000-inkhud` builds cleanly (`RAM 53.8%` `133,764 B`, `Flash 87.2%` `710,480 B`).

### 2026-12-25 — Open-Licensed `16×16` Monochrome Emoji Atlas (`pm_emoji` v2) & Cross-Device Hardening
- **`tools/emoji_16x16_atlas.png`, `tools/emoji_studio.html`, `tools/generate_emojis.py`:** Replaced the proprietary Windows `seguiemj.ttf` `12×12` generator with a pure-stdlib PNG compiler and browser touch-up studio backed by an open-licensed `16×16` monochrome atlas (Google Noto Emoji SIL OFL-1.1 + hand-tuned BranOwl Labs pixel art; `320 × 160` = exact `20 × 10` grid of `200` unique sprites).
- **`lib/bliphop_core/{include/pm_emoji.h, src/pm_emoji.c, src/pm_emoji_16x16_data.h, src/pm_render.c}`:** Upgraded inline emojis from `12×12` (`190 + 71 = 261`) to `16×16` (**`200` unique glyphs + `86` explicit aliases + `5` Unicode category fallbacks**: unknown smileys → `😐`, foods → `🍔`, flags → `🚩` with Regional Indicator pair collapsing, nature → `🌲`, animals → `🐶`; `7,144 B` `.rodata` Flash, **`0 B` RAM**), matching InkHUD `fontMedium` (`FreeSans 9pt`, `17 px` height) natively. Removed legacy `pm_emoji_12x12_data.h`.
- **`meshtastic_overlay/src/graphics/niche/InkHUD/{AppletFont.cpp, Applet.cpp}`:** Added Regional Indicator pair collapsing (`🇺🇸` → single `🚩`), flag tag stripping (`U+E0020..U+E007F`), `printWrapped()` line advance `max(lineHeight(), PM_EMOJI_HEIGHT + 1)`, and `getWrappedTextHeight()` bottom-overhang padding for `fontSmall`.
- **Cross-device & `clang-tidy` (LLVM 19.1.0) audit fixes:** Fixed case-sensitive `#include "airtime.h"` / `"mesh/RadioLibInterface.h"`, RP2040/Portduino 2-arg `FSCom.open()`, and `uint32_t` channel loop in `DoodleWallModule.cpp`; float bounds-checking before `int16_t` narrowing plus screen-size scaling in `MapApplet.cpp`; portrait/narrow-display layout & `"BlipHop"` copy in `PictoMeshApplet.cpp`; removed `LogoApplet.cpp` dead stores; made `NRF52Bluetooth.cpp` `lastBasNotified` `std::atomic<uint8_t>`.
- **Verification:** `test_bliphop_core` & `test_pm_wall` (123/123) pass under `-std=c99 -Wall -Wextra -Werror`; `clang-tidy` clean on all 9 `bliphop_core` C99 files and overlay code; ESP32-S3 (`heltec-v3`) compile-checked on `NimbleBluetooth`/`Power`/`SX126xInterface`/`RadioLibInterface`; `heltec-mesh-pocket-5000-inkhud` builds cleanly (`RAM 52.9%` `131,716 B`, `Flash 87.1%` `709,696 B`, `105.4 KB` Flash free).

### 2026-12-24 — Upstream-Readiness Hardening & RAM Cleanup
- **`NRF52Bluetooth.cpp`, `NimbleBluetooth.cpp`, `Power.cpp`:** Added `bleBasInitialized` pre-init guard, `blebas.notify()` return-value check, unconditional `lastBasNotified` reset on connect/disconnect, and oversized-packet `lastToRadioLen` reset on nRF52; added matching rate-limited BLE Battery Service notify + `ToRadio` length/window deduplication on ESP32 (`NimbleBluetooth.cpp`); guarded `Power.cpp` `updateBatteryLevel()` with `#if !defined(ARCH_PORTDUINO)`.
- **`SX126xInterface.cpp`:** Added `LOG_WARN` check on `0x8B5` register re-apply inside `reconfigure()`.
- **`MapApplet.{h,cpp}`:** Collapsed transient `.bss` scratch buffers into a single shared `MapScratch` union (saving `2,176 B` RAM on MeshPocket: `53.8%` → `52.9%` RAM, `86.5%` Flash), guarded `width()/height() == 0` in `calculateMapScale()`, guarded `drawStyledLineClipped`/`clipLine` under `#ifdef USE_PICTOMESH`, and removed Arduino `max()`/`map()` macro calls.
- **`AppletFont.cpp` & `Applet.cpp`:** Guarded stock `0x1C..0x1F` single-byte emoji fallbacks under `#ifndef USE_PICTOMESH` to prevent token-prefix collisions (e.g., `🫡`), and fixed `-Wsign-compare` in `Applet::printWrapped()`.
- **`BatteryIconApplet.{h,cpp}` & `PositionsApplet.{h,cpp}`:** Replaced Arduino `abs()` macro usage with explicit signed delta check, generalized charging/comment copy, and cleaned up trailing newlines.

### 2026-12-21 — Initial Inline `12×12` Monochrome E-Ink Emoji Rendering (`pm_emoji` v1)
- Added initial `12×12` bit-packed emoji table (`190` sprites + `71` aliases = `261` emojis, `4,646 B` Flash, `0 B` RAM) wired into `pm_render.c` and InkHUD `AppletFont` / `Applet` (later superseded by the open-licensed `16×16` atlas on 2026-12-25).

### 2026-12-17 — Proposal A RAM-Only Burst Hopping (`FW_CAP_BURST_HOP = 0x80`)
- Added autonomous RAM-only burst-hopping state machine in `PictoMeshModule.{h,cpp}` with pre-offer RSSI sniff, PKI/private-channel auth gate, cooldown/duty caps, glare tie-breaker, watchdogs, and zero flash writes, plus `Router.cpp` / `RadioLibInterface` / `SX126xInterface` hooks (`RAM 53.2%`, `Flash 85.2%`).

### 2026-12-15 — Airspace Survey Self-Loopback Filter Fix
- Added `p->from == 0u` check in `PictoMeshModule::recordAirspacePacket()` so local phone→radio loopback RPCs are not counted as incoming LoRa packets.

### 2026-12-14 — Power, BLE & Stability Hardening + Board-Agnostic `BlipHopWall`
- Fixed nRF52 Android `"0% battery remaining"` BAS bug and `onToRadioWrite()` prefix/duplicate drop bug; added `PositionsApplet` `60 s` cooldown, `BatteryIconApplet` hysteresis/`+` icon, `MapApplet` zero-heap `.bss` refactor, `LogoApplet` shutdown branding, `INT32_MAX` idle sleep across all BlipHop modules/applets, and standalone `BlipHopWall` repeater (`heltec-mesh-pocket-5000-inkhud` + `tracker-t1000-e`).

### 2026-12-13 — InkHUD Vector Basemap & Bounding-Box Alignment
- Implemented `pm_basemap.{h,c}` (`PMBM` v1 `DELTA8` polyline format, `<= 4 KB` LittleFS) and `MapApplet` outlier-proof viewport, clustering, hop dots, radar rings, North arrow, scale bar, and vector basemap overlay.

### 2026-12-11 – 2026-12-12 — Live Preset Hopping, Regional Scan & Passive Airspace Survey
- Added zero-reboot `EXT_CONTROL` RPCs (`CAPS_QUERY`, `TEMP_PRESET_SET/REVERT`, `QUICK_PRESET_COMMIT`, `SCAN_PROBE`), passive `Router.cpp` airspace hooks, and Signal Buddy XBM boot logo.

### 2026-12-09 – 2026-12-10 — Initial v1 Static-Display Port (`MeshPocket Gen 1`)
- Built zero-`malloc` C99 `lib/bliphop_core/` (`pm_wire`, `pm_inflate`, `pm_reasm`, `pm_jbig`, `pm_render`, `pm_font5x7`, `pm_stamps_24x24`), `PictoMeshModule`, and `PictoMeshApplet`.

---

## 4. Upstream Parity & PR Assessment (vs. `develop` `566e23b`)

Audited **2026-12-25** against `meshtastic/firmware` `develop` (`566e23b`, `1,461` commits ahead of our pinned `54e0d8d` base). Note that `bliphop-firmware-meshtastic` intentionally remains a lightweight **overlay repository** (not a full git fork); any upstream PRs should be submitted from a separate fork branched off `develop`.

### Already Implemented Upstream (Drop on Next Pin Bump / Do Not PR)
- **`src/Power.cpp` (`L1254–1256`):** Upstream now mirrors `powerStatus2.getBatteryChargePercent()` into `updateBatteryLevel()` inside `Power::readPowerStatus()` whenever `hasBattery == OptTrue`.
- **`src/mesh/SX126xInterface.cpp` (`L247`, `L330`, `L1080–1089`):** Upstream de-templated `SX126xInterface` (`#12178`), re-applies `setRxBoostedGainMode()` in `reconfigure()`, and re-applies both `setRxBoostedGainMode()` and register `0x8B5` with `LOG_WARN` in `reinitChip()` and `resetAGC()`. *(When bumping our pin, note `resetAGC()` now returns `bool` for our BlipHop-only `isBurstActive()` guard.)*

### Partially Implemented Upstream (Missing Fixes Still Worth PRing)
- **`src/platform/nrf52/NRF52Bluetooth.cpp`:** Upstream added a pre-init check (`if (!nrf52Bluetooth) return;`), `<= 100` clamping, and `lastBatteryLevel` dedup (`L507–517`), **but still:**
  1. Initializes `blebas.write(0)` on boot (`L476`) without seeding real `%` on boot/connect.
  2. Never calls `blebas.notify()` (`L517`), leaving Android's Connected Devices battery `%` stale.
  3. Retains the `onToRadioWrite()` `memcmp(lastToRadio, data, len) != 0` missing-length / missing-time-window bug (`L283`).
- **`src/nimble/NimbleBluetooth.cpp`:** Upstream now seeds `initialLevel` (`L1058–1061`), clears `BatteryCharacteristic = nullptr` on `deinit` (`L881`), clamps `<= 100`, dedups `lastBatteryLevel`, and calls `notify()` (`L1079–1081`) using NimBLE v2 (`val.getData()`/`val.getLength()`), **but still:**
  1. Retains the `onWrite()` `memcmp(lastToRadio, val.getData(), val.getLength()) != 0` missing-length / missing-time-window bug (`L496`).
  2. Sends unthrottled BLE notifies on 1% ADC oscillation.

### Not Implemented Upstream (Clean PR Candidates)
- **DFU / Reboot Persistence & 6h Dirty `NodeDB` Flush (`Power.cpp`, `main.{h,cpp}`, `NodeDB.{h,cpp}`, `AdminModule.cpp`, `BLEDfuSecure.cpp`):** Prevents firmware reflashes (BLE/USB DFU) and reboots from losing throttled `NodeDB` peers and RAM-only InkHUD message history.
- **Orphaned Emoji Tapback Suppression (`TextMessageModule.{h,cpp}`, `ExternalNotificationModule.cpp`, `MeshService.cpp`, `ThreadedMessageApplet.cpp`):** Prevents stray Port 1 emoji reactions (`decoded.emoji != 0 && decoded.reply_id != 0`) to unseen messages from ringing buzzers or overwriting InkHUD screens while keeping PhoneAPI forwarding intact.
- **`BatteryIconApplet.{h,cpp}`:** `0` upstream commits since `54e0d8d`; applies cleanly onto `develop` (`±2%` hysteresis + `+` charging icon).
- **`PositionsApplet.{h,cpp}`:** `0` upstream commits since `54e0d8d`; applies cleanly onto `develop` (`60 s` refresh cooldown + closes upstream's `// Todo` on `requestAutoshow()`).
- **`AppletFont.cpp` & `Applet.{h,cpp}` (`16×16` open-licensed inline emojis):** Upstream `AppletFont.cpp` still maps only ~24 emojis to `0x01..0x1F` (`0` commits since `54e0d8d`). To PR standalone, decouple `pm_emoji.*` from `USE_PICTOMESH` and adapt `Applet.cpp`'s `NodeInfoLite` accessors (`nodeInfoLiteHasUser(node)` / `node->short_name`).
- **`LogoApplet.cpp`:** `0` upstream commits since `54e0d8d` (BlipHop branding only).

### Upstream Changes Affecting Our Next Pin Bump
- **`MapApplet.{h,cpp}`:** Upstream added embedded & SD-card raster map tiles (`#12118`), manual zoom, and Waypoints + Geofences (`#10920`). Upstream **still lacks** our outlier-proof viewport, proximity clustering, zero-heap `.bss` scratch, `assert()` removals, `hop_limit == 0` div-by-zero fix (`L1096`), and LittleFS vector basemaps (for SD-less boards like MeshPocket)—but our `MapApplet` overlay will need to be reconciled with upstream Waypoints/Zoom when bumping `UPSTREAM_MESHTASTIC_COMMIT`.
- **`NodeInfoLite` API (`MapApplet`, `Applet`, `PictoMeshModule`):** Upstream slimmed `NodeInfoLite` (`nodeInfoLiteHasUser(node)`, `node->short_name`, and `nodeDB->copyNodePosition(node->num, pos)` instead of direct `node->position.*`).
- **`Router.cpp` & `nicheGraphics.h`:** `Router.cpp` added new `DecodeState` values (`DECODE_POLICY_REJECT`, `DECODE_SIGNATURE_MISMATCH`, `DECODE_FAILURE`) at `L1714–1716`; `nicheGraphics.h` added `WaypointListApplet` and `OLED_*` font-codepage macros.

### Recommended Upstream PR Queue (Against `meshtastic/firmware` `develop`)
1. **PR 1 — BLE `ToRadio` duplicate/prefix drop fix** (`NRF52Bluetooth.cpp` + `NimbleBluetooth.cpp`)
2. **PR 2 — nRF52 BLE Battery Service seeding + rate-limited `blebas.notify()`** (`NRF52Bluetooth.cpp`)
3. **PR 3 — InkHUD `BatteryIconApplet` hysteresis + `+` charging badge** (`BatteryIconApplet.{h,cpp}`)
4. **PR 4 — InkHUD `PositionsApplet` `60 s` cooldown + no background `requestAutoshow()`** (`PositionsApplet.{h,cpp}`)
5. *(Optional quick bugfix)* **PR 5 — InkHUD `MapApplet` `hop_limit == 0` div-by-zero guard** (`MapApplet.cpp:1096`)
6. **PR 6 — DFU / Reboot `NodeDB` & InkHUD persistence flush + 6h dirty `NodeDB` flush** (`Power.cpp`, `main.{h,cpp}`, `NodeDB.{h,cpp}`, `AdminModule.cpp`, `BLEDfuSecure.cpp`)
7. **PR 7 — Suppress local buzzer/UI notifications for orphaned emoji tapbacks** (`TextMessageModule.{h,cpp}`, `ExternalNotificationModule.cpp`, `MeshService.cpp`, `ThreadedMessageApplet.cpp`)

---

## 5. Upstream Rebase Checklist

When rebasing `.meshtastic-upstream` onto a newer Meshtastic tag:

1. Refresh `meshtastic_overlay/upstream_hooks.patch` from the 22 upstream-only files before checking out the new tag:
   ```powershell
   git -C .meshtastic-upstream diff --output=meshtastic_overlay/upstream_hooks.patch -- `
     src/Power.cpp `
     src/graphics/niche/InkHUD/Applets/User/ThreadedMessage/ThreadedMessageApplet.cpp `
     src/main.cpp `
     src/main.h `
     src/mesh/MeshService.cpp `
     src/mesh/NodeDB.cpp `
     src/mesh/NodeDB.h `
     src/mesh/PhoneAPI.cpp `
     src/mesh/RadioLibInterface.cpp `
     src/mesh/RadioLibInterface.h `
     src/mesh/Router.cpp `
     src/mesh/SX126xInterface.cpp `
     src/modules/AdminModule.cpp `
     src/modules/ExternalNotificationModule.cpp `
     src/modules/Modules.cpp `
     src/modules/TextMessageModule.cpp `
     src/modules/TextMessageModule.h `
     src/nimble/NimbleBluetooth.cpp `
     src/platform/nrf52/BLEDfuSecure.cpp `
     src/platform/nrf52/NRF52Bluetooth.cpp `
     variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h `
     variants/nrf52840/heltec_mesh_pocket/platformio.ini
   ```
2. Check out the new upstream Meshtastic tag in `.meshtastic-upstream` and update `UPSTREAM_MESHTASTIC_COMMIT`.
3. Run `python tools/apply_overlay.py .meshtastic-upstream` to reinstall `lib/bliphop_core/`, all overlay-mirrored files, `userPrefs.jsonc`, and `upstream_hooks.patch`.
4. Resolve any context shifts in `upstream_hooks.patch` (checking whether upstream has already merged the `NRF52Bluetooth` / `NimbleBluetooth` / `Power` / `SX126xInterface` fixes).
5. Diff InkHUD upstream updates against our mirrored `AppletFont`, `Applet`, `MapApplet`, `PositionsApplet`, `BatteryIconApplet`, and `LogoApplet` files.
6. Run both C99 unit test suites and verify PlatformIO builds (`heltec-mesh-pocket-5000-inkhud`, `heltec-mesh-pocket-10000-inkhud`, `tracker-t1000-e`, `rak4631`, and an ESP32 target such as `heltec-v3`), then append a §3 changelog entry.
