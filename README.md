# BlipHop v1 Firmware Support for Heltec MeshPocket (Gen 1, InkHUD)

Static receive-and-render **BlipHop v1** support for the **Heltec MeshPocket Gen 1** (`nRF52840` + `SX1262` + `2.13"` `250 Ã— 122` 1-bit E-Ink running Meshtastic **InkHUD**).

## What Is Supported (v1 Static Display)

* **Texts (`0x04 TEXT`, `0x22 AUDIO_TRANSCRIPT`):** Scaled crisp 5×7 bitmap font (`1×` / `2×` / `3×`), optional `rot256` rotation, UTF-8 control/Bidi sanitization, auto-contrast + 1 px halo over rasters and Meme style, plus **inline `12×12` 1-bit monochrome emojis** (`pm_emoji`). Audio transcripts render in the right-hand sidebar.
* **InkHUD Inline Monochrome Emojis (Regular Meshtastic Messages & Node Names):** Renders **261 non-compound emojis** (`190` tightly bit-packed `12×12` sprites + `71` semantic aliases; `4,646 B` Flash total, `0 B` RAM) across all InkHUD screens (`AllMessage`, `ThreadedMessage`, `DM`, `Notification` banners, `NodeList`, `Map`, and emoji short names like `🖍️`), silently stripping `U+FE0E`/`U+FE0F` and Fitzpatrick skin-tone modifiers (`U+1F3FB..U+1F3FF`).
* **Vector Drawings (`0x01 CANVAS_META`, `0x02 STROKE_DELTA4`, `0x03 STROKE_ABS`, `0x24 BRUSH_STYLE`, `0x08 FRAME_BREAK`):** Thick-capsule strokes, integer quadratic BÃ©zier curve smoothing, eraser restoring the underlying background grid/theme, Sketch/Crayon 1-bit brush styles, and clean Frame-0 isolation for flipbooks.
* **Stamps (`0x05 STAMP`):** All 24 built-in v1 stamps (`0..23` matching `StampCatalog.kt`) + unknown fallback pre-baked as `24 Ã— 24` 1-bit sprites in Flash (`1,800 B` `.rodata`, `0 B` RAM) with fixed-point inverse-affine scaling and rotation.
* **Mini-JBIG Images (`0x06 RASTER_START`, `0x07 RASTER_CHUNK`, `0x09 RASTER_REF`, `codec = 2`):** Bit-exact 1/2/3-bit spatial Mini-JBIG decoder (`128Ã—128` 1/2/3-bit & `256Ã—256` 1-bit Thermal, plus Gray-code Plane-0 MSB fallback for oversized multi-bit images), 2Ã—2 Bayer dithering onto 1-bit E-Ink, and full 2D transform blitting.
* **Unsupported Media (`codec = 0/1`, `0x20/0x21`):** Clean `[PHOTO / ON PHONE]` placeholder and `[Voice Xs]` + transcript caption.
* **BLE Coexistence:** `PictoMeshModule` listens passively on `PortNum::PRIVATE_APP (256)` and **always returns `ProcessMessage::CONTINUE`** so packets still forward over BLE to the Android BlipHop app.
* **Upgraded InkHUD Map & Phone-Pushed Vector Basemap:** Replaces upstream `MapApplet` with self-centered 80th-percentile outlier-proof zoom, dotted radar range rings, proximity marker clustering + hop-based dot hierarchy, and a `<= 4 KB` `PMBM` v1 vector basemap layer (coastlines/rivers, major highways, borders) pushed from Android Radio Settings via local BLE `EXT_CONTROL` (`0x8A..0x8C`) and persisted in `/prefs/pm_basemap.bin`.
* **Future NACK Readiness:** `pm_reasm` tracks exact received `seq` bitmasks (`0..254`) and exposes `pm_reasm_missing_seqs()` for future standalone NACK TX without changing core structs.

## Static Memory Footprint (`nRF52840` â€” Zero `malloc`)

| Buffer | Size | Notes |
| :--- | ---: | :--- |
| `pm_canvas_t` | `1,952 B` | `122 Ã— 122` 1-bit offscreen canvas |
| `pm_reasm_t` | `~8.4 KB` | 2 static message slots + shared `4 KB` compressed raster buffer + `512 B` exact byte-coverage bitmap |
| `pm_scratch_t` (`union`) | `10,240 B` | Shared transient workspace for raw DEFLATE inflate (`2 KB`), 1-bit `256Ã—256` JBIG (`10 KB`), or 2/3-bit `128Ã—128` JBIG (`10 KB`) |
| **Total Static RAM** | **~20.6 KB** | **0 bytes heap allocation** |

