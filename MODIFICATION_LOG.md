# Meshtastic Stock Firmware Modification Log

> **Upstream Base:** `meshtastic/firmware` `v2.7.26.54e0d8d` (`firmware/.meshtastic-upstream`)
> **Snapshot Diffstat:** `17` stock files modified + `6` standalone overlay C++ files + `lib/bliphop_core/` C99 library
> **Related Docs:** [PORTING_AND_HAZARDS.md](./PORTING_AND_HAZARDS.md) Â· [README.md](./README.md) Â· [docs/features/custom_firmware.md](../../docs/features/custom_firmware.md)

This log tracks every modification made to stock Meshtastic firmware, why it exists, whether it is automatically applied by [`tools/install_into_meshtastic.ps1`](./tools/install_into_meshtastic.ps1) or requires manual re-application when rebasing onto a newer Meshtastic release, and which changes are candidates for upstreaming to `meshtastic/firmware`.

---

## 1. Storage & Rebase Matrix

Files fall into three buckets:

- **Overlay-mirrored (`meshtastic_overlay/`):** Authoritative copy lives inside this repo and is copied over `firmware/.meshtastic-upstream` by `tools/install_into_meshtastic.ps1`.
- **Upstream-only patch (`.meshtastic-upstream`):** Small targeted edits directly inside the upstream clone; **must be re-applied (or `git cherry-pick`ed)** when upgrading the upstream checkout.
- **Standalone (`lib/bliphop_core/` & new modules/applets):** Zero upstream merge conflicts.

| # | Upstream Path | Category | Storage Mode | Targets Affected | Diff Size |
| :-: | :--- | :--- | :--- | :--- | :---: |
| 1 | `src/platform/nrf52/NRF52Bluetooth.cpp` | Stock bug fix | **Upstream-only patch** | All `nRF52840` (MeshPocket, T1000-E) | `+68 / -4` |
| 2 | `src/Power.cpp` | Stock bug fix | **Upstream-only patch** | All boards | `+4 / -0` |
| 3 | `src/modules/Modules.cpp` | Core wiring | **Upstream-only patch** | All boards (`#ifdef` gated) | `+12 / -0` |
| 4 | `src/mesh/Router.cpp` | Core wiring | **Upstream-only patch** | MeshPocket (`#ifdef USE_PICTOMESH`) | `+17 / -0` |
| 5 | `src/mesh/RadioLibInterface.{h,cpp}` | Burst hop helper | **Upstream-only patch** | MeshPocket (`#ifdef USE_PICTOMESH`) | `+21 / -0` |
| 6 | `src/mesh/SX126xInterface.cpp` | Burst hop guard & `0x8B5` | **Upstream-only patch** | SX126x boards (`#ifdef USE_PICTOMESH`) | `+13 / -1` |
| 7 | `variants/nrf52840/heltec_mesh_pocket/platformio.ini` | Core wiring | **Upstream-only patch** | MeshPocket 5000 & 10000 | `+2 / -0` |
| 8 | `variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h` | Core wiring | **Upstream-only patch** | MeshPocket InkHUD | `+6 / -0` |
| 9 | `userPrefs.jsonc` | Branding | **Overlay-mirrored** (`userPrefs.pictomesh.json`) | MeshPocket (merged by script) | `+5 / -5` |
| 10 | `src/graphics/niche/InkHUD/Applets/Bases/Map/MapApplet.{h,cpp}` | InkHUD upgrade | **Overlay-mirrored** | MeshPocket InkHUD | `+693 / -487` |
| 11 | `src/graphics/niche/InkHUD/Applets/User/Positions/PositionsApplet.{h,cpp}` | InkHUD power/UX | **Overlay-mirrored** | MeshPocket InkHUD | `+11 / -2` |
| 12 | `src/graphics/niche/InkHUD/Applets/System/BatteryIcon/BatteryIconApplet.{h,cpp}` | InkHUD power/UX | **Overlay-mirrored** | MeshPocket InkHUD | `+33 / -2` |
| 13 | `src/graphics/niche/InkHUD/Applets/System/Logo/LogoApplet.cpp` | Branding | **Overlay-mirrored** | MeshPocket InkHUD | `+42 / -16` |
| 14 | `src/graphics/niche/InkHUD/AppletFont.cpp` | InkHUD inline emojis | **Overlay-mirrored** | MeshPocket InkHUD (`#ifdef USE_PICTOMESH`) | `+25 / -0` |
| 15 | `src/graphics/niche/InkHUD/Applet.{h,cpp}` | InkHUD inline emojis | **Overlay-mirrored** | MeshPocket InkHUD (`#ifdef USE_PICTOMESH`) | `+152 / -8` |

