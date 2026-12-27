#ifdef MESHTASTIC_INCLUDE_INKHUD

#include "./MapApplet.h"

#ifdef USE_PICTOMESH
#include "modules/PictoMeshModule.h"
#include "pm_basemap.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace NicheGraphics;

namespace NicheGraphics::InkHUD {
MapApplet::Marker MapApplet::markers_[MapApplet::kMaxMapMarkers];
}

namespace {

constexpr float kMinMapWidthMeters  = 1600.0f;
constexpr float kMinMapHeightMeters = 800.0f;
constexpr int16_t kClusterRadiusPx  = 9;

struct MapPtInfo {
    float em;
    float nm;
    float dist;
    bool isDirect;
};

struct MapCluster {
    int16_t x;
    int16_t y;
    uint16_t count;
    bool hasHopsAway;
    uint8_t minHops;
    bool hasFavorite;
};

/* Single shared .bss scratch union so non-overlapping map phases reuse RAM (~2.5 KB vs ~5.3 KB separate) */
union MapScratch {
    struct {
        float lats[128];
        float lngs[128];
    } median;
    struct {
        MapPtInfo pts[128];
        float dists[128];
    } bounds;
    float sizeDists[128];
    MapCluster clusters[64];
};
static MapScratch gMapScratch;

#ifdef USE_PICTOMESH
/* Cohen-Sutherland outcodes for fast segment clipping to [0, maxX] x [0, maxY] */
static uint8_t outCode(float x, float y, float maxX, float maxY)
{
    uint8_t c = 0;
    if (x < 0.0f) c |= 1u;
    else if (x > maxX) c |= 2u;
    if (y < 0.0f) c |= 4u;
    else if (y > maxY) c |= 8u;
    return c;
}

static bool clipLine(float &x0, float &y0, float &x1, float &y1, float maxX, float maxY)
{
    uint8_t c0 = outCode(x0, y0, maxX, maxY);
    uint8_t c1 = outCode(x1, y1, maxX, maxY);
    for (int iter = 0; iter < 8; iter++) {
        if ((c0 | c1) == 0u) return true;
        if ((c0 & c1) != 0u) return false;
        uint8_t out = c0 ? c0 : c1;
        float x = 0.0f, y = 0.0f;
        float dx = x1 - x0;
        float dy = y1 - y0;
        if (out & 8u) { // bottom
            x = (fabsf(dy) > 1e-4f) ? (x0 + dx * (maxY - y0) / dy) : x0;
            y = maxY;
        } else if (out & 4u) { // top
            x = (fabsf(dy) > 1e-4f) ? (x0 + dx * (0.0f - y0) / dy) : x0;
            y = 0.0f;
        } else if (out & 2u) { // right
            y = (fabsf(dx) > 1e-4f) ? (y0 + dy * (maxX - x0) / dx) : y0;
            x = maxX;
        } else { // left
            y = (fabsf(dx) > 1e-4f) ? (y0 + dy * (0.0f - x0) / dx) : y0;
            x = 0.0f;
        }
        if (out == c0) {
            x0 = x; y0 = y; c0 = outCode(x0, y0, maxX, maxY);
        } else {
            x1 = x; y1 = y; c1 = outCode(x1, y1, maxX, maxY);
        }
    }
    return false;
}
#endif

static void formatDistShort(float meters, bool imperial, char *out, size_t len)
{
    if (imperial) {
        float miles = meters / 1609.344f;
        if (miles < 0.2f) {
            snprintf(out, len, "%.0fft", meters * 3.28084f);
        } else if (miles < 10.0f) {
            snprintf(out, len, "%.1fmi", miles);
        } else {
            snprintf(out, len, "%.0fmi", miles);
        }
    } else {
        if (meters < 1000.0f) {
            snprintf(out, len, "%.0fm", meters);
        } else if (meters < 10000.0f) {
            snprintf(out, len, "%.1fkm", meters / 1000.0f);
        } else {
            snprintf(out, len, "%.0fkm", meters / 1000.0f);
        }
    }
}

static float pickNiceRingMeters(float targetMeters, bool imperial)
{
    if (imperial) {
        static const float kMi[] = {0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 25.0f, 50.0f, 100.0f};
        for (float m : kMi) {
            float meters = m * 1609.344f;
            if (meters >= targetMeters) return meters;
        }
        return 100.0f * 1609.344f;
    } else {
        static const float kM[] = {100.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f, 25000.0f, 50000.0f, 100000.0f};
        for (float meters : kM) {
            if (meters >= targetMeters) return meters;
        }
        return 100000.0f;
    }
}

} // namespace

