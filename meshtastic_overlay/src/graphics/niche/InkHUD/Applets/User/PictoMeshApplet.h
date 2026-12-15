/**
 * PictoMeshApplet — Static Receive-Only InkHUD Applet for Heltec MeshPocket Gen 1 (250x122 E-Ink)
 *
 * Layout (250 x 122 monochrome E-Ink):
 *  - Left  [0..121, 0..121]: 122x122 PictoMesh 1-bit canvas (vectors, text, stamps, Mini-JBIG)
 *  - Split [x = 123]:        1 px vertical divider
 *  - Right [126..249, 0..121]: Sender name, DM/Channel badge, packet progress bar,
 *                              audio note duration / transcript, status.
 *
 * Static-display v1: no interactive button menus or TX controls.
 * Debounces mid-stream E-Ink refreshes (2.0 s) so multi-packet Mini-JBIG photos
 * don't thrash or ghost the e-paper panel.
 */
#pragma once

#include "configuration.h"
#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(USE_PICTOMESH)

#include "graphics/niche/InkHUD/Applet.h"
#include "concurrency/OSThread.h"
#include "modules/PictoMeshModule.h"

namespace NicheGraphics::InkHUD {

class PictoMeshApplet : public Applet, private concurrency::OSThread
{
  public:
    PictoMeshApplet();

    /** Event-driven wake called by PictoMeshModule when a new packet arrives (0 idle polling). */
    static void notifyNewPacket();

    void onRender(bool full) override;
    void onForeground() override;

  protected:
    int32_t runOnce() override;

  private:
    static PictoMeshApplet *singleton_;
    static constexpr uint32_t MIDSTREAM_DEBOUNCE_MS = 2000u;
    static constexpr uint8_t  FULL_REFRESH_INTERVAL = 8u;

    uint32_t last_seen_rev_ = 0;
    uint32_t last_drawn_rev_ = 0;
    uint32_t last_draw_ms_ = 0;
    uint8_t  partial_refresh_count_ = 0;
};

} // namespace NicheGraphics::InkHUD

#endif /* MESHTASTIC_INCLUDE_INKHUD && USE_PICTOMESH */