*(Count totals `17` stock files when `.h` and `.cpp` pairs are counted individually.)*

---

## 2. Detailed File-by-File Breakdown

### A. Stock Upstream Bug Fixes (Upstream PR Candidates)

These fixes resolve real bugs in stock Meshtastic `v2.7.26` and benefit all users even without BlipHop enabled.

#### 1. `src/platform/nrf52/NRF52Bluetooth.cpp`
- **Issue 1 â€” Android Connected Devices widget permanently shows `"0% battery remaining"`:**
  - *Stock behavior:* `blebas.begin()` initialized BLE Battery Service (`0x2A19`) to `0%`, and `NRF52Bluetooth::sendBatteryLevel()` only called `blebas.write()` (never `blebas.notify()`).
  - *Modification:*
    - Seeds `blebas.write(pct)` immediately at `onConnect()` (and on first valid `Power` reading) so Android reads the real battery percentage upon connecting.
    - Tracks `lastBasWritten`, `lastBasNotified`, and `lastBasNotifyMs`.
    - When disconnected: updates local GATT RAM via `blebas.write()` only (`0 mA` radio cost).
    - When connected: calls `blebas.notify(connectionHandle, pct)` at most **once every 5 minutes** (`kBasMinNotifyIntervalMs = 300000`) and only when the charge changes by **`>= 2%`** (or **`>= 1%`** when battery is **`<= 15%`**).
- **Issue 2 â€” Silent BLE `ToRadio` duplicate / prefix packet drops:**
  - *Stock behavior:* `onToRadioWrite()` ran `memcmp(lastToRadio, data, len)` without checking `len == lastToRadioLen` or elapsed time. Any shorter packet matching the leading bytes of the previous write, or any identical consecutive heartbeat/RPC sent seconds later, was silently discarded.
  - *Modification:* Added `lastToRadioLen` and `lastToRadioMs` (cleared on `onDisconnect()`). Only treats a write as a BLE stack duplicate when `len == lastToRadioLen`, bytes match, and `(millis() - lastToRadioMs) < 250 ms` (`kToRadioDupWindowMs`).

#### 2. `src/Power.cpp`
- **Issue â€” GPS-less boards rarely or never push battery updates to BLE:**
  - *Stock behavior:* `updateBatteryLevel()` was only triggered inside `MeshService::refreshLocalMeshNode()` (primarily driven by GPS/position refreshes).
  - *Modification:* Included `BluetoothCommon.h` and added a 3-line hook at the end of `Power::readPowerStatus()` (immediately after `newStatus.notifyObservers(&powerStatus2)`):
    ```cpp
    if (hasBattery == OptTrue) {
        updateBatteryLevel(powerStatus2.getBatteryChargePercent());
    }
    ```
    Reuses the existing periodic ADC sample with **zero extra ADC reads**; rate limiting is enforced inside `NRF52Bluetooth.cpp`.

---

### B. InkHUD Display, Power & Stability Upgrades (MeshPocket Overlay)

#### 3. `src/graphics/niche/InkHUD/Applets/User/Positions/PositionsApplet.{h,cpp}`
- **Problem:** In dense urban meshes (~80+ nodes), stock `PositionsApplet` called `requestAutoshow()` on incoming `POSITION` packets and redrew the e-ink display continuouslyâ€”draining battery via repeated e-ink boost-converter refreshes and hijacking the screen away from incoming BlipHop drawings or text messages.
- **Modification:**
  - Removed `requestAutoshow()` on routine background `POSITION` packets.
  - Added a **`60 s` minimum refresh cooldown** (`lastMapRefreshMs`), only redrawing when the map is already foregrounded or when the local node itself moves **`> 50 m`**.

#### 4. `src/graphics/niche/InkHUD/Applets/System/BatteryIcon/BatteryIconApplet.{h,cpp}`
- **Problem:** ADC noise near 5% bucket boundaries caused repeated unnecessary e-ink icon redraws, and the icon did not clearly indicate active USB-C charging.
- **Modification:**
  - Added **`Â±2%` hysteresis** (requires `>= 7%` drift from the currently displayed 10% bucket before redrawing).
  - Added a crisp **`+` charging indicator** with a 1 px white halo when `isCharging` is true.