#ifdef USE_PICTOMESH
void InkHUD::MapApplet::drawStyledLineClipped(float x0, float y0, float x1, float y1, uint8_t onPx, uint8_t offPx)
{
    const float maxX = (float)(width() - 1);
    const float maxY = (float)(height() - 1);
    if (!clipLine(x0, y0, x1, y1, maxX, maxY)) return;

    int16_t ix0 = (int16_t)lroundf(x0);
    int16_t iy0 = (int16_t)lroundf(y0);
    int16_t ix1 = (int16_t)lroundf(x1);
    int16_t iy1 = (int16_t)lroundf(y1);

    if (offPx == 0u) {
        drawLine(ix0, iy0, ix1, iy1, BLACK);
        return;
    }

    int16_t dx = abs(ix1 - ix0);
    int16_t sx = (ix0 < ix1) ? 1 : -1;
    int16_t dy = -abs(iy1 - iy0);
    int16_t sy = (iy0 < iy1) ? 1 : -1;
    int16_t err = dx + dy;
    const uint16_t period = (uint16_t)onPx + (uint16_t)offPx;
    uint16_t step = 0;

    const int maxSteps = (int)width() + (int)height() + 16;
    for (int guard = 0; guard < maxSteps; guard++) {
        if ((step % period) < onPx) {
            drawPixel(ix0, iy0, BLACK);
        }
        if (ix0 == ix1 && iy0 == iy1) break;
        int16_t e2 = (int16_t)(2 * err);
        if (e2 >= dy) { err += dy; ix0 += sx; }
        if (e2 <= dx) { err += dx; iy0 += sy; }
        step++;
    }
}
#endif

void InkHUD::MapApplet::drawDottedCircle(int16_t cx, int16_t cy, int16_t r)
{
    if (r < 6 || r > 320) return;
    /* Sample ~1 dot every 6 px around circumference so radar rings read softly on 1-bit E-Ink */
    const int steps = std::max(16, (int)(6.283185f * (float)r / 6.0f));
    const float dTheta = 6.283185f / (float)steps;
    const int16_t w = (int16_t)width();
    const int16_t h = (int16_t)height();
    for (int i = 0; i < steps; i++) {
        float a = dTheta * (float)i;
        int16_t px = cx + (int16_t)lroundf(cosf(a) * (float)r);
        int16_t py = cy + (int16_t)lroundf(sinf(a) * (float)r);
        if (px >= 0 && px < w && py >= 0 && py < h) {
            drawPixel(px, py, BLACK);
        }
    }
}

void InkHUD::MapApplet::drawBasemapLayer()
{
#ifdef USE_PICTOMESH
    PictoMeshModule *pm = PictoMeshModule::instance();
    if (!pm) return;

    size_t bmLen = 0;
    pm_basemap_header_t hdr = {};
    const uint8_t *bmBytes = pm->basemapData(&bmLen, &hdr);
    if (!bmBytes || bmLen < PM_BASEMAP_HEADER_BYTES || hdr.feature_count == 0u) return;

    const float bmLat = (float)hdr.center_lat_e7 * 1e-7f;
    const float bmLng = (float)hdr.center_lng_e7 * 1e-7f;
    const float distM = GeoCoord::latLongToMeter(latCenter, lngCenter, bmLat, bmLng);
    const float maxRelevantM = (float)hdr.radius_m * 2.0f + (float)std::max(widthMeters, heightMeters);
    if (distM > maxRelevantM) return;

    const float bearing = GeoCoord::bearing(latCenter, lngCenter, bmLat, bmLng);
    const float baseEastM = sinf(bearing) * distM;
    const float baseNorthM = cosf(bearing) * distM;

    const float cx = (float)X(0.5);
    const float cy = (float)Y(0.5);

    pm_basemap_cursor_t cur;
    if (!pm_basemap_cursor_init(&cur, bmBytes, bmLen, nullptr)) return;

    pm_basemap_feature_t feat;
    while (pm_basemap_next_feature(&cur, &feat)) {
        pm_basemap_pt_iter_t pit;
        pm_basemap_pt_iter_init(&pit, &feat, hdr.vertex_scale_m);

        if (feat.kind == PM_BM_LANDMARK) {
            float em = 0.0f, nm = 0.0f;
            if (pm_basemap_pt_iter_next(&pit, &em, &nm)) {
                int16_t px = (int16_t)lroundf(cx + (baseEastM + em) * metersToPx);
                int16_t py = (int16_t)lroundf(cy - (baseNorthM + nm) * metersToPx);
                if (px >= 2 && px < (int16_t)width() - 2 && py >= 2 && py < (int16_t)height() - 2) {
                    drawLine(px - 2, py, px + 2, py, BLACK);
                    drawLine(px, py - 2, px, py + 2, BLACK);
                }
            }
            continue;
        }

        uint8_t onPx = 1u, offPx = 0u;
        if (feat.kind == PM_BM_ROAD_MAJOR) {
            onPx = 3u; offPx = 3u; /* Dashed major highways */
        } else if (feat.kind == PM_BM_BORDER) {
            onPx = 1u; offPx = 3u; /* Dotted admin boundaries */
        }
        /* WATER_LINE & WATER_POLY render solid 1px shorelines/rivers */

        float prevX = 0.0f, prevY = 0.0f;
        float firstX = 0.0f, firstY = 0.0f;
        uint8_t ptIdx = 0u;
        float em = 0.0f, nm = 0.0f;
        while (pm_basemap_pt_iter_next(&pit, &em, &nm)) {
            float px = cx + (baseEastM + em) * metersToPx;
            float py = cy - (baseNorthM + nm) * metersToPx;
            if (ptIdx == 0u) {
                firstX = px;
                firstY = py;
            } else {
                drawStyledLineClipped(prevX, prevY, px, py, onPx, offPx);
            }
            prevX = px;
            prevY = py;
            ptIdx++;
        }
        if (feat.kind == PM_BM_WATER_POLY && ptIdx >= 3u) {
            drawStyledLineClipped(prevX, prevY, firstX, firstY, onPx, offPx);
        }
    }
#endif
}

