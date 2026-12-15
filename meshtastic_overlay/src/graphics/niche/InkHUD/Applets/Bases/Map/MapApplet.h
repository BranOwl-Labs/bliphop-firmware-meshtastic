#ifdef MESHTASTIC_INCLUDE_INKHUD

/*
 * Upgraded InkHUD Base MapApplet (PictoMesh MeshPocket Gen 1 Overlay)
 *
 * Improvements over upstream MapApplet:
 *  1. Self-centered / outlier-resistant zoom (80th-percentile fit instead of
 *     letting one 80 km MQTT outlier crush 79 local nodes into an unreadable blob).
 *  2. Crisp radar range rings, North indicator, off-screen edge ticks, and
 *     fixed single-line scale bar.
 *  3. Proximity marker clustering & hop-based visual hierarchy (0-hop/Favorites
 *     prominent, 1-hop medium, 2+ hop compact dots, clustered overlaps as count pills).
 *  4. Optional phone-pushed PMBM v1 vector basemap layer (coastlines, rivers/lakes,
 *     major highways, borders) projected in fast tangent-plane meters at any zoom.
 */

#pragma once

#include "configuration.h"

#include "graphics/niche/InkHUD/Applet.h"

#include "MeshModule.h"
#include "gps/GeoCoord.h"

namespace NicheGraphics::InkHUD
{

class MapApplet : public Applet
{
  public:
    void onRender(bool full) override;

  protected:
    virtual bool shouldDrawNode(meshtastic_NodeInfoLite *node) { return true; } // Allow derived applets to filter the nodes
    virtual void getMapCenter(float *lat, float *lng);
    virtual void getMapSize(uint32_t *widthMeters, uint32_t *heightMeters);

    bool enoughMarkers();                                  // Anything to draw?
    void drawLabeledMarker(meshtastic_NodeInfoLite *node); // Highlight a specific marker

  private:
    struct Marker {
        float eastMeters = 0;  // Meters east of map center. Negative if west.
        float northMeters = 0; // Meters north of map center. Negative if south.
        bool hasHopsAway = false;
        uint8_t hopsAway = 0;
        bool isFavorite = false;
    };

    struct Cluster {
        int16_t x = 0;
        int16_t y = 0;
        uint16_t count = 1;
        bool hasHopsAway = false;
        uint8_t minHops = 255;
        bool hasFavorite = false;
    };

    Marker calculateMarker(float lat, float lng, bool hasHopsAway, uint8_t hopsAway, bool isFavorite = false);
    void calculateAllMarkers();
    void calculateMapScale();                           // Conversion factor for meters to pixels
    void drawCross(int16_t x, int16_t y, uint8_t size); // Draw the X used for labeled markers

    /* New layered map helpers */
    void drawBasemapLayer();
    void drawStyledLineClipped(float x0, float y0, float x1, float y1, uint8_t onPx, uint8_t offPx);
    void drawDottedCircle(int16_t cx, int16_t cy, int16_t r);
    void drawRadarAndChrome(int16_t selfX, int16_t selfY, uint16_t visibleNodes, uint16_t offscreenNodes);
    void drawClusteredMarkers(uint16_t *visibleOut, uint16_t *offscreenOut);

    static constexpr size_t kMaxMapMarkers  = 128u;
    static constexpr size_t kMaxMapClusters = 64u;

    float metersToPx = 0; // Conversion factor for meters to pixels
    float latCenter = 0;  // Map center: latitude
    float lngCenter = 0;  // Map center: longitude

    /* Static scratch storage in .bss: zero heap allocations per map render */
    static Marker markers_[kMaxMapMarkers];
    uint16_t markerCount = 0;
    uint32_t widthMeters = 0;  // Map width: meters
    uint32_t heightMeters = 0; // Map height: meters
};

} // namespace NicheGraphics::InkHUD

#endif
