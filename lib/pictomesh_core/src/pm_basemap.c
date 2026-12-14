/**
 * PictoMesh Compact Vector Basemap (PMBM v1) — Parser, Validator & CRC32
 * Supports both legacy abs4 (4 B/vertex) and DELTA8 (2 B/vertex with -128 escape).
 */
#include "pm_basemap.h"

static uint16_t bm_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static int16_t bm_i16(const uint8_t *p) {
    return (int16_t)bm_u16(p);
}

static int32_t bm_i32(const uint8_t *p) {
    uint32_t u = ((uint32_t)p[0] << 24) |
                 ((uint32_t)p[1] << 16) |
                 ((uint32_t)p[2] << 8)  |
                 ((uint32_t)p[3]);
    return (int32_t)u;
}

uint32_t pm_basemap_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    if (!data) return 0u;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static bool parse_header_only(const uint8_t *buf, size_t len, pm_basemap_header_t *h) {
    if (!buf || len < PM_BASEMAP_HEADER_BYTES || len > PM_BASEMAP_MAX_BYTES) return false;
    if (buf[0] != PM_BASEMAP_MAGIC_0 || buf[1] != PM_BASEMAP_MAGIC_1 ||
        buf[2] != PM_BASEMAP_MAGIC_2 || buf[3] != PM_BASEMAP_MAGIC_3) {
        return false;
    }
    if (buf[4] != PM_BASEMAP_VERSION) return false;

    h->version        = buf[4];
    h->flags          = buf[5];
    h->center_lat_e7  = bm_i32(buf + 6);
    h->center_lng_e7  = bm_i32(buf + 10);
    h->radius_m       = bm_u16(buf + 14);
    h->vertex_scale_m = bm_u16(buf + 16);
    h->feature_count  = bm_u16(buf + 18);

    if (h->center_lat_e7 < -900000000 || h->center_lat_e7 > 900000000) return false;
    if (h->center_lng_e7 < -1800000000 || h->center_lng_e7 > 1800000000) return false;
    if (h->radius_m < 100u || h->vertex_scale_m == 0u) return false;
    return true;
}

/** Walks a single feature's point payload to compute exact byte size and validate bounds. */
static bool measure_feature_payload(
    const uint8_t *buf,
    size_t len,
    size_t pos,
    uint8_t pt_count,
    bool is_delta8,
    size_t *bytes_out
) {
    if (!is_delta8) {
        size_t need = (size_t)pt_count * 4u;
        if (pos + need > len) return false;
        if (bytes_out) *bytes_out = need;
        return true;
    }
    /* DELTA8: first vertex is 4 B (int16, int16); remaining vertices are 2 B (int8, int8)
     * or 5 B (0x80 escape + int16, int16). */
    size_t p = pos;
    if (p + 4u > len) return false;
    p += 4u;
    for (uint8_t i = 1u; i < pt_count; i++) {
        if (p >= len) return false;
        if (buf[p] == 0x80u) {
            if (p + 5u > len) return false;
            p += 5u;
        } else {
            if (p + 2u > len) return false;
            p += 2u;
        }
    }
    if (bytes_out) *bytes_out = p - pos;
    return true;
}

bool pm_basemap_validate(const uint8_t *buf, size_t len, pm_basemap_header_t *hdr_out) {
    pm_basemap_header_t h;
    if (!parse_header_only(buf, len, &h)) return false;

    const bool is_delta8 = (h.flags & PM_BM_FLAG_DELTA8) != 0u;
    size_t pos = PM_BASEMAP_HEADER_BYTES;
    for (uint16_t i = 0; i < h.feature_count; i++) {
        if (pos + 2u > len) return false;
        uint8_t kind = buf[pos];
        uint8_t pt_count = buf[pos + 1u];
        pos += 2u;

        if (kind < PM_BM_WATER_LINE || kind > PM_BM_LANDMARK) return false;
        if (kind == PM_BM_LANDMARK) {
            if (pt_count != 1u) return false;
        } else {
            if (pt_count < 2u || pt_count > 250u) return false;
        }
        size_t pts_bytes = 0;
        if (!measure_feature_payload(buf, len, pos, pt_count, is_delta8, &pts_bytes)) return false;
        pos += pts_bytes;
    }

    if (hdr_out) *hdr_out = h;
    return true;
}