void InkHUD::MapApplet::drawRadarAndChrome(int16_t selfX, int16_t selfY, uint16_t visibleNodes, uint16_t offscreenNodes)
{
    const bool imperial = (config.display.units == meshtastic_Config_DisplayConfig_DisplayUnits_IMPERIAL);
    const int16_t w = (int16_t)width();
    const int16_t h = (int16_t)height();

    /* Pick a clean round radar ring radius (~28% of min screen dim, so 1..2 rings fit cleanly on any display) */
    const float targetRingPx = std::max(18.0f, (float)std::min(w, h) * 0.28f);
    const float desiredRingM = (metersToPx > 1e-6f) ? (targetRingPx / metersToPx) : 1000.0f;
    const float ringM = pickNiceRingMeters(desiredRingM * 0.72f, imperial);
    const int16_t ringPx = (int16_t)lroundf(ringM * metersToPx);
    if (ringPx >= 14 && ringPx <= h) {
        drawDottedCircle(selfX, selfY, ringPx);
        if (ringPx * 2 <= w) {
            drawDottedCircle(selfX, selfY, (int16_t)(ringPx * 2));
        }
    }

    /* Compact North indicator (top-right) */
    setFont(fontSmall);
    setTextColor(BLACK);
    const int16_t nx = w - 10;
    fillRect(nx - 4, 1, 13, 15, WHITE);
    drawLine(nx + 2, 2, nx + 2, 6, BLACK);
    drawPixel(nx + 1, 3, BLACK);
    drawPixel(nx + 3, 3, BLACK);
    printAt(nx + 2, 14, "N", CENTER, BOTTOM);

    /* Compact node summary badge (top-left) when there are many or clipped nodes */
    if (visibleNodes + offscreenNodes >= 8u || offscreenNodes > 0u) {
        char badge[24];
        if (offscreenNodes > 0u) {
            snprintf(badge, sizeof(badge), "%u+%u>", (unsigned)visibleNodes, (unsigned)offscreenNodes);
        } else {
            snprintf(badge, sizeof(badge), "%un", (unsigned)visibleNodes);
        }
        int16_t bw = (int16_t)getTextWidth(badge);
        int16_t bh = (int16_t)getFont().lineHeight();
        fillRect(1, 1, bw + 5, bh + 3, WHITE);
        drawRect(1, 1, bw + 5, bh + 3, BLACK);
        printAt(3, 2, badge, LEFT, TOP);
    }

    /* Clean single bottom-left scale bar (matching ringM or quarter-width) */
    int16_t barPx = (ringPx >= 18 && ringPx <= (w / 3)) ? ringPx : (w / 4);
    float barM = (metersToPx > 1e-6f) ? ((float)barPx / metersToPx) : ringM;
    char scaleLabel[24];
    formatDistShort(barM, imperial, scaleLabel, sizeof(scaleLabel));

    int16_t lw = (int16_t)getTextWidth(scaleLabel);
    int16_t lh = (int16_t)getFont().lineHeight();
    int16_t barY = h - 3;
    int16_t barX = 3;
    fillRect(barX - 2, barY - lh - 3, std::max((int16_t)(barPx + 4), (int16_t)(lw + 4)), lh + 5, WHITE);
    drawLine(barX, barY, barX + barPx, barY, BLACK);
    drawLine(barX, barY - 3, barX, barY, BLACK);
    drawLine(barX + barPx, barY - 3, barX + barPx, barY, BLACK);
    printAt(barX + 1, barY - 2, scaleLabel, LEFT, BOTTOM);
}

