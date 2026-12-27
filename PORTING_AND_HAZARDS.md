# BlipHop on Meshtastic — Architecture Constraints, Hazards & Porting Guide

> **Primary Reference Target:** Heltec MeshPocket Gen 1 (`nRF52840`, `250 × 122` InkHUD) on `meshtastic/firmware` `v2.7.26.54e0d8d`
> **Related Docs:** [README.md](README.md) · [MODIFICATION_LOG.md](MODIFICATION_LOG.md)

This document captures the non-negotiable memory, concurrency, security, rendering, and RF driver invariants in `bliphop-firmware-meshtastic`, along with the verification checklist and notes for porting to other Meshtastic boards.

**Sections:** [1. Architecture Overview](#1-architecture-overview--rebase-surface) · [2. Critical Hazards (1–10)](#2-critical-hazards-do-not-break) · [3. Verification Checklist](#3-rebase--verification-checklist) · [4. Porting to Other Hardware](#4-porting-notes-for-other-meshtastic-devices)

---

## 1. Architecture Overview & Rebase Surface

To keep rebasing onto new Meshtastic releases simple, **~85% of BlipHop lives outside stock Meshtastic files**:

- **`lib/bliphop_core/`** — Pure C99, zero-`malloc`, zero Meshtastic/Arduino dependencies (wire parser, raw DEFLATE inflate, reassembler, Mini-JBIG decode/encode, `16×16` monochrome emoji atlas, `24×24` stamps, `5×7` font, canvas renderer, `PMBM` v1 vector basemap, `pm_wall` guestbook ring).
- **Drop-in standalone C++ files** — `PictoMeshModule.{h,cpp}`, `DoodleWallModule.{h,cpp}`, and `PictoMeshApplet.{h,cpp}`.
- **Minimal stock touchpoints** — Tracked file-by-file (all `21` modified stock files, exact diffstats, and upstream PR readiness) in [MODIFICATION_LOG.md](MODIFICATION_LOG.md).

### InkHUD APIs to Check Across Major Meshtastic Releases (`2.7.x` → `2.8.x`)

`SinglePortModule`, `NodeDB`, and `Channels` rarely break between releases. When rebasing `PictoMeshApplet.{h,cpp}` and the mirrored InkHUD applets, check:
- `onRender(bool full)` signature and `graphics/niche/InkHUD/Applet.h` include path.
- Foreground notification helper (`requestAutoshow()` vs. `bringToForeground()`).
- Full-refresh trigger enum (`Drivers::EInk::UpdateTypes::FULL`).
- Drawing/text primitives (`drawPixel`, `drawRect`, `fillRect`, `drawLine`, `printAt`, `printWrapped`, `fontSmall`, `fontMedium`).
- `nicheGraphics.h` `addApplet(...)` boolean arguments (`autoshow`, `activeByDefault`).

---

## 2. Critical Hazards (Do Not Break)

### Hazard 1 — Swallowing Packets Breaks Android BlipHop over BLE
- **Where:** `PictoMeshModule::handleReceived()` in [`meshtastic_overlay/src/modules/PictoMeshModule.cpp`](meshtastic_overlay/src/modules/PictoMeshModule.cpp).
- **Rule:** **ALWAYS return `ProcessMessage::CONTINUE`** for over-the-air packets, never `ProcessMessage::STOP` (local `to = myNodeNum` `EXT_CONTROL` RPCs return `STOP` intentionally so they do not transmit over LoRa).
- **Why:** Returning `STOP` on RX halts packet propagation inside Meshtastic's router—blocking BLE GATT delivery to the Android BlipHop app and breaking mesh forwarding.

### Hazard 2 — FreeRTOS Stack Overflow & Heap Fragmentation on `nRF52840`
- **Hardware ceiling:** `256 KB` total SRAM (SoftDevice S140 + Meshtastic + NodeDB + InkHUD leave roughly `~40–70 KB` headroom, and individual FreeRTOS thread stacks are only a few KB).
- **Rules:**
  1. **Zero `malloc`/`new` inside `bliphop_core`:** All working buffers (`pm_scratch_t` = `10,240 B`, `pm_reasm_t` = `10,704 B`, `pm_canvas_t` = `1,962 B`, total **`22,906 B` / `22.37 KB`**) live in static `.bss` on `PictoMeshModule`—**never** as local stack variables inside `handleReceived()` or `onRender()`.
  2. **Do not swap `pm_inflate.c` for stack-heavy `miniz/tinfl`:** `tinfl_decompressor` is ~10–11 KB and will blow a FreeRTOS stack if declared locally. `pm_inflate.c` uses `pm_scratch_t.inflate.out_buf` (`2,048 B`) directly as the LZ77 lookback window (valid because BlipHop enforces `MAX_INFLATED_BODY_BYTES = 2048`), keeping stack usage under ~1.6 KB with no 32 KB DEFLATE dictionary.

### Hazard 3 — Shared `pm_scratch_t` Union Aliasing (Concurrency Trap)
- **Where:** `PictoMeshModule::scratch_` ([`lib/bliphop_core/include/pm_types.h`](lib/bliphop_core/include/pm_types.h)).
- **Rule:** `scratch_` is a `union` shared between:
  - **Packet ingest** (`pm_parse_envelope` when `deflated == 1`, called in `handleReceived`), and
  - **Mini-JBIG decoding** (`pm_jbig_decode`, called inside `renderLatest` / `onRender`).
- **Why it is safe today:** Meshtastic's `OSThread` scheduler is cooperative on single-core `nRF52840`, so `handleReceived()` and `onRender()` never preempt each other mid-call, and `pm_reasm_ingest()` copies all needed bytes out of `scratch_.inflate.out_buf` before returning.
- **When it would break:** If you port to a dual-core ESP32 build with a preemptive UI task or invoke `pm_reasm_ingest()` from an ISR, you **must** either protect `scratch_` with a mutex or split `inflate.out_buf` (`2 KB`) into its own buffer.

### Hazard 4 — Naive Mini-JBIG Decoding Will OOM Immediately
- **Where:** [`lib/bliphop_core/src/pm_jbig.c`](lib/bliphop_core/src/pm_jbig.c).
- **Why:** Kotlin's `MiniJbigCodec.kt` allocates `ByteArray(w * h)` per plane (up to `196 KB` for `256×256` 3-bit), which crashes `nRF52840` instantly.
- **Design invariant:** Keep **1-bit-per-pixel packed planes** inside the `10,240 B` `pm_scratch_t` union:
  - `1-bit Thermal (≤ 256×256)`: `8 KB` packed plane + `2 KB` `probs[1024]` = `10.0 KB`.
  - `2/3-bit Retro Film (≤ 128×128)`: `3 × 2 KB` packed planes + `4 KB` `probs[2048]` = `10.0 KB`.
  - `> 128 px` multi-bit fallback: decodes **Plane 0 (Gray MSB) only** in `10.0 KB` (valid because Gray-coded MSB splits dark-half vs. light-half palette entries).

### Hazard 5 — Never Decode Mini-JBIG or Refresh E-Ink Inside Radio RX
- **Where:** `PictoMeshModule::handleReceived()` & `PictoMeshApplet::runOnce()`.
- **Why:** Decoding a `128×128` 2-bit Mini-JBIG image takes ~20–50 ms on a 64 MHz Cortex-M4F, and an E-Ink SPI refresh takes ~300–500 ms (partial) or ~2–3 s (full). Doing either inside `handleReceived()` stalls LoRa RX and ghosts the panel during 5–15 packet photo transfers.
- **Design invariant:** `handleReceived()` only parses/copies the packet and notifies `PictoMeshApplet`. `PictoMeshApplet` debounces mid-stream updates to `2,000 ms`, refreshes immediately on completion/cancel, sleeps with `INT32_MAX` when idle, and forces a full refresh every `8` partial refreshes to clear ghosting.

### Hazard 6 — Security & Protocol Corner-Case Guards (`C-1`, `C-2`, `C-4`, `C-16`)
Do not relax these checks in `pm_wire.c` / `pm_reasm.c` / `PictoMeshModule.cpp`:
- **Third-party relay trust gate (`C-1`):** Packets with `hasOrigSender == 1 && origSender != mp.from` are ONLY accepted on private encrypted group channels (`!is_direct && ch.settings.psk.size >= 16`). Meshtastic's 1-byte default PSK (`0x01` / `AQ==`) is public and **must** reject third-party relays.
- **Zip-bomb & media-bomb caps (`C-2`):** Hard caps `PM_MAX_INFLATED_BODY_BYTES = 2048` and `PM_RASTER_BUF_BYTES = 4096`. Any `RASTER_CHUNK` with `byteOffset + len > totalBytes` is silently dropped. `pm_jbig_decode` zero-pads truncated bitstreams and always terminates in deterministic `bpp * w * h` steps.
- **MTU-mismatch protection (`C-4`):** Reject any packet whose `env.total != slot->total_packets` for an active `(channel, isDirect, sender, msgId)` slot.
- **Cancel handling (`C-16`):** `PKT_CANCEL (2)` marks the slot canceled immediately so the sidebar stops waiting on missing chunks.

### Hazard 7 — Competing NACKs When Adding Future TX Support
- Static display v1 intentionally performs **zero RF TX** for reassembly recovery.
- `pm_reasm_missing_seqs()` is exposed for future standalone NACK recovery, **but before enabling NACK TX**, you MUST:
  1. Remain strictly passive while a phone/BLE client is connected (otherwise firmware and Android BlipHop transmit colliding NACKs).
  2. Enforce `isDirect` routing (unicast DM NACK vs. broadcast Channel NACK with `targetSender`) and a `12 s` SRM suppression window per the BlipHop Wire v1 specification.

### Hazard 8 — Rendering Visual Traps (`pm_render.c`)
- **Two-pass contrast halos:** When rendering stamps or text over a raster or grid, **never** draw the 1 px contrast halo (`!ink`) and foreground (`ink`) in the same pixel loop—neighbor halo writes overwrite adjacent foreground pixels into a hatched mess. Always run Pass 0 (all halo pixels) before Pass 1 (all foreground pixels).
- **Multi-packet `FRAME_BREAK` ordering:** Never rely on packet arrival order for flipbook frame state. `pm_reasm` stores `PM_OP_FRAME_BREAK` records in `slot->tlvs[]` sorted by `(seq, tlv_index)`, and `pm_render` tracks `cur_frame` during sorted replay so Frame 0 renders cleanly even if `seq = 1` arrives before `seq = 0`.

### Hazard 9 — `nRF52840` Flash Headroom on Future Meshtastic Releases
Measured `bliphop_core` footprint on Cortex-M4F (`-mcpu=cortex_m4 -Os`):
- **Flash (`.text` + `.rodata`):** **`~27.3 KB`** (`~20.1 KB` core + `7,144 B` `pm_emoji` 200-sprite `16×16` atlas + 86 aliases + category fallbacks; full `heltec-mesh-pocket-5000-inkhud` image sits at **`87.0%` Flash / `105.7 KB` free**).
- **Static RAM:** **`22,906 B` (`22.37 KB`)**, `0 B` heap (`pm_emoji` uses **`0 B` RAM**).

If a future Meshtastic release pushes `heltec-mesh-pocket-*-inkhud` close to the Flash ceiling, safely reclaim 30–80 KB in `platformio.ini` `build_flags`:
```ini
-D MESHTASTIC_EXCLUDE_PAXCOUNTER=1
-D MESHTASTIC_EXCLUDE_ATAK=1
-D MESHTASTIC_EXCLUDE_DETECTIONSENSOR=1
-D MESHTASTIC_EXCLUDE_AUDIO=1
-D MESHTASTIC_EXCLUDE_CANNEDMESSAGES=1
```

### Hazard 10 — Reboot-Free LoRa `reconfigure()` Pitfalls (Driver, Modules & External FEM Boards)
Stock Meshtastic forces a ~5 s reboot (`AdminModule.cpp`, `requiresReboot = true`) on any `LoRaConfig` change. BlipHop supports live reboot-free switching for **same-region Preset / Slot / Hop Limit** changes (`QUICK_PRESET_COMMIT`, `TEMP_PRESET_SET`, and `FW_CAP_BURST_HOP`), **but** porting or modifying this path must guard against four concrete hazards:
1. **Upstream `SX126xInterface::reconfigure()` latent bugs (`v2.7.26`):**
   - `bool SX126xInterface<T>::reconfigure()` returns `RADIOLIB_ERR_NONE` (`0` = `false`), uses hard `assert()`s on SPI errors, and **does not** re-apply RX sensitivity patches.
   - **Rule:** Check RadioLib return codes without `assert()`, fall back to `rebootAtMsec` if any register write fails or `GetStatus()` does not return to `RX`, and explicitly re-apply both `setRxBoostedGainMode(config.lora.sx126x_rx_boosted_gain)` and undocumented register **`0x8B5` bit 0** (cleared by Semtech `CALIBRATE_ALL` / AGC reset, otherwise silently losing ~2–3 dB RX sensitivity).
2. **Semtech Errata & Cross-Band Calibration:**
   - Switching between `250 kHz` (`LongFast`) and `500 kHz` (`ShortTurbo`) must invoke RadioLib `setBandwidth()` so Semtech Errata §15.1 (`TxModulation` register `0x0889` bit 2) updates properly.
   - Never cross major frequency bands (Region change) live without rebooting: `AirTime` duty-cycle tables, `myRegion->powerLimit`, `MQTT` root topics, and boot-cached module timers assume `myRegion` is immutable after boot.
3. **Router Queue & In-Flight Timing Races:**
   - Guard with `!isSending()` / `!isActivelyReceiving()` before touching SPI registers; suppress non-burst TX during bursts (`allowOutboundTxDuringBurst()`) and flush `txQueue` on burst revert (`flushPendingTxQueue()`) so fast-slot chunks never leak onto the home slot.
4. **Board-Level RF Front-End Relevance Beyond MeshPocket Gen 1:**
   - **External PA/LNA FEM boards** (Station G2, Heltec V4 / PA variants, RAK4631-PA, T-Deck Plus / LNA): always use Meshtastic's board-aware power clamping (`SX126X_MAX_POWER` / board power-offset path) rather than raw `lora.setOutputPower(rawDbm)` so live reconfiguration never overdrives an external PA.
   - **TCXO boards** (including MeshPocket Gen 1's DIO3 `1.8 V` TCXO): keep `reconfigure()` in warm standby (`STDBY_XOSC`), never cold `sleep()`, so TCXO warmup / PLL lock is preserved.
   - **Dual-band `LR1121` boards (900 MHz ↔ 2.4 GHz):** Out of scope for same-region live switching; Region changes still trigger a clean reboot.

---

## 3. Rebase & Verification Checklist

Whenever you update BlipHop's wire protocol, emoji atlas, or rebase onto a new Meshtastic release, run these checks in order:

1. **Refresh Kotlin Golden Fixtures (if wire protocol/codec changed):**
   ```powershell
   gradle :app:testDebugUnitTest --tests "app.bliphop.protocol.FirmwareGoldenFixtureExportTest"
   ```
2. **Run Both Desktop C99 Suites (`-Wall -Wextra -Werror`):**
   ```powershell
   cd lib/bliphop_core/test
   # Using gcc, clang, or `python -m ziglang cc`:
   gcc -std=c99 -Wall -Wextra -Werror -O2 -I../include -I../src `
       ../src/pm_inflate.c ../src/pm_wire.c ../src/pm_reasm.c ../src/pm_jbig.c ../src/pm_jbig_enc.c ../src/pm_emoji.c ../src/pm_render.c `
       test_bliphop_core.c -o test_bliphop_core.exe
   .\test_bliphop_core.exe

   gcc -std=c99 -Wall -Wextra -Werror -O2 -I../include -I../src `
       ../src/pm_inflate.c ../src/pm_wire.c ../src/pm_reasm.c ../src/pm_wall.c `
       test_pm_wall.c -o test_pm_wall.exe
   .\test_pm_wall.exe
   ```
   Confirm `ALL bliphop_core C99 TESTS PASSED!` and `pm_wall tests: 123 passed, 0 failed`.
3. **Build Firmware Targets & Verify Memory Map:**
   ```powershell
   cd .meshtastic-upstream
   pio run -e heltec-mesh-pocket-5000-inkhud
   pio run -e heltec-v3   # Verifies ESP32 NimbleBluetooth.cpp patch too
   ```
   Confirm Flash and RAM usage stay comfortably below limits with zero linker overflow.
4. **Over-the-Air Smoke Test (Android BlipHop → MeshPocket Gen 1):**
   - Send a 1-packet doodle + text + emoji + stamp (verifies raw DEFLATE, `16×16` emojis, and InkHUD autoshow).
   - Send a `128×128` Thermal and `128×128` Game Boy Mini-JBIG photo (verifies multi-packet reassembly, `2 s` refresh debounce, and dithered E-Ink rendering).
   - Send a CompressAI `codec = 1` photo and a SNAC voice note with transcript (verifies `[PHOTO / ON PHONE]` placeholder + sidebar transcript, no crash).
   - Connect Android BlipHop to the **same** MeshPocket over BLE while receiving from a second node (verifies `ProcessMessage::CONTINUE` delivers 100% of packets to Android alongside the MeshPocket screen).

---

## 4. Porting Notes for Other Meshtastic Devices

- **Other InkHUD E-Ink Nodes (LilyGo T-Echo `200×200`, Heltec Wireless Paper `250×122`, Vision Master E290 `296×128`):** Reuse `lib/bliphop_core` and `PictoMeshModule` untouched; adjust `PM_CANVAS_W`/`PM_CANVAS_H` in `pm_types.h` (or center `122×122` inside larger panels) and register `PictoMeshApplet` in that variant's `nicheGraphics.h`.
- **Color TFT Nodes (e.g., Heltec MeshPocket V2 `1.08"` TFT):** Reuse `pm_wire`, `pm_reasm`, and `pm_jbig` untouched—call `pm_jbig_get_index()` + `info.palette_rgb565[idx]` directly to output native RGB565 colors instead of 1-bit Bayer dithering.
