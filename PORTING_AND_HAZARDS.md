# BlipHop on MeshPocket â€” Porting Guide, Architecture Changes & Hazards

This document records every critical design decision, upstream Meshtastic touchpoint, memory constraint, and subtle hazard encountered when adding **BlipHop v1** support to **Heltec MeshPocket (Gen 1, `nRF52840`, `250 Ã— 122` InkHUD)** so anyone can cleanly reproduce, rebase onto future Meshtastic releases, or port to other Meshtastic hardware.

---

## 1. Complete Inventory of Modifications to Stock `meshtastic/firmware`

Base upstream commit: `meshtastic/firmware` `v2.7.26.54e0d8d`. For the full chronological modification log, exact diffstat, upstream-only vs. overlay-mirrored matrix, and rebase commands, see [MODIFICATION_LOG.md](./MODIFICATION_LOG.md). To keep rebasing trivial, **~85% of BlipHop lives in `lib/bliphop_core/`** (zero Meshtastic/Arduino headers) and drop-in overlay files (`PictoMeshModule.{h,cpp}`, `DoodleWallModule.{h,cpp}`, `PictoMeshApplet.{h,cpp}`).

### A. Core Wiring Hooks (Required for BlipHop / Doodle Wall)

| Stock Upstream File | Modification | Rebase Risk |
| :--- | :--- | :--- |
| `variants/nrf52840/heltec_mesh_pocket/platformio.ini` | Added `-D USE_PICTOMESH` to `build_flags` under `heltec-mesh-pocket-5000-inkhud` and `heltec-mesh-pocket-10000-inkhud`. *(Any other Meshtastic board builds standalone Doodle Wall via `PLATFORMIO_BUILD_FLAGS="-DUSE_BLIPHOP_WALL"` with zero `platformio.ini` edits.)* | Very low |
| `src/modules/Modules.cpp` | Instantiate `new PictoMeshModule();` (`#ifdef USE_PICTOMESH`) and `new DoodleWallModule();` (`#if defined(USE_BLIPHOP_WALL) \|\| defined(USE_PICTOMESH)`) inside `setupModules()`. | Very low |
| `src/mesh/Router.cpp` | Under `#ifdef USE_PICTOMESH`, call `PictoMeshModule::observeAirspacePacket(...)` on `shouldFilterReceived()` (duplicates) and post-`perhapsDecode()` (`RX_SRC_RADIO`) for zero-allocation RAM Airspace Survey counters. | Very low |
| `variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h` | Register `inkhud->addApplet("PictoMesh", new InkHUD::PictoMeshApplet, true, true);` under `#ifdef USE_PICTOMESH`. | Lowâ€“Moderate |
| `userPrefs.jsonc` | Set `USERPREFS_OEM_TEXT` (`"BlipHop"`), `USERPREFS_OEM_FONT_SIZE`, `USERPREFS_OEM_IMAGE_WIDTH` (`56`), `USERPREFS_OEM_IMAGE_HEIGHT` (`64`), and `USERPREFS_OEM_IMAGE_DATA` (Signal Buddy XBM, auto-merged by `tools/install_into_meshtastic.ps1`). | Very low |

### B. Stock Upstream Bug Fixes (Beneficial Even Without BlipHop)

| Stock Upstream File | Stock Bug Fixed | Details |
| :--- | :--- | :--- |
| `src/platform/nrf52/NRF52Bluetooth.cpp` | **1. Android "0% battery remaining" widget bug** | Stock initialized BLE Battery Service (`0x2A19`) to `0%` and only called `blebas.write()` (never `blebas.notify()`). Now seeds real `%` at boot & BLE connect, keeps local GATT RAM updated when disconnected (0 mA), and rate-limits `blebas.notify()` while connected to **at most once per 5 min** on `>= 2%` delta (`>= 1%` when `<= 15%`). |
| `src/platform/nrf52/NRF52Bluetooth.cpp` | **2. Silent `ToRadio` BLE duplicate/prefix drop** | Stock `onToRadioWrite()` ran `memcmp(lastToRadio, data, len)` without checking `len == lastToRadioLen` or a time window, silently dropping consecutive heartbeats, repeated RPCs, or matching prefixes. Now checks `len == lastToRadioLen` and only deduplicates within `< 250 ms`. |
| `src/Power.cpp` | **3. GPS-less boards never pushed battery % to BLE** | Stock only called `updateBatteryLevel()` inside `MeshService::refreshLocalMeshNode()` (primarily GPS-driven). Added a 3-line hook after `newStatus.notifyObservers(&powerStatus2)` to forward `powerStatus2.getBatteryChargePercent()` into rate-limited `updateBatteryLevel()` with zero extra ADC reads. |