void InkHUD::MapApplet::drawClusteredMarkers(uint16_t *visibleOut, uint16_t *offscreenOut)
{
    const int16_t w = (int16_t)width();
    const int16_t h = (int16_t)height();
    const int16_t cx = X(0.5);
    const int16_t cy = Y(0.5);

    /* Sort markers in-place (zero heap allocs) so Favorites and lowest-hop direct nodes win cluster priority */
    std::sort(markers_, markers_ + markerCount, [](const Marker &a, const Marker &b) {
        if (a.isFavorite != b.isFavorite) return a.isFavorite > b.isFavorite;
        uint8_t ha = a.hasHopsAway ? a.hopsAway : 254u;
        uint8_t hb = b.hasHopsAway ? b.hopsAway : 254u;
        return ha < hb;
    });

    MapCluster *clusters = gMapScratch.clusters;
    size_t clusterCount = 0;

    uint16_t vis = 0;
    uint16_t off = 0;
    const int32_t clusterDistSq = (int32_t)kClusterRadiusPx * (int32_t)kClusterRadiusPx;

    for (uint16_t mi = 0; mi < markerCount; mi++) {
        const Marker &m = markers_[mi];
        float fx = (float)cx + (m.eastMeters * metersToPx);
        float fy = (float)cy - (m.northMeters * metersToPx);

        if (fx < 4.0f || fx > (float)(w - 5) || fy < 4.0f || fy > (float)(h - 5)) {
            off++;
            /* Draw tiny 2px edge tick pointing toward off-screen outlier */
            float rx = fx - (float)cx;
            float ry = fy - (float)cy;
            float sx = (fabsf(rx) > 1e-3f) ? (((rx > 0) ? (float)(w - 2 - cx) : (float)(1 - cx)) / rx) : 1e9f;
            float sy = (fabsf(ry) > 1e-3f) ? (((ry > 0) ? (float)(h - 2 - cy) : (float)(1 - cy)) / ry) : 1e9f;
            float t = std::min(fabsf(sx), fabsf(sy));
            int16_t ex = std::max<int16_t>(1, std::min<int16_t>(w - 2, cx + (int16_t)lroundf(rx * t)));
            int16_t ey = std::max<int16_t>(1, std::min<int16_t>(h - 2, cy + (int16_t)lroundf(ry * t)));
            fillRect(ex - 1, ey - 1, 2, 2, BLACK);
            continue;
        }

        vis++;
        int16_t mx = (int16_t)lroundf(fx);
        int16_t my = (int16_t)lroundf(fy);

        bool merged = false;
        for (size_t ci = 0; ci < clusterCount; ci++) {
            MapCluster &cl = clusters[ci];
            int32_t dx = (int32_t)mx - (int32_t)cl.x;
            int32_t dy = (int32_t)my - (int32_t)cl.y;
            if (dx * dx + dy * dy <= clusterDistSq) {
                cl.count++;
                if (m.isFavorite) cl.hasFavorite = true;
                if (m.hasHopsAway && m.hopsAway < cl.minHops) {
                    cl.minHops = m.hopsAway;
                    cl.hasHopsAway = true;
                }
                merged = true;
                break;
            }
        }
        if (!merged && clusterCount < kMaxMapClusters) {
            MapCluster &cl = clusters[clusterCount++];
            cl.x = mx;
            cl.y = my;
            cl.count = 1;
            cl.hasFavorite = m.isFavorite;
            cl.hasHopsAway = m.hasHopsAway;
            cl.minHops = m.hasHopsAway ? m.hopsAway : 255u;
        }
    }

    /* Draw back-to-front: 2+ hop dots first, then 1-hop squares, then 0-hop/Favorites/clusters on top */
    setFont(fontSmall);
    for (int pass = 0; pass < 3; pass++) {
        for (size_t ci = 0; ci < clusterCount; ci++) {
            const MapCluster &cl = clusters[ci];
            const bool isCluster = (cl.count >= 2u);
            const bool isHigh = cl.hasFavorite || (cl.hasHopsAway && cl.minHops == 0u);
            const bool isMid = (!isHigh && cl.hasHopsAway && cl.minHops == 1u);

            int p = (isCluster || isHigh) ? 2 : (isMid ? 1 : 0);
            if (p != pass) continue;

            if (isCluster) {
                char numBuf[8];
                if (cl.count > 99u) {
                    snprintf(numBuf, sizeof(numBuf), "99+");
                } else {
                    snprintf(numBuf, sizeof(numBuf), "%u", (unsigned)cl.count);
                }
                int16_t tw = (int16_t)getTextWidth(numBuf);
                int16_t bw = std::max<int16_t>(11, tw + 4);
                int16_t bh = 11;
                int16_t bx = cl.x - (bw / 2);
                int16_t by = cl.y - (bh / 2);
                fillRect(bx - 1, by - 1, bw + 2, bh + 2, WHITE);
                fillRect(bx, by, bw, bh, BLACK);
                setTextColor(WHITE);
                printAt(cl.x, cl.y + 1, numBuf, CENTER, MIDDLE);
                setTextColor(BLACK);
            } else if (isHigh) {
                /* 0-hop direct or Favorite: crisp 9x9 box with white halo */
                fillRect(cl.x - 5, cl.y - 5, 11, 11, WHITE);
                fillRect(cl.x - 4, cl.y - 4, 9, 9, BLACK);
                setTextColor(WHITE);
                if (cl.hasFavorite) {
                    /* Compact crisp diamond inside favorite pin */
                    drawPixel(cl.x, cl.y - 2, WHITE);
                    drawLine(cl.x - 1, cl.y - 1, cl.x + 1, cl.y - 1, WHITE);
                    drawLine(cl.x - 2, cl.y, cl.x + 2, cl.y, WHITE);
                    drawLine(cl.x - 1, cl.y + 1, cl.x + 1, cl.y + 1, WHITE);
                    drawPixel(cl.x, cl.y + 2, WHITE);
                } else {
                    printAt(cl.x, cl.y + 1, "0", CENTER, MIDDLE);
                }
                setTextColor(BLACK);
            } else if (isMid) {
                /* 1-hop neighbor: 5x5 filled square with 1px white halo */
                fillRect(cl.x - 3, cl.y - 3, 7, 7, WHITE);
                fillRect(cl.x - 2, cl.y - 2, 5, 5, BLACK);
            } else {
                /* 2+ hop or unknown hop: crisp 3x3 dot with 1px white halo */
                fillRect(cl.x - 2, cl.y - 2, 5, 5, WHITE);
                fillRect(cl.x - 1, cl.y - 1, 3, 3, BLACK);
            }
        }
    }

    if (visibleOut) *visibleOut = vis;
    if (offscreenOut) *offscreenOut = off;
}