#### 5. `src/graphics/niche/InkHUD/Applets/Bases/Map/MapApplet.{h,cpp}`
- **Problem:** Stock InkHUD map packed all heard nodes (including 200+ km multi-hop outliers) into a featureless `250 Ã— 122` bounding box, allocated 6 `std::vector`s on the C++ heap every render, contained `assert()` crash traps, and could divide by zero when `hop_limit == 0`.
- **Modification:**
  - Outlier-proof `{ourNode} âˆª {local inliers}` viewport auto-scaling (ignoring far multi-hop outliers while tracking off-screen counts).
  - Proximity clustering (numbered cluster badges), hop-weighted node markers, concentric radar distance rings, North arrow, and scale bar.
  - Renders on-demand `<= 4 KB` `PMBM` v1 `DELTA8` vector basemaps (rivers, shorelines, highways) stored in LittleFS (`/pictomesh/basemap.pmbm`) via `bliphop_core/pm_basemap.c`.
  - **Zero per-render heap allocations:** Replaced all 6 `std::vector` temporaries with fixed static `.bss` scratch arrays (`kMaxMapMarkers = 128`, `kMaxMapClusters = 64`).
  - Removed `assert()` traps and guarded `hop_limit == 0` division.

#### 6. `src/graphics/niche/InkHUD/Applets/System/Logo/LogoApplet.cpp` & `userPrefs.jsonc`
- **Problem:** Stock `LogoApplet` only rendered `USERPREFS_OEM_IMAGE_DATA` during the first `10 s` of boot, falling back to the stock Meshtastic logo on shutdown/reboot screens.
- **Modification:**
  - Set `USERPREFS_OEM_TEXT = "BlipHop"` and Signal Buddy `56 × 64` XBM bitmap in [`meshtastic_overlay/userPrefs.pictomesh.json`](./meshtastic_overlay/userPrefs.pictomesh.json).
  - Updated `LogoApplet::onRender()` to render the Signal Buddy logo on **shutdown and reboot screens as well**, printing `"BlipHop"` on boot (`< 10 s` uptime) and `textTitle` (e.g., `"Shutting Down..."` or node short name like `owlB`) on shutdown.

#### 7. `src/graphics/niche/InkHUD/AppletFont.cpp` & `Applet.{h,cpp}` (Inline Monochrome Emojis)
- **Problem:** Stock InkHUD maps every non-extended-ASCII UTF-8 character (including all emojis in regular Meshtastic messages, tapbacks, and node short names) to `0x1A` (`SUB`), causing emoji messages to render blank/garbled and emoji short names (e.g. `🖍️`) to fall back to the last 4 hex digits of the node ID.
- **Modification (all `#ifdef USE_PICTOMESH` guarded, zero heap allocation):**
  - `AppletFont::decodeUTF8()` looks up multi-byte UTF-8 scalars in `pm_emoji_lookup()` (`190` unique `12×12` sprites + `71` semantic aliases = **`261` recognized non-compound emojis**), silently drops `U+FE0E`/`U+FE0F` and Fitzpatrick skin-tone modifiers (`U+1F3FB..U+1F3FF`), and emits a **7-bit-clean, idempotent 2-byte escape token** (`0x1C..0x1F` + `0x30..0x6F`) that never collides with NUL, spaces, newlines, `0x1A` (`SUB`), or extended ASCII—surviving double `parse()` calls (e.g. `NotificationApplet`).
  - `Applet::{measureTextWithEmojis, printTextWithEmojis, drawEmojiGlyph}` intercept `printAt()`, `getTextWidth()`, and `printWrapped()` (including long-word fallback splitting), vertically centering `12×12` sprites against the active `AppletFont` line box and blitting via `drawPixel(..., textcolor)` so crop (`getWrappedTextHeight`), rotation, and inverted white-on-black notification banners all work automatically across every InkHUD applet with zero per-applet edits.
  - `Applet::parseShortName()` guards against empty parsed strings and now renders supported emoji short names directly.

---

### C. Core Wiring Hooks (5 Minimal Integration Points)

#### 7. `variants/nrf52840/heltec_mesh_pocket/platformio.ini`
- Added `-D USE_PICTOMESH` to `build_flags` for `heltec-mesh-pocket-5000-inkhud` and `heltec-mesh-pocket-10000-inkhud`.
- *(Note: Other boards such as `tracker-t1000-e` do not edit `platformio.ini`; [`tools/build_wall_any_board.ps1`](./tools/build_wall_any_board.ps1) injects `-DUSE_BLIPHOP_WALL` via `PLATFORMIO_BUILD_FLAGS`.)*

