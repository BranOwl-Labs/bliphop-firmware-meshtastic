/**
 * PictoMesh Compact Vector Basemap Format (PMBM v1)
 *
 * Pure C99, zero malloc, <= 4,096 B max so it fits safely inside nRF52840
 * InternalFS (~28 KiB total) and static SRAM without starving NodeDB.
 *
 * Binary layout (all multi-byte integers big-endian):
 *   Header (20 bytes):
 *     [0..3]   Magic "PMBM" (0x50 0x4D 0x42 0x4D)
 *     [4]      Version = 1
 *     [5]      Flags (reserved = 0)
 *     [6..9]   center_lat_e7 (int32, Meshtastic latitude_i = deg * 1e7)
 *     [10..13] center_lng_e7 (int32, Meshtastic longitude_i = deg * 1e7)
 *     [14..15] radius_m (uint16, coverage radius in meters, 100..65000)
 *     [16..17] vertex_scale_m (uint16, meters per int16 unit, >= 1)
 *     [18..19] feature_count (uint16)
 *   Feature records (repeated feature_count times):
 *     [0]      kind (PM_BM_*)
 *     [1]      point_count (1..250; >= 2 for lines/polys)
 *     [2..]    point_count * 4 bytes of (int16 east_units, int16 north_units)
 *              relative to (center_lat_e7, center_lng_e7) in tangent-plane meters.
 */
#ifndef PM_BASEMAP_H
#define PM_BASEMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_BASEMAP_MAGIC_0       0x50u /* 'P' */
#define PM_BASEMAP_MAGIC_1       0x4Du /* 'M' */
#define PM_BASEMAP_MAGIC_2       0x42u /* 'B' */
#define PM_BASEMAP_MAGIC_3       0x4Du /* 'M' */
#define PM_BASEMAP_VERSION       1u
#define PM_BASEMAP_HEADER_BYTES  20u
#define PM_BASEMAP_MAX_BYTES     4096u

/* Header flags (byte 5):
 *  bit 0 (0x01): DELTA8 encoding — first vertex is int16,int16 (4 B), subsequent
 *                vertices are int8 dx,dy (2 B) with dx == -128 escape -> int16,int16 (5 B).
 *                Doubles vertex density inside the 4 KiB budget (~1,800 vertices).
 */
#define PM_BM_FLAG_DELTA8        0x01u

#define PM_BM_WATER_LINE         1u
#define PM_BM_WATER_POLY         2u
#define PM_BM_ROAD_MAJOR         3u
#define PM_BM_BORDER             4u
#define PM_BM_LANDMARK           5u

typedef struct {
    uint8_t  version;
    uint8_t  flags;
    int32_t  center_lat_e7;
    int32_t  center_lng_e7;
    uint16_t radius_m;
    uint16_t vertex_scale_m;
    uint16_t feature_count;
} pm_basemap_header_t;

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
    uint16_t       remaining_features;
    uint16_t       vertex_scale_m;
    uint8_t        flags;
} pm_basemap_cursor_t;

typedef struct {
    uint8_t        kind;
    uint8_t        point_count;
    bool           is_delta8;
    const uint8_t *points_be; /* abs4: point_count * 4 B; delta8: variable stream */
    size_t         data_bytes;
} pm_basemap_feature_t;

typedef struct {
    const pm_basemap_feature_t *feat;
    uint16_t                    vertex_scale_m;
    uint8_t                     index;
    size_t                      byte_pos;
    int32_t                     cur_eu;
    int32_t                     cur_nu;
} pm_basemap_pt_iter_t;

/** IEEE 802.3 CRC-32 matching java.util.zip.CRC32 bit-for-bit. */
uint32_t pm_basemap_crc32(const uint8_t *data, size_t len);

/**
 * Strictly validates header magic, version, bounds, and every feature record
 * (both legacy abs4 and delta8 streams) so rendering can never read out of bounds.
 */
bool pm_basemap_validate(const uint8_t *buf, size_t len, pm_basemap_header_t *hdr_out);

/** Initializes a zero-malloc cursor over a previously validated PMBM buffer. */
bool pm_basemap_cursor_init(pm_basemap_cursor_t *cur, const uint8_t *buf, size_t len, pm_basemap_header_t *hdr_out);

/** Advances to the next polyline/landmark feature; returns false at EOF. */
bool pm_basemap_next_feature(pm_basemap_cursor_t *cur, pm_basemap_feature_t *feat_out);

/** Initializes sequential point iterator for a feature (supports both abs4 and delta8). */
void pm_basemap_pt_iter_init(pm_basemap_pt_iter_t *it, const pm_basemap_feature_t *feat, uint16_t vertex_scale_m);

/** Advances point iterator to next vertex in tangent-plane meters; returns false at end. */
bool pm_basemap_pt_iter_next(pm_basemap_pt_iter_t *it, float *east_m_out, float *north_m_out);

/** Legacy random-access helper (abs4 features only). */
void pm_basemap_read_point_m(
    const pm_basemap_feature_t *feat,
    uint8_t idx,
    uint16_t vertex_scale_m,
    float *east_m_out,
    float *north_m_out
);

#ifdef __cplusplus
}
#endif

#endif /* PM_BASEMAP_H */