void InkHUD::MapApplet::onRender(bool full)
{
    (void)full;
    // Abort if no markers to render
    if (!enoughMarkers()) {
        printAt(X(0.5), Y(0.5) - (getFont().lineHeight() / 2), "Node positions", CENTER, MIDDLE);
        printAt(X(0.5), Y(0.5) + (getFont().lineHeight() / 2), "will appear here", CENTER, MIDDLE);
        return;
    }

    // 1. Center & scale (bounding box of {ourNode} U {local inlier nodes})
    getMapCenter(&latCenter, &lngCenter);
    calculateAllMarkers();
    getMapSize(&widthMeters, &heightMeters);
    calculateMapScale();
#ifdef USE_PICTOMESH
    if (PictoMeshModule *pm = PictoMeshModule::instance()) {
        pm->setLastRenderedViewport(latCenter, lngCenter, widthMeters, heightMeters);
    }
#endif

    // 2. Vector basemap (rivers/coastlines, major highways, borders)
    drawBasemapLayer();

    // 3. Determine our own screen point for radar rings + final bullseye
    int16_t selfX = X(0.5);
    int16_t selfY = Y(0.5);
    bool hasSelf = false;
    bool selfOnScreen = false;
    meshtastic_NodeInfoLite *ourNode = nodeDB->getMeshNode(nodeDB->getNodeNum());
    if (ourNode && nodeDB->hasValidPosition(ourNode)) {
        Marker self = calculateMarker(ourNode->position.latitude_i * 1e-7f, ourNode->position.longitude_i * 1e-7f, false, 0, false);
        const float fx = (float)X(0.5) + (self.eastMeters * metersToPx);
        const float fy = (float)Y(0.5) - (self.northMeters * metersToPx);
        hasSelf = true;
        if (fx >= 0.0f && fx < (float)width() && fy >= 0.0f && fy < (float)height()) {
            selfX = (int16_t)lroundf(fx);
            selfY = (int16_t)lroundf(fy);
            selfOnScreen = true;
        }
    }

    // 4. Clustered, decluttered node markers + off-screen edge ticks
    uint16_t visibleNodes = 0;
    uint16_t offscreenNodes = 0;
    drawClusteredMarkers(&visibleNodes, &offscreenNodes);

    // 5. Radar rings, North indicator, count badge, and scale bar
    drawRadarAndChrome(selfX, selfY, visibleNodes, offscreenNodes);

    // 6. Draw our own node LAST with crisp bullseye crosshair (or hollow anchor reticle if using basemap center)
    if (hasSelf && selfOnScreen) {
        fillCircle(selfX, selfY, 7, WHITE);
        drawCircle(selfX, selfY, 5, BLACK);
        fillCircle(selfX, selfY, 2, BLACK);
        drawLine(selfX - 7, selfY, selfX + 7, selfY, BLACK);
        drawLine(selfX, selfY - 7, selfX, selfY + 7, BLACK);
    } else if (!hasSelf) {
        fillCircle(selfX, selfY, 5, WHITE);
        drawCircle(selfX, selfY, 4, BLACK);
        drawLine(selfX - 6, selfY, selfX - 2, selfY, BLACK);
        drawLine(selfX + 2, selfY, selfX + 6, selfY, BLACK);
        drawLine(selfX, selfY - 6, selfX, selfY - 2, BLACK);
        drawLine(selfX, selfY + 2, selfX, selfY + 6, BLACK);
    }
}