bool pm_basemap_cursor_init(pm_basemap_cursor_t *cur, const uint8_t *buf, size_t len, pm_basemap_header_t *hdr_out) {
    if (!cur) return false;
    pm_basemap_header_t h;
    if (!parse_header_only(buf, len, &h)) return false;
    cur->buf = buf;
    cur->len = len;
    cur->pos = PM_BASEMAP_HEADER_BYTES;
    cur->remaining_features = h.feature_count;
    cur->vertex_scale_m = h.vertex_scale_m;
    cur->flags = h.flags;
    if (hdr_out) *hdr_out = h;
    return true;
}

bool pm_basemap_next_feature(pm_basemap_cursor_t *cur, pm_basemap_feature_t *feat_out) {
    if (!cur || !feat_out || cur->remaining_features == 0u) return false;
    if (cur->pos + 2u > cur->len) {
        cur->remaining_features = 0u;
        return false;
    }
    uint8_t kind = cur->buf[cur->pos];
    uint8_t pt_count = cur->buf[cur->pos + 1u];
    const bool is_delta8 = (cur->flags & PM_BM_FLAG_DELTA8) != 0u;
    size_t pts_bytes = 0;
    if (!measure_feature_payload(cur->buf, cur->len, cur->pos + 2u, pt_count, is_delta8, &pts_bytes)) {
        cur->remaining_features = 0u;
        return false;
    }
    feat_out->kind = kind;
    feat_out->point_count = pt_count;
    feat_out->is_delta8 = is_delta8;
    feat_out->points_be = cur->buf + cur->pos + 2u;
    feat_out->data_bytes = pts_bytes;
    cur->pos += 2u + pts_bytes;
    cur->remaining_features--;
    return true;
}

void pm_basemap_pt_iter_init(pm_basemap_pt_iter_t *it, const pm_basemap_feature_t *feat, uint16_t vertex_scale_m) {
    if (!it) return;
    it->feat = feat;
    it->vertex_scale_m = vertex_scale_m;
    it->index = 0u;
    it->byte_pos = 0u;
    it->cur_eu = 0;
    it->cur_nu = 0;
}

bool pm_basemap_pt_iter_next(pm_basemap_pt_iter_t *it, float *east_m_out, float *north_m_out) {
    if (!it || !it->feat || it->index >= it->feat->point_count) return false;
    const uint8_t *p = it->feat->points_be;
    const size_t lim = it->feat->data_bytes;

    if (!it->feat->is_delta8 || it->index == 0u) {
        if (it->byte_pos + 4u > lim) return false;
        it->cur_eu = (int32_t)bm_i16(p + it->byte_pos);
        it->cur_nu = (int32_t)bm_i16(p + it->byte_pos + 2u);
        it->byte_pos += 4u;
    } else {
        if (it->byte_pos >= lim) return false;
        if (p[it->byte_pos] == 0x80u) {
            if (it->byte_pos + 5u > lim) return false;
            it->cur_eu = (int32_t)bm_i16(p + it->byte_pos + 1u);
            it->cur_nu = (int32_t)bm_i16(p + it->byte_pos + 3u);
            it->byte_pos += 5u;
        } else {
            if (it->byte_pos + 2u > lim) return false;
            it->cur_eu += (int32_t)(int8_t)p[it->byte_pos];
            it->cur_nu += (int32_t)(int8_t)p[it->byte_pos + 1u];
            it->byte_pos += 2u;
        }
    }

    it->index++;
    if (east_m_out) *east_m_out = (float)(it->cur_eu * (int32_t)it->vertex_scale_m);
    if (north_m_out) *north_m_out = (float)(it->cur_nu * (int32_t)it->vertex_scale_m);
    return true;
}

void pm_basemap_read_point_m(
    const pm_basemap_feature_t *feat,
    uint8_t idx,
    uint16_t vertex_scale_m,
    float *east_m_out,
    float *north_m_out
) {
    if (!feat || idx >= feat->point_count || feat->is_delta8) {
        if (east_m_out) *east_m_out = 0.0f;
        if (north_m_out) *north_m_out = 0.0f;
        return;
    }
    const uint8_t *p = feat->points_be + ((size_t)idx * 4u);
    int32_t eu = (int32_t)bm_i16(p);
    int32_t nu = (int32_t)bm_i16(p + 2u);
    if (east_m_out) *east_m_out = (float)(eu * (int32_t)vertex_scale_m);
    if (north_m_out) *north_m_out = (float)(nu * (int32_t)vertex_scale_m);
}