#### 8. `src/modules/Modules.cpp`
- In `setupModules()`:
  - `#ifdef USE_PICTOMESH` â†’ `new PictoMeshModule();`
  - `#if (defined(USE_BLIPHOP_WALL) || defined(USE_PICTOMESH)) && !defined(MESHTASTIC_EXCLUDE_BLIPHOP_WALL)` â†’ `new DoodleWallModule();`

#### 9. `src/mesh/Router.cpp`
- Under `#ifdef USE_PICTOMESH`, calls `PictoMeshModule::observeAirspacePacket(p, isDuplicate, airtimeMs)` in:
  - `Router::handleReceived()` after `perhapsDecode(p)` for `src == RX_SRC_RADIO` (`isDuplicate = false`), and
  - `Router::perhapsHandleReceived()` inside `if (shouldFilterReceived(p))` (`isDuplicate = true`).
- Feeds passive, zero-allocation RAM Airspace Survey counters without altering routing decisions.

#### 10. `variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h`
- Under `#ifdef USE_PICTOMESH`, includes `PictoMeshApplet.h` and registers `inkhud->addApplet("PictoMesh", new InkHUD::PictoMeshApplet, true, true);` at highest auto-show priority.

---

### D. New Standalone Files (Zero Stock File Edits)

- **`lib/bliphop_core/`** — Portable zero-`malloc` C99 core: `pm_types.h`, `pm_wire.{h,c}`, `pm_inflate.{h,c}`, `pm_reasm.{h,c}`, `pm_jbig.{h,c}`, `pm_emoji.{h,c}`, `pm_emoji_12x12_data.h`, `pm_render.{h,c}`, `pm_basemap.{h,c}`, `pm_wall.{h,c}`, `pm_font5x7.h`, `pm_stamps_24x24.h`.
- **`src/modules/PictoMeshModule.{h,cpp}`** â€” Passive BlipHop `PRIVATE_APP` receiver + local `EXT_CONTROL` RPCs (capabilities query with `kCapDoodleWall = 0x20`, zero-reboot preset quick-switch, RAM preset scanner + quiet probe, passive airspace survey dump, on-demand `PMBM` v1 basemap storage). All large buffers (~25 KB) live in static `.bss`; sleeps indefinitely (`INT32_MAX`) when idle.
- **`src/modules/DoodleWallModule.{h,cpp}`** â€” Board-agnostic public guestbook repeater activating on channels named `BlipHopWall`, `BlipWall`, `BHWall`, or `DoodleWall`. Enforces `1â€“4` packet ink-well cap, 2-segment FIFO LittleFS ring (`48 KB` nRF52 / `256 KB` ESP32), `hop_limit = 0` paced swap replies (`K = 2`), loop-proof `PM_FLAG_HAS_ORIG_SENDER` tagging. Buffers (~6.5 KB) live in static `.bss`; sleeps indefinitely (`INT32_MAX`) when idle.
- **`src/graphics/niche/InkHUD/Applets/User/PictoMeshApplet.{h,cpp}`** â€” `250 Ã— 122` e-ink BlipHop drawing/photo viewer. Event-driven via `notifyNewPacket()` with `INT32_MAX` idle sleep (zero idle CPU wakeups), `2 s` mid-stream debounce, immediate completion render, and full refresh every `8` partial updates.

---

## 3. Chronological Changelog