void InkHUD::MapApplet::getMapCenter(float *lat, float *lng)
{
    /* Compute the exact bounding-box center of {ourNode} U {local inlier nodes} — matching
     * Android's VectorBasemapCodec.inferLocalBounds() so the fetched vector basemap fills
     * the entire 250x122 screen edge-to-edge with zero offset! */
    meshtastic_NodeInfoLite *ourNode = nodeDB->getMeshNode(nodeDB->getNodeNum());
    const bool hasSelf = (ourNode && nodeDB->hasValidPosition(ourNode));

#ifdef USE_PICTOMESH
    /* If our radio has no GPS/fixed position and a phone-pushed basemap is loaded, use the
     * basemap's exact precomputed viewport center directly! */
    if (!hasSelf) {
        if (PictoMeshModule *pm = PictoMeshModule::instance()) {
            size_t bmLen = 0;
            pm_basemap_header_t hdr = {};
            if (pm->basemapData(&bmLen, &hdr) && (hdr.center_lat_e7 != 0 || hdr.center_lng_e7 != 0)) {
                *lat = (float)hdr.center_lat_e7 * 1e-7f;
                *lng = (float)hdr.center_lng_e7 * 1e-7f;
                latCenter = *lat;
                lngCenter = *lng;
                return;
            }
        }
    }
#endif

    float anchorLat = 0.0f;
    float anchorLng = 0.0f;
    if (hasSelf) {
        anchorLat = ourNode->position.latitude_i * 1e-7f;
        anchorLng = ourNode->position.longitude_i * 1e-7f;
    } else {
        float *lats = gMapScratch.median.lats;
        float *lngs = gMapScratch.median.lngs;
        size_t coordCount = 0;
        for (uint32_t i = 0; i < nodeDB->getNumMeshNodes() && coordCount < kMaxMapMarkers; i++) {
            meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
            if (!nodeDB->hasValidPosition(node) || !shouldDrawNode(node)) continue;
            lats[coordCount] = node->position.latitude_i * 1e-7f;
            lngs[coordCount] = node->position.longitude_i * 1e-7f;
            coordCount++;
        }
        if (coordCount > 0u) {
            std::sort(lats, lats + coordCount);
            std::sort(lngs, lngs + coordCount);
            anchorLat = lats[coordCount / 2];
            anchorLng = lngs[coordCount / 2];
        }
    }

    /* Project candidate peers relative to anchor to reject distant multi-hop outliers (zero heap allocs) */
    MapPtInfo *pts = gMapScratch.bounds.pts;
    float *dists = gMapScratch.bounds.dists;
    size_t ptCount = 0;
    size_t directCount = 0;
    for (uint32_t i = 0; i < nodeDB->getNumMeshNodes() && ptCount < kMaxMapMarkers; i++) {
        meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
        if (!nodeDB->hasValidPosition(node) || !shouldDrawNode(node)) continue;
        if (node->num == nodeDB->getNodeNum()) continue;
        float nLat = node->position.latitude_i * 1e-7f;
        float nLng = node->position.longitude_i * 1e-7f;
        float d = GeoCoord::latLongToMeter(anchorLat, anchorLng, nLat, nLng);
        float b = GeoCoord::bearing(anchorLat, anchorLng, nLat, nLng);
        bool isDir = (node->is_favorite || (node->has_hops_away && node->hops_away <= 1u));
        pts[ptCount++] = {sinf(b) * d, cosf(b) * d, d, isDir};
        if (isDir) directCount++;
    }

    if (ptCount == 0u) {
        *lat = anchorLat;
        *lng = anchorLng;
        latCenter = *lat;
        lngCenter = *lng;
        return;
    }

    const bool useDirect = (directCount >= 2u);
    size_t distCount = 0;
    for (size_t i = 0; i < ptCount; i++) {
        if (!useDirect || pts[i].isDirect) {
            dists[distCount++] = pts[i].dist;
        }
    }
    std::sort(dists, dists + distCount);
    const float fence = std::max(dists[distCount / 2] * 2.5f, 5000.0f);

    float minE = hasSelf ? 0.0f : 1e9f;
    float maxE = hasSelf ? 0.0f : -1e9f;
    float minN = hasSelf ? 0.0f : 1e9f;
    float maxN = hasSelf ? 0.0f : -1e9f;
    bool any = hasSelf;
    for (size_t i = 0; i < ptCount; i++) {
        if (useDirect && !pts[i].isDirect) continue;
        if (pts[i].dist <= fence) {
            minE = std::min(minE, pts[i].em);
            maxE = std::max(maxE, pts[i].em);
            minN = std::min(minN, pts[i].nm);
            maxN = std::max(maxN, pts[i].nm);
            any = true;
        }
    }
    if (!any) {
        *lat = anchorLat;
        *lng = anchorLng;
        latCenter = *lat;
        lngCenter = *lng;
        return;
    }

    const float midE = (minE + maxE) * 0.5f;
    const float midN = (minN + maxN) * 0.5f;
    const float latRad = anchorLat * (3.14159265f / 180.0f);
    const float mPerDegLat = 111132.92f - 559.82f * cosf(2.0f * latRad);
    const float mPerDegLon = std::max(1000.0f, 111412.84f * cosf(latRad));
    *lat = anchorLat + (midN / mPerDegLat);
    *lng = anchorLng + (midE / mPerDegLon);
    latCenter = *lat;
    lngCenter = *lng;
}