### C. InkHUD Display, Power & Stability Upgrades (MeshPocket Overlay)

| Stock Upstream File | Modification | Why |
| :--- | :--- | :--- |
| `src/graphics/niche/InkHUD/Applets/Bases/Map/MapApplet.{h,cpp}` | Outlier-proof `{ourNode} âˆª {local inliers}` viewport, proximity node clustering, hop-weighted dots, radar rings, North arrow, scale bar, `<= 4 KB` `PMBM` v1 `DELTA8` vector basemap renderer, **zero per-render heap allocations** (fixed `.bss` arrays), removed `assert()` and `hop_limit == 0` div-by-zero traps. | Makes the `250 Ã— 122` e-ink map genuinely readable in dense urban meshes (~80+ nodes) with zero heap fragmentation. |
| `src/graphics/niche/InkHUD/Applets/User/Positions/PositionsApplet.{h,cpp}` | Added `60 s` minimum map-refresh cooldown and removed `requestAutoshow()` on routine background `POSITION` packets (only refreshes when already foregrounded or when our own node moves `> 50 m`). | Stops busy ~80-node urban meshes from thrashing the e-ink boost converter all day and hijacking incoming drawings/messages. |
| `src/graphics/niche/InkHUD/Applets/System/BatteryIcon/BatteryIconApplet.{h,cpp}` | Added `Â±2%` hysteresis (`>= 7%` drift from displayed 10% bucket) and a crisp `+` charging indicator when USB-C is charging. | Stops e-ink redraw flicker at 5% ADC noise boundaries and shows live charging status on screen. |
| `src/graphics/niche/InkHUD/Applets/System/Logo/LogoApplet.cpp` | Renders `USERPREFS_OEM_IMAGE_DATA` (Signal Buddy logo) on **shutdown & reboot screens too**, showing `"BlipHop"` on boot (`< 10 s`) and `textTitle` (`"Shutting Down..."` / node short name like `owlB`) on shutdown. | Stock intentionally fell back to the Meshtastic logo after 10 s uptime. |
| `src/graphics/niche/InkHUD/{AppletFont.cpp, Applet.h, Applet.cpp}` | Decodes **261 non-compound emojis** (`190` `12×12` sprites + `71` aliases via `pm_emoji`) into 7-bit-clean idempotent 2-byte tokens (`0x1C..0x1F` + `0x30..0x6F`), drops `U+FE0E`/`U+FE0F` & skin-tone modifiers, and measures/draws them inline in `printAt`, `getTextWidth`, and `printWrapped` (`0 B` heap). | Enables crisp monochrome emoji rendering across all regular Meshtastic messages, tapbacks, notifications, and node short names without touching individual applets. |

### D. New Standalone Files (Zero Stock Conflicts)
* `lib/bliphop_core/` — `pm_types.h`, `pm_wire.{h,c}`, `pm_inflate.{h,c}`, `pm_reasm.{h,c}`, `pm_jbig.{h,c}`, `pm_emoji.{h,c}`, `pm_emoji_12x12_data.h`, `pm_render.{h,c}`, `pm_basemap.{h,c}`, `pm_wall.{h,c}`, `pm_font5x7.h`, `pm_stamps_24x24.h`.
* `src/modules/PictoMeshModule.{h,cpp}` â€” Passive BlipHop `PRIVATE_APP` receiver, local `EXT_CONTROL` RPCs (zero-reboot preset quick-switch, RAM preset scanner + probe, passive airspace survey, `PMBM` v1 vector basemap), `.bss` static buffers, `INT32_MAX` idle sleep.
* `src/modules/DoodleWallModule.{h,cpp}` â€” Board-agnostic `BlipHopWall` public guestbook repeater (`1â€“4` pkt small ink well, 2-segment FIFO LittleFS ring, paced `hop_limit = 0` swap replies, `.bss` static buffers, `INT32_MAX` idle sleep).
* `src/graphics/niche/InkHUD/Applets/User/PictoMeshApplet.{h,cpp}` â€” Event-driven (`INT32_MAX` idle sleep, 0 wakeups when idle) `250 Ã— 122` e-ink drawing viewer.