### 2026-12-21 — Inline 12×12 Monochrome E-Ink Emoji Rendering (`pm_emoji` + InkHUD)
- **`tools/generate_emojis.py` & `lib/bliphop_core/{include/pm_emoji.h, src/pm_emoji.c, src/pm_emoji_12x12_data.h}`:** Added a tightly bit-packed `12×12` 1-bit monochrome emoji atlas covering **190 unique sprites + 71 semantic aliases = 261 non-compound emojis** (`4,084 B` `.rodata` tables; **`4,646 B` total Flash**, **`0 B` RAM** on Cortex-M4F), generated from `seguiemj.ttf` outlines plus 14 hand-tuned hero sprites (`☀️ ☁️ ☃️ ❤️ 🔥 🍑 ❄️ 🌧️ ⛈️ 📡 🔋 🦉 🖍️ 😍`).
- **`lib/bliphop_core/src/pm_render.c`:** Wired inline UTF-8 emoji rendering (with scaling, Q14 rotation, and two-pass contrast halos) into BlipHop `OP_TEXT`.
- **`meshtastic_overlay/src/graphics/niche/InkHUD/{AppletFont.cpp, Applet.h, Applet.cpp}`:** Wired 7-bit-clean idempotent 2-byte inline emoji tokens into InkHUD's central text measurement & drawing pipeline so all regular Meshtastic messages, tapbacks, notifications, and emoji node names render inline with zero per-applet edits and zero heap allocation.
- **Verification:** `test_bliphop_core.c` (`-std=c99 -Wall -Wextra -Werror`) all green + `heltec-mesh-pocket-5000-inkhud` clean build (`RAM 53.8%` `133,892 B`, `Flash 86.6%` `706,032 B`, `109 KB` Flash free).

### 2026-12-17 â€” Proposal A RAM-Only Burst Hopping (`FW_CAP_BURST_HOP = 0x80`)
- **`PictoMeshModule.{h,cpp}`:** Added autonomous RAM-only burst-hopping state machine (`0x0D`/`0x0E` OTA `OFFER/PING/DONE`/`ACK/DECLINE/PONG`, `0x80`/`0x8D`/`0x8E`/`0x8F` local RPCs), ~2 ms/slot pre-offer instant RSSI sniff across clean candidates, PKI/private-channel auth gate, ignored-peer check, `>= 5 s` cooldown & `<= 30%` 60 s duty cap, glare tie-breaker, rolling idle + hard watchdogs, and zero flash writes.
- **`Router.cpp`, `RadioLibInterface.{h,cpp}`, `SX126xInterface.cpp`:** Added `allowOutboundTxDuringBurst()` TX suppression + `hop_limit = 0` / `want_ack = false` enforcement, `sampleInstantRssi()`, `flushPendingTxQueue()` on burst revert, `resetAGC()` inhibit during active bursts, and `0x8B5` RX-boost re-apply in `SX126xInterface::reconfigure()`. Verified clean build on `heltec-mesh-pocket-5000-inkhud` (`RAM 53.2%`, `Flash 85.2%`).

### 2026-12-15 â€” Airspace Survey Self-Loopback Filter Fix
- **`PictoMeshModule.cpp` (`recordAirspacePacket`):** Added `p->from == 0u` check alongside `p->from == nodeDB->getNodeNum()` so phoneâ†’radio local loopback RPCs (`FW_SURVEY_QUERY`, `FW_CAPS_QUERY`, `FW_BASEMAP_*`, local `AdminMessage`) delivered via `Router::sendLocal()` â†’ `fromRadioQueue` are no longer falsely counted as incoming BlipHop LoRa packets.

### 2026-12-14 â€” Power, BLE & Stability Hardening + Board-Agnostic `BlipHopWall`
- **Stock bug fixes (`NRF52Bluetooth.cpp`, `Power.cpp`):**
  - Fixed Android Connected Devices widget showing `0% battery remaining` via boot/connect GATT seeding + rate-limited `blebas.notify()` (max 1 per 5 min, `>= 2%` delta or `>= 1%` below `15%`), hooked into `Power::readPowerStatus()` with zero extra ADC reads.
  - Fixed `onToRadioWrite()` duplicate/prefix silent drop bug using `lastToRadioLen` + `250 ms` deduplication window.
- **InkHUD power & reliability (`PositionsApplet`, `BatteryIconApplet`, `MapApplet`, `LogoApplet`, `userPrefs`):**
  - Stopped background `POSITION` packets from hijacking the screen or thrashing e-ink (`60 s` refresh cooldown, foreground or `> 50 m` self-move only).
  - Added `Â±2%` hysteresis and `+` charging indicator to `BatteryIconApplet`.
  - Eliminated all 6 per-render `std::vector` heap allocations in `MapApplet` (static `.bss` arrays), removed `assert()` calls, guarded `hop_limit == 0`.
  - Updated `USERPREFS_OEM_TEXT` to `"BlipHop"` and updated `LogoApplet` to draw the Signal Buddy logo on shutdown/reboot screens too.