void InkHUD::MapApplet::getMapSize(uint32_t *wMeters, uint32_t *hMeters)
{
    const float aspect = (height() > 0) ? ((float)width() / (float)height()) : 2.0f;

    if (markerCount == 0u) {
        *wMeters = (uint32_t)kMinMapWidthMeters;
        *hMeters = (uint32_t)kMinMapHeightMeters;
        return;
    }

    /* Fit the exact bounding box of {ourNode} U {local inlier nodes} (zero heap allocs) */
    float *dists = gMapScratch.sizeDists;
    size_t directCount = 0;
    for (uint16_t i = 0; i < markerCount; i++) {
        if (markers_[i].isFavorite || (markers_[i].hasHopsAway && markers_[i].hopsAway <= 1u)) {
            directCount++;
        }
    }
    const bool useDirect = (directCount >= 2u);
    size_t distCount = 0;
    for (uint16_t i = 0; i < markerCount; i++) {
        const Marker &m = markers_[i];
        if (!useDirect || m.isFavorite || (m.hasHopsAway && m.hopsAway <= 1u)) {
            dists[distCount++] = hypotf(m.eastMeters, m.northMeters);
        }
    }
    std::sort(dists, dists + distCount);
    const float fence = std::max(dists[distCount / 2] * 2.5f, 5000.0f);

    float maxAbsE = kMinMapWidthMeters * 0.5f;
    float maxAbsN = kMinMapHeightMeters * 0.5f;
    for (uint16_t i = 0; i < markerCount; i++) {
        const Marker &m = markers_[i];
        if (useDirect && !(m.isFavorite || (m.hasHopsAway && m.hopsAway <= 1u))) continue;
        float d = hypotf(m.eastMeters, m.northMeters);
        if (d <= fence) {
            maxAbsE = std::max(maxAbsE, fabsf(m.eastMeters));
            maxAbsN = std::max(maxAbsN, fabsf(m.northMeters));
        }
    }
    meshtastic_NodeInfoLite *ourNode = nodeDB->getMeshNode(nodeDB->getNodeNum());
    if (ourNode && nodeDB->hasValidPosition(ourNode)) {
        Marker self = calculateMarker(ourNode->position.latitude_i * 1e-7f, ourNode->position.longitude_i * 1e-7f, false, 0, false);
        maxAbsE = std::max(maxAbsE, fabsf(self.eastMeters));
        maxAbsN = std::max(maxAbsN, fabsf(self.northMeters));
    }

    float outW = std::max(kMinMapWidthMeters, maxAbsE * 2.0f * 1.18f);
    float outH = std::max(kMinMapHeightMeters, maxAbsN * 2.0f * 1.18f);
    if (outW / outH > aspect) {
        outH = outW / aspect;
    } else {
        outW = outH * aspect;
    }
    *wMeters = (uint32_t)outW;
    *hMeters = (uint32_t)outH;
}

InkHUD::MapApplet::Marker InkHUD::MapApplet::calculateMarker(float lat, float lng, bool hasHopsAway, uint8_t hopsAway, bool isFavorite)
{
    if (lat == 0.0f && lng == 0.0f) {
        Marker empty;
        return empty;
    }

    float distanceFromCenter = GeoCoord::latLongToMeter(latCenter, lngCenter, lat, lng);
    float bearingFromCenter = GeoCoord::bearing(latCenter, lngCenter, lat, lng);

    Marker m;
    m.eastMeters = sinf(bearingFromCenter) * distanceFromCenter;
    m.northMeters = cosf(bearingFromCenter) * distanceFromCenter;
    m.hasHopsAway = hasHopsAway;
    m.hopsAway = hopsAway;
    m.isFavorite = isFavorite;
    return m;
}

