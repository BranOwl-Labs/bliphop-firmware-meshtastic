/**
 * Minimal Zero-Malloc Raw DEFLATE (RFC 1951) Inflater for PictoMesh
 *
 * Designed specifically for PictoMesh's MAX_INFLATED_BODY_BYTES = 2048 ceiling:
 * - Zero dynamic allocation (uses caller-provided output buffer directly as
 *   sliding window — no 32 KB dictionary needed!)
 * - Hard output cap blocks zip bombs (C-2)
 * - Small stack footprint (~1.6 KB total stack frames, safe for nRF52840 FreeRTOS)
 */
#ifndef PM_INFLATE_H
#define PM_INFLATE_H

#include "pm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Decompresses raw DEFLATE (RFC 1951, no zlib/gzip header) bytes from [src, src+src_len)
 * into [dst, dst+dst_cap).
 *
 * On success, writes exact inflated length to *out_len and returns PM_OK.
 * Returns PM_ERR_DEFLATE_CAP if output would exceed dst_cap.
 * Returns PM_ERR_DEFLATE on malformed or truncated bitstream.
 */
pm_status_t pm_inflate_raw(
    const uint8_t *src,
    size_t src_len,
    uint8_t *dst,
    size_t dst_cap,
    size_t *out_len
);

#ifdef __cplusplus
}
#endif

#endif /* PM_INFLATE_H */
