/**
 * PictoMesh v1 1-Bit E-Ink Canvas Renderer (122x122 Offscreen Framebuffer)
 *
 * Pure C99, zero malloc, zero floating point in inner pixel loops.
 * Renders:
 *  - Background themes (Plain White, Blue Grid, Dark Slate, Warm Paper, GB Green, Dot Grid, Custom)
 *  - Vector strokes (thick capsules, quadratic Bezier smoothing, eraser, Sketch/Crayon brush styles)
 *  - 24 built-in 24x24 stamps + fallback with inverse-affine scale & rotation
 *  - UTF-8 text (scaled 5x7 crisp bitmap font at 1x/2x/3x, optional rotation, contrast halo)
 *  - Mini-JBIG (codec = 2) rasters with full 2D transform + RASTER_REF + placeholders for codec 0/1
 *  - Exact (seq, tlv_index) Z-order and Frame 0 isolation for multi-frame flipbooks
 */
#ifndef PM_RENDER_H
#define PM_RENDER_H

#include "pm_types.h"
#include "pm_reasm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /** 122 rows x 16 bytes/row (1,952 B), MSB-first: bit (0x80 >> (x & 7)) == 1 means DARK INK. */
    uint8_t  fb[PM_CANVAS_FB_BYTES];
    uint16_t view_w;     /* Rendered viewport width <= 122 (aspect-preserving) */
    uint16_t view_h;     /* Rendered viewport height <= 122 */
    uint16_t view_x0;    /* Centered X offset inside 122x122 box */
    uint16_t view_y0;    /* Centered Y offset inside 122x122 box */
    bool     has_unsupported_photo;
    bool     has_raster_too_large;
    bool     has_remix_placeholder;
} pm_canvas_t;

/**
 * Renders the specified [slot_index] from [reasm] (defaulting to frame_index = 0)
 * into [canvas->fb], using [scratch] transiently for Mini-JBIG decoding.
 */
pm_status_t pm_render_slot(
    const pm_reasm_t *reasm,
    int8_t slot_index,
    uint8_t target_frame,
    pm_scratch_t *scratch,
    pm_canvas_t *canvas
);

/** Returns true if pixel (x, y) inside the 122x122 canvas framebuffer is DARK INK. */
static inline bool pm_canvas_get_pixel(const pm_canvas_t *canvas, uint16_t x, uint16_t y) {
    if (!canvas || x >= PM_CANVAS_W || y >= PM_CANVAS_H) return false;
    return (canvas->fb[y * PM_CANVAS_ROW_BYTES + (x >> 3)] & (uint8_t)(0x80u >> (x & 7u))) != 0;
}

#ifdef __cplusplus
}
#endif

#endif /* PM_RENDER_H */