void InkHUD::MapApplet::drawLabeledMarker(meshtastic_NodeInfoLite *node)
{
    if (!node || !nodeDB->hasValidPosition(node)) return;
    Marker m = calculateMarker(node->position.latitude_i * 1e-7f,
                               node->position.longitude_i * 1e-7f,
                               node->has_hops_away,
                               node->hops_away,
                               node->is_favorite);

    const float fx = (float)X(0.5) + (m.eastMeters * metersToPx);
    const float fy = (float)Y(0.5) - (m.northMeters * metersToPx);

    /* Bounds-check in float BEFORE narrowing to int16_t so distant outliers never wrap onto screen */
    if (fx < 2.0f || fx > (float)(width() - 3) || fy < 2.0f || fy > (float)(height() - 3)) {
        return;
    }

    int16_t markerX = (int16_t)lroundf(fx);
    int16_t markerY = (int16_t)lroundf(fy);

    constexpr uint16_t paddingH = 2;
    constexpr uint16_t paddingW = 4;
    uint16_t paddingInnerW = 2;
    constexpr uint16_t markerSizeMax = 10;
    constexpr uint16_t markerSizeMin = 5;

    bool tooManyHops = node->hops_away > config.lora.hop_limit;
    bool isOurNode = node->num == nodeDB->getNodeNum();
    bool unknownHops = !node->has_hops_away && !isOurNode;

    std::string shortName = parseShortName(node);

    uint8_t markerSize;
    if (tooManyHops)
        markerSize = getTextWidth("!");
    else if (unknownHops)
        markerSize = markerSizeMin;
    else if (config.lora.hop_limit == 0u)
        markerSize = markerSizeMax;
    else
        markerSize = (uint8_t)(markerSizeMax - ((uint32_t)node->hops_away * (markerSizeMax - markerSizeMin)) / config.lora.hop_limit);

    uint16_t textW = getTextWidth(shortName);
    if (textW == 0) paddingInnerW = 0;
    uint16_t textH = fontSmall.lineHeight();
    uint16_t labelH = paddingH + std::max<int16_t>((int16_t)textH, (int16_t)markerSize) + paddingH;
    int16_t labelY = markerY - (labelH / 2);
    int16_t textY = markerY;
    uint16_t labelW = paddingW + markerSize + paddingInnerW + textW + paddingW;

    int16_t labelX, textX;
    if (markerX < width() / 2) {
        labelX = markerX - (markerSize / 2) - paddingW;
        textX = labelX + paddingW + markerSize + paddingInnerW;
    } else {
        labelX = markerX - (markerSize / 2) - paddingInnerW - textW - paddingW;
        textX = labelX + paddingW;
    }

    /* Keep label clear of bottom-left scale bar and top edges */
    if (labelY < 2) {
        labelY = 2;
        textY = labelY + (labelH / 2);
    }
    constexpr int16_t safeZoneHeight = 20;
    constexpr int16_t safeZoneWidth = 76;
    if ((labelY + (int16_t)labelH > (int16_t)height() - safeZoneHeight) && (labelX < safeZoneWidth)) {
        labelY = height() - safeZoneHeight - labelH - 2;
        textY = labelY + (labelH / 2);
    }
    if (labelX < 1) labelX = 1;
    if (labelX + (int16_t)labelW > (int16_t)width() - 1) labelX = (int16_t)width() - 1 - (int16_t)labelW;

    fillRect(labelX, labelY, labelW, labelH, WHITE);
    drawRect(labelX, labelY, labelW, labelH, BLACK);
    setFont(fontSmall);
    setTextColor(BLACK);
    printAt(textX, textY, shortName, LEFT, MIDDLE);

    if (isOurNode)
        hatchRegion(labelX, labelY, labelW, labelH, 2, WHITE);

    if (tooManyHops)
        printAt(markerX, markerY, "!", CENTER, MIDDLE);
    else
        drawCross(markerX, markerY, markerSize);
}

bool InkHUD::MapApplet::enoughMarkers()
{
    size_t count = 0;
    for (size_t i = 0; i < nodeDB->getNumMeshNodes(); i++) {
        meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
        if (nodeDB->hasValidPosition(node) && shouldDrawNode(node))
            count++;
        if (count == 2)
            return true;
    }
    return false;
}

void InkHUD::MapApplet::calculateAllMarkers()
{
    markerCount = 0;
    for (uint32_t i = 0; i < nodeDB->getNumMeshNodes() && markerCount < kMaxMapMarkers; i++) {
        meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
        if (!nodeDB->hasValidPosition(node)) continue;
        if (!shouldDrawNode(node)) continue;
        if (node->num == nodeDB->getNodeNum()) continue;

        markers_[markerCount++] =
            calculateMarker(node->position.latitude_i * 1e-7f,
                            node->position.longitude_i * 1e-7f,
                            node->has_hops_away,
                            node->hops_away,
                            node->is_favorite);
    }
}

void InkHUD::MapApplet::calculateMapScale()
{
    if (width() == 0 || height() == 0) {
        metersToPx = 0.0f;
        return;
    }
    if (widthMeters == 0u) widthMeters = (uint32_t)kMinMapWidthMeters;
    if (heightMeters == 0u) heightMeters = (uint32_t)kMinMapHeightMeters;

    float mapAspectRatio = (float)widthMeters / (float)heightMeters;
    float appletAspectRatio = (float)width() / (float)height();

    if (mapAspectRatio > appletAspectRatio)
        metersToPx = (float)width() / (float)widthMeters;
    else
        metersToPx = (float)height() / (float)heightMeters;
}

void InkHUD::MapApplet::drawCross(int16_t x, int16_t y, uint8_t size)
{
    int16_t x0 = x - (size / 2);
    int16_t y0 = y - (size / 2);
    int16_t x1 = x0 + size - 1;
    int16_t y1 = y0 + size - 1;
    drawLine(x0, y0, x1, y1, BLACK);
    drawLine(x0, y1, x1, y0, BLACK);
}

#endif