## Directory Layout

* `lib/bliphop_core/` â€” Portable C99 library (PlatformIO compatible via `library.json`, zero Meshtastic/Arduino deps).
* `meshtastic_overlay/` â€” Drop-in `PictoMeshModule.{h,cpp}` and InkHUD `PictoMeshApplet.{h,cpp}` for `meshtastic/firmware`.
* `tools/generate_stamps.py` — Regenerates `src/pm_stamps_24x24.h` + `test/stamps_contact_sheet.pbm`.
* `tools/generate_emojis.py` — Regenerates `src/pm_emoji_12x12_data.h` + `test/emoji_contact_sheet.pbm` (190 monochrome `12×12` sprites + 71 aliases).
* `tools/install_into_meshtastic.ps1` â€” Copies `lib/bliphop_core` and `meshtastic_overlay` into a local `meshtastic/firmware` clone.
* [PORTING_AND_HAZARDS.md](PORTING_AND_HAZARDS.md) â€” Explicit record of upstream touchpoints, `nRF52840` memory/concurrency hazards, rebase checklist, and porting notes for other Meshtastic devices.

## Running Desktop C99 Verification Tests

1. Regenerate golden wire fixtures from Kotlin (optional, already checked in under `test/fixtures/`):
   ```powershell
   gradle :app:testDebugUnitTest --tests "app.bliphop.protocol.FirmwareGoldenFixtureExportTest"
   ```
2. Compile and run `test_bliphop_core.c` (with `gcc`, `clang`, or `python -m ziglang cc`):
   ```powershell
   cd lib/bliphop_core/test
   gcc -std=c99 -Wall -Wextra -Werror -I../include -I../src `
       ../src/pm_inflate.c ../src/pm_wire.c ../src/pm_reasm.c ../src/pm_jbig.c ../src/pm_emoji.c ../src/pm_render.c `
       test_bliphop_core.c -o test_bliphop_core.exe
   .\test_bliphop_core.exe
   ```
   This verifies bit-exact Mini-JBIG parity against Kotlin across 1/2/3-bit and odd dimensions, tests raw DEFLATE + out-of-order reassembly + `C-1/C-2/C-4/C-16` hardening, and writes `out_*.pbm` canvas renders for visual inspection.

## Building MeshPocket Gen 1 Firmware (`meshtastic/firmware`)

1. Clone upstream Meshtastic firmware:
   ```powershell
   git clone https://github.com/meshtastic/firmware.git ..\meshtastic-firmware
   cd ..\meshtastic-firmware
   git submodule update --init
   ```
2. Copy BlipHop core & overlay into the clone:
   ```powershell
   ..\bliphop\tools\install_into_meshtastic.ps1 -MeshtasticDir .
   ```
3. Add the **3 small wiring hooks** in `meshtastic-firmware`:
   * **`variants/nrf52840/heltec_mesh_pocket/platformio.ini`** â€” under `[env:heltec-mesh-pocket-5000-inkhud]` and `[env:heltec-mesh-pocket-10000-inkhud]`, add `-D USE_BLIPHOP` to `build_flags`.
   * **`src/modules/Modules.cpp`** â€” `#include "modules/PictoMeshModule.h"` and inside `setupModules()`:
     ```cpp
     #ifdef USE_BLIPHOP
     new PictoMeshModule();
     #endif
     ```
   * **`variants/nrf52840/heltec_mesh_pocket/nicheGraphics.h`** â€” `#include "graphics/niche/InkHUD/Applets/User/PictoMeshApplet.h"` and register alongside the existing user applets:
     ```cpp
     #ifdef USE_BLIPHOP
     inkhud->addApplet("BlipHop", new InkHUD::PictoMeshApplet, true, true);
     #endif
     ```
4. Build and flash UF2 (double-click MeshPocket RST button to mount the UF2 drive):
   ```powershell
   pio run -e heltec-mesh-pocket-5000-inkhud
   # or:
   pio run -e heltec-mesh-pocket-10000-inkhud
   ```