### What to Check When Rebasing InkHUD (`PictoMeshApplet.{h,cpp}`)
`SinglePortModule`, `NodeDB`, and `Channels` rarely break between Meshtastic releases. When upgrading across major versions (e.g., `2.7.x` â†’ `2.8.x`), check these InkHUD APIs in `PictoMeshApplet.cpp`:
* `onRender(bool full)` signature and `Applet` base class header path (`graphics/niche/InkHUD/Applet.h`).
* Foreground notification helper (`requestAutoshow()` vs. `bringToForeground()`).
* Full-refresh trigger enum (`Drivers::EInk::UpdateTypes::FULL`).
* Text/drawing primitives (`drawPixel`, `drawRect`, `fillRect`, `drawLine`, `printAt`, `printWrapped`, `fontSmall`, `fontMedium`).
* `nicheGraphics.h` `addApplet(...)` boolean arguments (`autoshow`, `activeByDefault`).

---

## 2. Critical Hazards (Do Not Break)

### Hazard 1 â€” Swallowing Packets Breaks Android BlipHop over BLE
* **Where:** `PictoMeshModule::handleReceived()` in [PictoMeshModule.cpp](file:///C:/Users/Brandon/Projects/pictomesh/firmware/meshpocket/meshtastic_overlay/src/modules/PictoMeshModule.cpp).
* **Rule:** **ALWAYS return `ProcessMessage::CONTINUE`**, never `ProcessMessage::STOP`.
* **Why:** Returning `STOP` halts packet propagation inside Meshtastic's routerâ€”blocking BLE GATT delivery to the Android BlipHop app and breaking mesh forwarding.

### Hazard 2 â€” FreeRTOS Stack Overflow & Heap Fragmentation on `nRF52840`
* **Hardware ceiling:** `256 KB` total SRAM (SoftDevice S140 + Meshtastic + NodeDB + InkHUD leave roughly `~40â€“70 KB` free headroom, and individual FreeRTOS thread stacks are only a few KB).
* **Rules:**
  1. **Zero `malloc`/`new` inside `bliphop_core`:** All working buffers (`pm_scratch_t` = `10,240 B`, `pm_reasm_t` = `10,688 B`, `pm_canvas_t` = `1,962 B`, total **`22,890 B` / `22.35 KB`**) live as class members on the singleton `PictoMeshModule` instanceâ€”**never** as local stack variables inside `handleReceived()` or `onRender()`.
  2. **Do not swap `pm_inflate.c` for stack-heavy `miniz/tinfl`:** `tinfl_decompressor` is ~10â€“11 KB and will blow a FreeRTOS stack if declared locally. `pm_inflate.c` uses `pm_scratch_t.inflate.out_buf` (`2,048 B`) directly as the LZ77 lookback window (valid because BlipHop enforces `MAX_INFLATED_BODY_BYTES = 2048`), keeping stack usage under ~1.6 KB and needing no 32 KB DEFLATE dictionary.

### Hazard 3 â€” Shared `pm_scratch_t` Union Aliasing (Concurrency Trap)
* **Where:** `PictoMeshModule::scratch_` ([pm_types.h](file:///C:/Users/Brandon/Projects/pictomesh/lib/bliphop_core/include/pm_types.h)).
* **Rule:** `scratch_` is a `union` shared between:
  * **Packet ingest** (`pm_parse_envelope` when `deflated == 1`, called in `handleReceived`), and
  * **Mini-JBIG decoding** (`pm_jbig_decode`, called inside `renderLatest` / `onRender`).
* **Why it is safe today:** Meshtastic's `OSThread` scheduler is cooperative on single-core `nRF52840`, so `handleReceived()` and `onRender()` never preempt each other mid-call, and `pm_reasm_ingest()` finishes copying all needed bytes out of `scratch_.inflate.out_buf` before returning.
* **When it would break:** If you ever port this to a dual-core ESP32 build with a preemptive UI task or invoke `pm_reasm_ingest()` from an ISR, you **must** either protect `scratch_` with a mutex or split `inflate.out_buf` (`2 KB`) into its own separate buffer.

### Hazard 4 â€” Naive Mini-JBIG Decoding Will OOM Immediately
* **Where:** [pm_jbig.c](file:///C:/Users/Brandon/Projects/pictomesh/lib/bliphop_core/src/pm_jbig.c).
* **Why:** Kotlin's [MiniJbigCodec.kt](file:///C:/Users/Brandon/Projects/pictomesh/app/src/main/java/com/bliphop/app/media/MiniJbigCodec.kt) allocates `ByteArray(w * h)` per plane (up to `196 KB` for `256Ã—256` 3-bit). On `nRF52840`, that crashes instantly.
* **Design invariant:** Keep **1-bit-per-pixel packed planes** inside the `10,240 B` `pm_scratch_t` union:
  * `1-bit Thermal (â‰¤ 256Ã—256)`: `8 KB` packed plane + `2 KB` `probs[1024]` = `10.0 KB`.
  * `2/3-bit Retro Film (â‰¤ 128Ã—128)`: `3 Ã— 2 KB` packed planes + `4 KB` `probs[2048]` = `10.0 KB`.
  * `> 128 px` multi-bit fallback: decodes **Plane 0 (Gray MSB) only** in `10.0 KB` (valid because Gray-coded MSB cleanly splits dark-half vs. light-half palette entries).

### Hazard 5 â€” Never Decode Mini-JBIG or Refresh E-Ink Inside Radio RX
* **Where:** `PictoMeshModule::handleReceived()` & `PictoMeshApplet::runOnce()`.
* **Why:** Decoding a `128Ã—128` 2-bit Mini-JBIG image takes ~20â€“50 ms on a 64 MHz Cortex-M4F, and an E-Ink SPI refresh takes ~300â€“500 ms (partial) or ~2â€“3 s (full). Doing either directly inside `handleReceived()` stalls LoRa packet reception and ghosts the panel during 5â€“15 packet photo transfers.
* **Design invariant:** `handleReceived()` only parses/copies the packet and increments `revision_`. `PictoMeshApplet::runOnce()` polls on a 250 ms `OSThread`, debounces mid-stream updates to `2,000 ms`, refreshes immediately on completion/cancel, and forces a full refresh every `8` partial refreshes to clear ghosting.

### Hazard 6 â€” Security & Protocol Corner-Case Guards (`C-1`, `C-2`, `C-4`, `C-16`)
Do not relax these checks in `pm_wire.c` / `pm_reasm.c` / `PictoMeshModule.cpp`:
* **Third-party relay trust gate (`C-1`):** Packets with `hasOrigSender == 1 && origSender != mp.from` are ONLY accepted on private encrypted group channels (`!is_direct && ch.settings.psk.size >= 16`). Meshtastic's 1-byte default PSK (`0x01` / `AQ==`) is public and **must** reject third-party relays.
* **Zip-bomb & media-bomb caps (`C-2`):** Hard caps `PM_MAX_INFLATED_BODY_BYTES = 2048` and `PM_RASTER_BUF_BYTES = 4096`. Any `RASTER_CHUNK` with `byteOffset + len > totalBytes` is silently dropped. `pm_jbig_decode` zero-pads truncated bitstreams and always terminates in deterministic `bpp * w * h` steps.
* **MTU-mismatch protection (`C-4`):** Reject any packet whose `env.total != slot->total_packets` for an active `(channel, isDirect, sender, msgId)` slot.
* **Cancel handling (`C-16`):** `PKT_CANCEL (2)` marks the slot canceled immediately so the sidebar stops waiting on missing chunks.

### Hazard 7 â€” Competing NACKs When Adding Future TX Support
* Static display v1 intentionally performs **zero RF TX**.
* `pm_reasm_missing_seqs()` is already exposed for future standalone NACK recovery, **but before enabling NACK TX**, you MUST:
  1. Check whether a phone/BLE client is connected and remain strictly passive while paired (otherwise firmware + Android BlipHop both transmit colliding NACKs).
  2. Enforce `isDirect` routing (unicast DM NACK vs. broadcast Channel NACK with `targetSender`) and a `12 s` SRM suppression window per [wire_spec_v1.md Â§4](file:///C:/Users/Brandon/Projects/pictomesh/docs/wire_spec_v1.md#L332-L358).

### Hazard 8 â€” Rendering Visual Traps (`pm_render.c`)
* **Two-pass contrast halos:** When rendering stamps or text over a raster or grid, **never** draw the 1 px contrast halo (`!ink`) and foreground (`ink`) in the same pixel loopâ€”neighbor halo writes will overwrite adjacent solid foreground pixels into a hatched mess. Always run Pass 0 (all halo pixels) before Pass 1 (all foreground pixels).
* **Multi-packet `FRAME_BREAK` ordering:** Do not rely on packet arrival order for flipbook frame state. `pm_reasm` stores `PM_OP_FRAME_BREAK` records in `slot->tlvs[]` sorted by `(seq, tlv_index)`, and `pm_render` tracks `cur_frame` during sorted replay so Frame 0 renders cleanly even if `seq = 1` arrives before `seq = 0`.

### Hazard 9 — `nRF52840` Flash Headroom on Future Meshtastic Releases
Measured `bliphop_core` footprint on Cortex-M4F (`-mcpu=cortex_m4 -Os`):
* **Flash (`.text` + `.rodata`):** **`~24.7 KB`** (`20,067 B` core + `4,646 B` `pm_emoji` 261-emoji atlas, plus C++ InkHUD module/applet glue; full `heltec-mesh-pocket-5000-inkhud` image sits at **`86.6%` Flash / `109 KB` free**).
* **Static RAM:** **`22,906 B` (`22.37 KB`)**, `0 B` heap (`pm_emoji` uses **`0 B` RAM**).

If a future Meshtastic release pushes `heltec-mesh-pocket-*-inkhud` close to the `1 MB` Flash limit, reclaim 30â€“80 KB safely in `platformio.ini` `build_flags` by excluding unused modules:
```ini
-D MESHTASTIC_EXCLUDE_PAXCOUNTER=1
-D MESHTASTIC_EXCLUDE_ATAK=1
-D MESHTASTIC_EXCLUDE_DETECTIONSENSOR=1
-D MESHTASTIC_EXCLUDE_AUDIO=1
-D MESHTASTIC_EXCLUDE_CANNEDMESSAGES=1
```

### Hazard 10 â€” Reboot-Free LoRa `reconfigure()` Pitfalls (Driver, Modules & External FEM Boards)
Stock Meshtastic forces a ~5 s reboot (`AdminModule.cpp`, `requiresReboot = true`) on any `LoRaConfig` change. BlipHop's custom firmware supports live reboot-free switching for **same-region Preset / Slot / Hop Limit** changes (`QUICK_PRESET_COMMIT` / `TEMP_PRESET_SET` / future burst hopping), **but** porting or modifying this path must guard against four concrete hazards:
1. **Upstream `SX126xInterface::reconfigure()` latent bugs (`v2.7.26`):**
   * `bool SX126xInterface<T>::reconfigure()` (`src/mesh/SX126xInterface.cpp:258`) returns `RADIOLIB_ERR_NONE` (`0` = `false`!), uses hard `assert()`s on SPI errors, and **does not** re-apply RX sensitivity patchesâ€”proof upstream never exercises live reconfigure without rebooting.
   * **Rule:** Always check RadioLib return codes without `assert()`, fall back to a clean `rebootAtMsec` if any register write fails or `GetStatus()` doesn't return to `RX`, and explicitly re-apply both `setRxBoostedGainMode(config.lora.sx126x_rx_boosted_gain)` and undocumented register **`0x8B5` bit 0** (cleared by Semtech's `CALIBRATE_ALL` / AGC reset, otherwise silently losing ~2â€“3 dB RX sensitivity).
2. **Semtech Errata & Cross-Band Calibration:**
   * Switching between `250 kHz` (`LongFast`) and `500 kHz` (`ShortTurbo`) must invoke RadioLib `setBandwidth()` so Semtech Errata Â§15.1 (`TxModulation` register `0x0889` bit 2) updates properly.
   * Never cross major frequency bands (Region change) live without rebooting: `AirTime` duty-cycle tables, `myRegion->powerLimit`, `MQTT` root topics, and boot-cached module timers (`Position`, `Telemetry`, `NeighborInfo`) assume `myRegion` is immutable after boot.
3. **Router Queue & In-Flight Timing Races:**
   * Guard with `!isSending()` / `!isActivelyReceiving()` before touching SPI registers; isolate or flush `txQueue` / `ReliableRouter` pending retries on burst revert so `LongFast`-timed packets never spill onto a fast slot (or vice versa).
4. **Board-Level RF Front-End Relevance When Porting Beyond MeshPocket Gen 1:**
   * **External PA/LNA FEM boards (RELEVANT to BlipHop ports!):** MeshPocket Gen 1 uses a plain integrated `SX1262` (+22 dBm, internal PA), *but* popular Meshtastic boards enthusiasts flash (e.g., Station G2, Heltec V4 / PA variants, RAK4631-PA, T-Deck Plus / LNA boards) include external PA/LNA front-ends (`SX126X_RXEN`/`TXEN`, `LORA_PA_POWER`, board-specific TX power offsets). Always go through Meshtastic's board-aware power clamping (`SX126X_MAX_POWER` / board power-offset path) rather than calling raw `lora.setOutputPower(rawDbm)`, so live reconfiguration never overdrives an external PA!
   * **TCXO boards (including MeshPocket Gen 1's DIO3 `1.8 V` TCXO):** Keep `reconfigure()` in warm standby (`setStandby()` / `STDBY_XOSC`), never cold `sleep()`, so TCXO warmup / PLL lock is preserved.
   * **Dual-band `LR1121` boards (900 MHz â†” 2.4 GHz):** Out of scope for same-region live switching; Region changes continue to trigger a clean reboot.

---

## 3. Rebase & Verification Checklist

Whenever you update BlipHop's wire protocol or rebase onto a new Meshtastic Beta tag, run these 4 checks in order:

1. **Refresh Kotlin Golden Fixtures (if protocol/codec changed):**
   ```powershell
   gradle :app:testDebugUnitTest --tests "app.bliphop.protocol.FirmwareGoldenFixtureExportTest"
   ```
2. **Run Desktop C99 Bit-Exact Parity & Hardening Suite (`-Werror`):**
   ```powershell
   cd lib/bliphop_core/test
   # Using gcc, clang, or `python -m ziglang cc`:
   gcc -std=c99 -Wall -Wextra -Werror -O2 -I../include -I../src `
       ../src/pm_inflate.c ../src/pm_wire.c ../src/pm_reasm.c ../src/pm_jbig.c ../src/pm_emoji.c ../src/pm_render.c `
       test_bliphop_core.c -o test_bliphop_core.exe
   .\test_bliphop_core.exe
   ```
   Confirm `ALL BLIPHOP_CORE C99 TESTS PASSED!` and visually inspect `out_*.pbm` if rendering code changed.
3. **Build MeshPocket UF2 & Check Memory Map:**
   ```powershell
   pio run -e heltec-mesh-pocket-5000-inkhud
   pio run -e heltec-mesh-pocket-5000-inkhud -t size
   ```
   Confirm Flash and RAM usage stay comfortably below limits with zero linker overflow.
4. **Over-the-Air Smoke Test (Android BlipHop â†’ MeshPocket Gen 1):**
   * Send a 1-packet doodle + text + stamp (verifies raw DEFLATE + InkHUD autoshow).
   * Send a `128Ã—128` Thermal and `128Ã—128` Game Boy Mini-JBIG photo (verifies multi-packet reassembly, 2 s refresh debounce, and dithered E-Ink rendering).
   * Send a CompressAI `codec = 1` photo and a SNAC voice note with transcript (verifies `[PHOTO / ON PHONE]` placeholder + sidebar transcript, no crash).
   * Connect the Android BlipHop app to the **same** MeshPocket over BLE while receiving a message from a second node (verifies `ProcessMessage::CONTINUE` delivers 100% of packets to Android alongside the MeshPocket screen).

---

## 4. Porting Notes for Other Meshtastic Devices

* **Other InkHUD E-Ink Nodes (LilyGo T-Echo `200Ã—200`, Heltec Wireless Paper `250Ã—122`, Vision Master E290 `296Ã—128`):** Reuse `lib/bliphop_core` and `PictoMeshModule` untouched; adjust `PM_CANVAS_W`/`PM_CANVAS_H` in `pm_types.h` (or center `122Ã—122` inside larger panels) and register `PictoMeshApplet` in that variant's `nicheGraphics.h`.
* **Color TFT Nodes (e.g., Heltec MeshPocket V2 `1.08"` TFT):** Reuse `pm_wire`, `pm_reasm`, and `pm_jbig` untouchedâ€”call `pm_jbig_get_index()` + `info.palette_rgb565[idx]` directly to output native RGB565 colors instead of 1-bit Bayer dithering.
