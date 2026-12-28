# BlipHop Meshtastic Firmware Overlay

Optional custom firmware overlay and portable zero-`malloc` C99 decoder library (`lib/bliphop_core/`) for [meshtastic/firmware](https://github.com/meshtastic/firmware), maintained by **BranOwl Labs** for [BlipHop](https://bliphop.app).

> **Stock Meshtastic First:** Core BlipHop messaging, drawings, photos, voice notes, and BLE Direct work 100% on stock Meshtastic firmware. Flashing this overlay is strictly optional for standalone E-Ink rendering, RAM-only burst hopping, zero-reboot preset switching, and Doodle Wall repeaters.
>
> **Pinned Upstream Base:** `meshtastic/firmware` commit [`54e0d8d`](UPSTREAM_MESHTASTIC_COMMIT) (`v2.7.26.54e0d8d`).

**Quick Navigation:** [Hardware Targets](#supported-hardware-targets) · [BlipHop Features](#bliphop-features) · [Upstream Fixes](#general-meshtastic-fixes-upstream-candidates) · [Memory Footprint](#measured-memory-footprint-nrf52840--zero-malloc) · [Building](#building-firmware) · [Unit Tests](#running-desktop-c99-unit-tests) · [Docs](#documentation)

---

## Supported Hardware Targets

Pre-built Nordic BLE OTA DFU (`.zip`) and USB bootloader (`.uf2`) packages are built in CI ([`.github/workflows/release.yml`](.github/workflows/release.yml)) with `manifest.json` and `SHA256SUMS.txt` for in-app updates:

| PlatformIO Environment | Hardware | Capabilities |
| :--- | :--- | :--- |
| `heltec-mesh-pocket-5000-inkhud` | Heltec MeshPocket Gen 1 (`5000 mAh`, `nRF52840`, `250 × 122` E-Ink) | Full InkHUD BlipHop viewer, inline `16×16` emojis, upgraded Map + vector basemap, Burst Hop, Preset Quick-Switch & Scanner, Airspace Survey, Doodle Wall |
| `heltec-mesh-pocket-10000-inkhud` | Heltec MeshPocket Gen 1 (`10000 mAh`, `nRF52840`, `250 × 122` E-Ink) | Same as above |
| `tracker-t1000-e` | Seeed SenseCAP Card Tracker T1000-E (`nRF52840`) | Burst Hop, Preset Quick-Switch & Scanner, Airspace Survey, Doodle Wall |
| `rak4631` | RAK WisBlock 4631 (`nRF52840`) | Burst Hop, Preset Quick-Switch & Scanner, Airspace Survey, Doodle Wall |
| *Any Meshtastic board* | Built with `-D USE_BLIPHOP_WALL` | Standalone **Doodle Wall (`BlipHopWall`)** public sketch guestbook repeater |

---

## What's Included

### BlipHop Features

Enabled via `-D USE_PICTOMESH` (full BlipHop suite) or `-D USE_BLIPHOP_WALL` (standalone Doodle Wall repeater):

- **Static E-Ink Canvas Viewer (`PictoMeshApplet`, `250 × 122` InkHUD):**
  - Renders BlipHop v1 vector drawings (thick capsules, quadratic Bézier smoothing, 1-bit pattern fills with solid fills skipped for monochrome legibility, Sketch/Crayon 1-bit brushes, background-preserving eraser, flipbook Frame-0 isolation), `5×7` text with rotation & two-pass contrast halos, all 24 pre-baked `24 × 24` stamps (`1,800 B` Flash, `0 B` RAM), and bit-exact `1/2/3`-bit Mini-JBIG Retro Film photos (`2×2` Bayer dithered).
  - Shows clean `[PHOTO / ON PHONE]`, `[REMIX / ON PHONE]` (for `OP_BASE_REF` delta remixes), and `[Voice Xs]` + transcript placeholders for unsupported neural codecs (`codec = 0/1/3`).
  - Strictly passive on OTA RX (`ProcessMessage::CONTINUE`), so a paired Android BlipHop app receives every packet over BLE unchanged.
- **Open-Licensed `16×16` Inline Emojis (`pm_emoji`):**
  - Covers **200 unique `16×16` monochrome sprites + 86 explicit aliases + 5 Unicode category fallbacks** (unknown smileys → `😐`, foods → `🍔`, flags → `🚩` with country-flag pair collapsing, nature → `🌲`, animals → `🐶`), using `7,144 B` `.rodata` Flash and **`0 B` RAM**.
  - Works across BlipHop drawings and every InkHUD text screen (`AllMessage`, `ThreadedMessage`, `DM`, `Notification`, `NodeList`, `Map`, and emoji short names), stripping variation selectors, skin-tone modifiers, and flag tag characters.
  - Derived from Google Noto Emoji (SIL OFL-1.1) and original BranOwl Labs pixel art; compiled from a checked-in `1×` PNG with zero OS font dependencies.
- **Zero-Reboot Radio Control (`EXT_CONTROL`, local BLE only):**
  - **Preset Quick-Switch & Regional Scanner:** Live RAM-only passive RX dwells with automatic TTL watchdog revert and optional quiet probe.
  - **RAM-Only Burst Hopping (`FW_CAP_BURST_HOP`):** Autonomous short-dwell offload onto clean slots for multi-packet 0-hop transfers with PKI/private-channel auth gating, instant RSSI sniff, cooldown/duty caps, and zero flash writes.
  - **Radio-Side DM NACK & `RADIO_ONLY` ACK (`kCapDmRadioAck = 0x40`):** `224 B` static-RAM active-DM chunk bitmap (`pm_dm_ack`) that rescues dropped Burst-Hop chunks in `< 5 ms`, repairs missed multi-packet DM chunks when no BlipHop phone is connected (`EXT_SUBTYPE_DM_ACK 0x01` with `missingCount >= 1`), and emits explicit `EXT_SUBTYPE_DM_RADIO_ACK (0x13)` radio-only completion receipts without ever forging a BlipHop app receipt.
  - **Passive Airspace Survey:** Zero-allocation RAM packet, duplicate, and airtime counters.
- **Phone-Pushed Vector Basemaps (`PMBM` v1):** `<= 4 KB` tangent-plane coastlines, rivers, highways, and borders stored in LittleFS (`/prefs/pm_basemap.bin`).
- **Doodle Wall Repeater (`DoodleWallModule` / `pm_wall`):** Board-agnostic public guestbook on channel `BlipHopWall` with a 2-segment LittleFS FIFO ring and `hop_limit = 0` swap replies.

### General Meshtastic Fixes (Upstream Candidates)

In addition to BlipHop modules, this overlay carries standalone fixes for stock Meshtastic `v2.7.26` (tracked with upstream-PR readiness in [MODIFICATION_LOG.md](MODIFICATION_LOG.md)):

- **BLE Battery Service (`NRF52Bluetooth.cpp`, `NimbleBluetooth.cpp`, `Power.cpp`):** Seeds GATT `0x2A19` on boot/connect and adds rate-limited notifications (`<= 1 / 5 min`, `>= 2%` delta or `>= 1%` below `15%`) across nRF52 and ESP32, fixing Android's `"0% battery remaining"` bug on GPS-less boards.
- **BLE `ToRadio` Deduplication (`NRF52Bluetooth.cpp`, `NimbleBluetooth.cpp`):** Fixes missing packet-length and `250 ms` time-window checks that silently dropped consecutive identical packets or shorter prefix-matching writes.
- **SX126x `reconfigure()` RX Sensitivity (`SX126xInterface.cpp`):** Re-applies `sx126x_rx_boosted_gain` and register `0x8B5` after live `reconfigure()`.
- **DFU / Reboot Persistence & 6-Hour Dirty `NodeDB` Flush (`Power.cpp`, `main.{h,cpp}`, `NodeDB.{h,cpp}`, `AdminModule.cpp`, `BLEDfuSecure.cpp`):** Flushes deferred/in-RAM `NodeDB` entries, `MessageStore`, and InkHUD `notifyReboot` history before `Power::reboot()`, USB UF2/Serial DFU, and BLE OTA DFU (deferred 150 ms to the main loop outside SoftDevice callback context), plus a zero-overhead dirty-gated 6-hour `NodeDB` flush so newly discovered nodes and recent InkHUD messages survive firmware reflashes and reboots.
- **Orphaned Emoji Tapback Suppression (`TextMessageModule.{h,cpp}`, `ExternalNotificationModule.cpp`, `MeshService.cpp`, `ThreadedMessageApplet.cpp`):** Suppresses local buzzer/alarm, screen-wake, OLED, and InkHUD notifications for incoming Port 1 emoji tapbacks (`decoded.emoji != 0 && decoded.reply_id != 0`) whose `reply_id` is not in the radio's 50-entry recent text cache (covering both received and locally sent texts), while keeping PhoneAPI forwarding to connected mobile clients intact.
- **InkHUD Map, Power & Stability (`MapApplet`, `PositionsApplet`, `BatteryIconApplet`):** Outlier-proof local-inlier viewport, proximity clustering, hop-weighted markers, radar rings, shared `.bss` `MapScratch` union (zero per-render heap allocations), `60 s` map refresh cooldown, and `±2%` battery icon hysteresis with a `+` charging indicator.

---

## Measured Memory Footprint (`nRF52840` — Zero `malloc`)

All `bliphop_core` working buffers live in static `.bss` with **0 bytes of dynamic heap allocation**:

| Component | Static RAM | Flash (`.text` + `.rodata`) | Notes |
| :--- | ---: | ---: | :--- |
| `pm_canvas_t` | `1,962 B` | — | `122 × 122` 1-bit offscreen canvas + header state |
| `pm_reasm_t` | `10,704 B` | — | 2 message slots + shared `4 KB` compressed raster buffer + byte-coverage bitmap |
| `pm_scratch_t` (`union`) | `10,240 B` | — | Shared workspace for raw DEFLATE inflate (`2 KB`) or Mini-JBIG (`10 KB`) |
| `bliphop_core` (incl. `pm_emoji`) | **`22.37 KB`** (`22,906 B`) | **`~27.3 KB`** | Cortex-M4F (`-Os`); `pm_emoji` uses `7,144 B` `.rodata` Flash, `0 B` RAM |
| Full `heltec-mesh-pocket-5000-inkhud` image | **`52.9%`** (`131.7 / 248.8 KB`) | **`87.0%`** (`709.4 / 815.1 KB`) | `~105.7 KB` Flash headroom remaining |

---

## Repository Layout

| Path | Purpose |
| :--- | :--- |
| `lib/bliphop_core/` | Portable C99 decoder/renderer library (`library.json`, zero Meshtastic/Arduino deps) + desktop C99 tests under `test/`. |
| `meshtastic_overlay/` | Drop-in Meshtastic modules (`PictoMeshModule`, `DoodleWallModule`), InkHUD applets, OEM branding prefs (`userPrefs.pictomesh.json`), and `upstream_hooks.patch`. |
| `UPSTREAM_MESHTASTIC_COMMIT` | Exact pinned `meshtastic/firmware` SHA tested with this overlay. |
| `tools/apply_overlay.py` | Cross-platform installer that syncs `lib/bliphop_core/`, copies `meshtastic_overlay/src/`, merges `userPrefs.jsonc`, and applies `upstream_hooks.patch`. |
| `tools/install_into_meshtastic.ps1` | PowerShell helper for syncing `lib/bliphop_core/` and `meshtastic_overlay/` into an already-patched checkout. |
| `tools/build_wall_any_board.ps1` | Builds standalone `BlipHopWall` firmware for any Meshtastic target via `PLATFORMIO_BUILD_FLAGS="-DUSE_BLIPHOP_WALL"`. |
| `tools/package_release.py` | Packages verified BLE DFU `.zip`, `.uf2`, `manifest.json`, and `SHA256SUMS.txt` release artifacts. |
| `tools/generate_emojis.py`, `tools/emoji_16x16_atlas.png`, `tools/emoji_studio.html` | Pure-stdlib `16×16` monochrome emoji compiler, canonical `320×160` (`20×10`) sprite sheet, and standalone browser pixel editor. |
| `tools/generate_stamps.py`, `tools/generate_boot_logo.py` | Flash bitmap table generators for built-in stamps and the Signal Buddy boot/shutdown logo. |

---

## Building Firmware

### 1. Check out the pinned `meshtastic/firmware` commit

```bash
UPSTREAM_COMMIT=$(tr -d ' \r\n' < UPSTREAM_MESHTASTIC_COMMIT)
git init .meshtastic-upstream
git -C .meshtastic-upstream remote add origin https://github.com/meshtastic/firmware.git
git -C .meshtastic-upstream fetch --depth 1 origin "$UPSTREAM_COMMIT"
git -C .meshtastic-upstream checkout FETCH_HEAD
git -C .meshtastic-upstream submodule update --init --recursive --depth 1
```

*(On Windows PowerShell, set `$UPSTREAM_COMMIT = (Get-Content UPSTREAM_MESHTASTIC_COMMIT -Raw).Trim()` and pass `$UPSTREAM_COMMIT` in place of `"$UPSTREAM_COMMIT"`.)*

### 2. Apply BlipHop core, overlay, and upstream hooks

```bash
python tools/apply_overlay.py .meshtastic-upstream
```

### 3. Build with PlatformIO

```bash
cd .meshtastic-upstream

# Heltec MeshPocket Gen 1 (InkHUD, -D USE_PICTOMESH already enabled by patch)
pio run -e heltec-mesh-pocket-5000-inkhud
pio run -e heltec-mesh-pocket-10000-inkhud

# Headless nRF52840 targets (Burst Hop + Preset Scan + Doodle Wall)
PLATFORMIO_BUILD_FLAGS="-DUSE_PICTOMESH" pio run -e tracker-t1000-e
PLATFORMIO_BUILD_FLAGS="-DUSE_PICTOMESH" pio run -e rak4631

# Standalone Doodle Wall on any Meshtastic board (e.g., Heltec V3)
PLATFORMIO_BUILD_FLAGS="-DUSE_BLIPHOP_WALL" pio run -e heltec-v3
```

Flash the generated `.uf2` via the board's USB UF2 bootloader drive, or flash `-ota.zip` via Nordic BLE DFU / BlipHop's in-app updater.

---

## Running Desktop C99 Unit Tests

Golden wire fixtures live under `lib/bliphop_core/test/fixtures/` (exported from the Android repo with `gradle :app:testDebugUnitTest --tests "app.bliphop.protocol.FirmwareGoldenFixtureExportTest"`).

Compile and run both host C99 test suites with `gcc`, `clang`, or `python -m ziglang cc`:

```bash
cd lib/bliphop_core/test

# 1. Core wire, DEFLATE, reassembly, Mini-JBIG (decode + encode), emoji & renderer suite
gcc -std=c99 -Wall -Wextra -Werror -I../include -I../src \
    ../src/pm_inflate.c ../src/pm_wire.c ../src/pm_reasm.c \
    ../src/pm_jbig.c ../src/pm_jbig_enc.c ../src/pm_emoji.c ../src/pm_render.c \
    test_bliphop_core.c -o test_bliphop_core
./test_bliphop_core

# 2. Doodle Wall ring buffer & public-channel replay verification suite
gcc -std=c99 -Wall -Wextra -Werror -I../include -I../src \
    ../src/pm_inflate.c ../src/pm_wire.c ../src/pm_reasm.c ../src/pm_wall.c \
    test_pm_wall.c -o test_pm_wall
./test_pm_wall

# 3. Radio-side DM chunk tracker, partial NACK (0x01) & RADIO_ONLY ACK (0x13) suite
gcc -std=c99 -Wall -Wextra -Werror -I../include -I../src \
    ../src/pm_dm_ack.c test_pm_dm_ack.c -o test_pm_dm_ack
./test_pm_dm_ack
```

*(On Windows PowerShell, use backticks `` ` `` for line continuation and `.exe` output filenames.)*

### Editing the `16×16` Emoji Atlas

1. Open [`tools/emoji_studio.html`](tools/emoji_studio.html) directly in any browser, edit pixels, and download `emoji_16x16_atlas.png` (`320×160`) into `tools/`.
2. Run `python tools/generate_emojis.py` to regenerate `lib/bliphop_core/src/pm_emoji_16x16_data.h` and verify with `test_bliphop_core`.

---

## Documentation

- **[MODIFICATION_LOG.md](MODIFICATION_LOG.md)** — Authoritative file-by-file inventory of all 21 stock Meshtastic modifications, upstream PR readiness, changelog, and rebase checklist.
- **[PORTING_AND_HAZARDS.md](PORTING_AND_HAZARDS.md)** — Embedded RAM/stack/concurrency invariants, RF `reconfigure()` pitfalls, verification steps, and porting notes for other displays.