- **Zero-idle-wakeup & static `.bss` modules (`PictoMeshModule`, `DoodleWallModule`, `PictoMeshApplet`):**
  - Moved `PictoMeshModule` (~25 KB) and `DoodleWallModule` (~6.5 KB) buffers off C++ heap into static `.bss`.
  - Switched `PictoMeshApplet`, `PictoMeshModule`, and `DoodleWallModule` to `INT32_MAX` idle sleep (0 wakeups when idle).
- **Board-agnostic Doodle Wall (`pm_wall.{h,c}`, `DoodleWallModule.{h,cpp}`, `build_wall_any_board.ps1`):**
  - Added `BlipHopWall` public repeater module (`kCapDoodleWall = 0x20`) and verified clean builds for both `heltec-mesh-pocket-5000-inkhud` (`RAM 53.2%`, `Flash 84.5%`) and `tracker-t1000-e` (`RAM 38.1%`, `Flash 59.8%`).

### 2026-12-13 â€” InkHUD Vector Basemap & Bounding-Box Alignment
- Implemented `pm_basemap.{h,c}` (`PMBM` v1 `DELTA8` polyline format, `<= 4 KB` in LittleFS) and `MapApplet` outlier-proof viewport, clustering, hop dots, radar rings, North arrow, scale bar, and vector basemap overlay.
- Added on-demand basemap upload RPC to `PictoMeshModule` and fixed viewport/basemap bounding-box alignment.

### 2026-12-11 â€“ 2026-12-12 â€” Live Preset Hopping, Regional Scan & Passive Airspace Survey
- Added zero-reboot `EXT_CONTROL` RPCs (`CAPS_QUERY`, `TEMP_PRESET_SET/REVERT`, `QUICK_PRESET_COMMIT`, `SCAN_PROBE`) to `PictoMeshModule`.
- Added passive `Router.cpp` hooks (`observeAirspacePacket`) for RAM-only Airspace Survey packet counters.
- Replaced stock Meshtastic boot logo with custom Signal Buddy XBM logo via `userPrefs.pictomesh.json` + `tools/generate_boot_logo.py`.

### 2026-12-09 â€“ 2026-12-10 â€” Initial v1 Static-Display Port (`MeshPocket Gen 1`)
- Built zero-`malloc` C99 `lib/bliphop_core/` (`pm_wire`, `pm_inflate`, `pm_reasm`, `pm_jbig`, `pm_render`, `pm_font5x7`, `pm_stamps_24x24`).
- Created `PictoMeshModule`, `PictoMeshApplet`, `install_into_meshtastic.ps1`, and initial wiring hooks in `platformio.ini`, `Modules.cpp`, and `nicheGraphics.h`.

---

## 4. Upstream Rebase Checklist

When rebasing `firmware/.meshtastic-upstream` onto a newer Meshtastic tag:

1. Save a patch of the 9 upstream-only files before checking out the new tag:
   ```powershell
   git -C firmware\.meshtastic-upstream diff -- `
     src/Power.cpp `
     src/platform/nrf52/NRF52Bluetooth.cpp `
     src/mesh/Router.cpp `
     src/mesh/RadioLibInterface.h `
     src/mesh/RadioLibInterface.cpp `
     src/mesh/SX126xInterface.cpp `
     src/modules/Modules.cpp `
     variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h `
     variants/nrf52840/heltec_mesh_pocket/platformio.ini > upstream-hooks.patch
   ```
2. Check out the new upstream Meshtastic tag in `firmware/.meshtastic-upstream`.
3. Run `.\tools\install_into_meshtastic.ps1 -MeshtasticDir .\firmware\.meshtastic-upstream` to reinstall `lib/bliphop_core/`, all overlay files (`AppletFont`, `Applet`, `MapApplet`, `PositionsApplet`, `BatteryIconApplet`, `LogoApplet`, `PictoMeshApplet`, `PictoMeshModule`, `DoodleWallModule`), and `userPrefs.jsonc`.
4. Re-apply `upstream-hooks.patch` (resolving any context shifts, and checking whether upstream has already fixed the `NRF52Bluetooth.cpp` / `Power.cpp` bugs).
5. Review InkHUD upstream diffs against our mirrored `AppletFont`, `Applet`, `MapApplet`, `PositionsApplet`, `BatteryIconApplet`, and `LogoApplet` files for any API changes.
6. Build and verify both targets (`heltec-mesh-pocket-5000-inkhud` and `tracker-t1000-e` via `build_wall_any_board.ps1`), stage fresh `.uf2` and `-ota.zip` files into `dist/`, and add a new entry to Â§3 above.
