/**
 * PictoMesh v1 1-Bit E-Ink Canvas Renderer (122x122 Offscreen Framebuffer)
 *
 * Pure C99, zero malloc, fixed-point integer math in all inner pixel loops.
 */
#include "pm_render.h"
#include "pm_jbig.h"
#include "pm_wire.h"
#include "pm_stamps_24x24.h"
#include "pm_font5x7.h"
#include "pm_sin_lut.h"
#include <string.h>

/* --- Framebuffer Pixel Helpers (1 = DARK INK, 0 = WHITE PAPER) --- */

static inline void fb_set_px(pm_canvas_t *c, int x, int y, bool ink) {
    if (x < (int)c->view_x0 || y < (int)c->view_y0 ||
        x >= (int)(c->view_x0 + c->view_w) || y >= (int)(c->view_y0 + c->view_h)) {
        return;
    }
    uint8_t *byte = &c->fb[(uint32_t)y * PM_CANVAS_ROW_BYTES + ((uint32_t)x >> 3)];
    uint8_t mask = (uint8_t)(0x80u >> (x & 7));
    if (ink) {
        *byte |= mask;
    } else {
        *byte &= (uint8_t)(~mask);
    }
}

/* Deterministic background pixel for (local_x, local_y) inside viewport so eraser restores bg cleanly */
static bool bg_pixel_is_ink(const pm_canvas_meta_t *meta, int lx, int ly) {
    switch (meta->bg_style) {
        case PM_BG_DARK_SLATE:
            return true;
        case PM_BG_CUSTOM:
            return meta->has_bg_color && (pm_rgb565_luma(meta->bg_color565) < 128u);
        case PM_BG_PICTOCHAT_BLUE_GRID: {
            /* Subtle airy dotted grid every 8 px so E-Ink drawings & text stay crisp */
            bool on_v = (lx > 0 && (lx % 8) == 0 && (ly & 3) == 0);
            bool on_h = (ly > 0 && (ly % 8) == 0 && (lx & 3) == 0);
            return on_v || on_h;
        }
        case PM_BG_WARM_PAPER: {
            /* Horizontal notebook lines every 10 px, dotted */
            return (ly > 0 && (ly % 10) == 0 && (lx & 3) == 0);
        }
        case PM_BG_GAMEBOY_GREEN: {
            /* Very light corner-dot grid every 8 px */
            return (lx > 0 && ly > 0 && (lx % 8) == 0 && (ly % 8) == 0);
        }
        case PM_BG_DOT_GRID: {
            return (lx > 0 && ly > 0 && (lx % 8) == 0 && (ly % 8) == 0);
        }
        case PM_BG_PLAIN_WHITE:
        default:
            return false;
    }
}

static bool bg_is_dark(const pm_canvas_meta_t *meta) {
    if (meta->bg_style == PM_BG_DARK_SLATE) return true;
    if (meta->bg_style == PM_BG_CUSTOM && meta->has_bg_color) {
        return pm_rgb565_luma(meta->bg_color565) < 128u;
    }
    return false;
}

/* Choose ink polarity (true = dark, false = white) for an RGB565 foreground color */
static bool fg_color_to_ink(uint16_t color565, bool dark_bg) {
    uint8_t luma = pm_rgb565_luma(color565);
    if (dark_bg) {
        /* On dark background, bright/medium colors draw as white ink; pure black stays dark */
        return (luma < 40u);
    } else {
        /* On light background, any colored/dark ink draws dark; pure white erases/draws white */
        return (luma < 235u);
    }
}

static inline void draw_pixel_or_erase(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    int x,
    int y,
    bool ink,
    bool is_eraser,
    uint8_t brush_style
) {
    if (is_eraser) {
        int lx = x - (int)c->view_x0;
        int ly = y - (int)c->view_y0;
        fb_set_px(c, x, y, bg_pixel_is_ink(meta, lx, ly));
        return;
    }
    if (brush_style == 2u) {
        /* Crayon: 50% textured grain */
        if (((x ^ y) & 1) != 0 && ((x + y * 3) & 3) == 0) {
            return;
        }
    }
    fb_set_px(c, x, y, ink);
}

static void draw_disc(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    int cx,
    int cy,
    int radius,
    bool ink,
    bool is_eraser,
    uint8_t brush_style
) {
    if (radius <= 0) {
        draw_pixel_or_erase(c, meta, cx, cy, ink, is_eraser, brush_style);
        return;
    }
    int r2 = radius * radius;
    for (int dy = -radius; dy <= radius; dy++) {
        for (int dx = -radius; dx <= radius; dx++) {
            if (dx * dx + dy * dy <= r2) {
                draw_pixel_or_erase(c, meta, cx + dx, cy + dy, ink, is_eraser, brush_style);
            }
        }
    }
}

static void draw_thick_line(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    int x0, int y0,
    int x1, int y1,
    int radius,
    bool ink,
    bool is_eraser,
    uint8_t brush_style
) {
    int dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    for (;;) {
        draw_disc(c, meta, x0, y0, radius, ink, is_eraser, brush_style);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

static inline int map_x(const pm_canvas_t *c, const pm_canvas_meta_t *m, int lx) {
    return (int)c->view_x0 + (lx * (int)c->view_w) / (int)(m->width ? m->width : 256);
}

static inline int map_y(const pm_canvas_t *c, const pm_canvas_meta_t *m, int ly) {
    return (int)c->view_y0 + (ly * (int)c->view_h) / (int)(m->height ? m->height : 256);
}

/* Quadratic Bezier subdivision (4 segments per control triple) */
static void draw_quad_bezier(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    int x0, int y0,
    int cx, int cy,
    int x1, int y1,
    int radius,
    bool ink,
    bool is_eraser,
    uint8_t brush_style
) {
    const int steps = 4;
    int prev_x = x0;
    int prev_y = y0;
    for (int i = 1; i <= steps; i++) {
        int u = steps - i;
        int nx = (u * u * x0 + 2 * u * i * cx + i * i * x1 + (steps * steps / 2)) / (steps * steps);
        int ny = (u * u * y0 + 2 * u * i * cy + i * i * y1 + (steps * steps / 2)) / (steps * steps);
        draw_thick_line(c, meta, prev_x, prev_y, nx, ny, radius, ink, is_eraser, brush_style);
        prev_x = nx;
        prev_y = ny;
    }
}

static void render_stroke(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const pm_stored_tlv_t *rec,
    const uint8_t *data,
    bool dark_bg
) {
    uint8_t xs[PM_MAX_STROKE_POINTS];
    uint8_t ys[PM_MAX_STROKE_POINTS];
    pm_stroke_header_t hdr;
    if (pm_decode_stroke(rec->opcode, data, rec->data_len, &hdr, xs, ys, PM_MAX_STROKE_POINTS) != PM_OK) {
        return;
    }

    uint16_t color = hdr.has_color ? hdr.color565 : rec->active_color565;
    bool ink = fg_color_to_ink(color, dark_bg);
    uint8_t style = hdr.is_eraser ? 0u : rec->active_brush_style;

    /* Scale brush diameter (1..16 logical px) to 122px canvas radius */
    int px_diam = ((int)hdr.brush_size * (int)c->view_w + (int)meta->width / 2) / (int)meta->width;
    int radius = (px_diam <= 1) ? 0 : (px_diam / 2);

    if (hdr.point_count == 1) {
        draw_disc(c, meta, map_x(c, meta, xs[0]), map_y(c, meta, ys[0]), radius, ink, hdr.is_eraser, style);
        return;
    }

    if (hdr.smooth && hdr.point_count >= 3) {
        int p0x = map_x(c, meta, xs[0]);
        int p0y = map_y(c, meta, ys[0]);
        int p1x = map_x(c, meta, xs[1]);
        int p1y = map_y(c, meta, ys[1]);
        int mid_x = (p0x + p1x) / 2;
        int mid_y = (p0y + p1y) / 2;
        draw_thick_line(c, meta, p0x, p0y, mid_x, mid_y, radius, ink, hdr.is_eraser, style);

        int prev_mx = mid_x;
        int prev_my = mid_y;
        for (uint16_t i = 1; i + 1 < hdr.point_count; i++) {
            int cx = map_x(c, meta, xs[i]);
            int cy = map_y(c, meta, ys[i]);
            int nx = map_x(c, meta, xs[i + 1]);
            int ny = map_y(c, meta, ys[i + 1]);
            int next_mx = (cx + nx) / 2;
            int next_my = (cy + ny) / 2;
            draw_quad_bezier(c, meta, prev_mx, prev_my, cx, cy, next_mx, next_my, radius, ink, hdr.is_eraser, style);
            prev_mx = next_mx;
            prev_my = next_my;
        }
        int last_x = map_x(c, meta, xs[hdr.point_count - 1]);
        int last_y = map_y(c, meta, ys[hdr.point_count - 1]);
        draw_thick_line(c, meta, prev_mx, prev_my, last_x, last_y, radius, ink, hdr.is_eraser, style);
    } else {
        for (uint16_t i = 0; i + 1 < hdr.point_count; i++) {
            int x0 = map_x(c, meta, xs[i]);
            int y0 = map_y(c, meta, ys[i]);
            int x1 = map_x(c, meta, xs[i + 1]);
            int y1 = map_y(c, meta, ys[i + 1]);
            draw_thick_line(c, meta, x0, y0, x1, y1, radius, ink, hdr.is_eraser, style);
            if (style == 1u) {
                /* Sketch: subtle secondary pass offset by (1, 1) */
                draw_thick_line(c, meta, x0 + 1, y0, x1 + 1, y1 + 1, 0, ink, false, 0u);
            }
        }
    }
}

/* --- Crisp 5x7 Bitmap Text Renderer (Upright + Rotated + Optional Halo) --- */

static void draw_glyph_5x7(
    pm_canvas_t *c,
    int x0, int y0,
    char ch,
    int scale,
    bool ink,
    bool halo,
    bool has_rot,
    int origin_x, int origin_y,
    int32_t cos_q14, int32_t sin_q14
) {
    uint8_t uc = (uint8_t)ch;
    if (uc < 0x20u || uc > 0x7Eu) {
        uc = '?';
    }
    const uint8_t *cols = pm_font5x7[uc - 0x20u];

    for (int pass = (halo ? 0 : 1); pass <= 1; pass++) {
        bool draw_ink = (pass == 0) ? (!ink) : ink;
        for (int col = 0; col < 5; col++) {
            uint8_t bits = cols[col];
            if (bits == 0) continue;
            for (int row = 0; row < 7; row++) {
                if ((bits & (1u << row)) == 0) continue;
                for (int sy = 0; sy < scale; sy++) {
                    for (int sx = 0; sx < scale; sx++) {
                        int lx = x0 + col * scale + sx;
                        int ly = y0 + row * scale + sy;
                        int px, py;
                        if (has_rot) {
                            int dx = lx - origin_x;
                            int dy = ly - origin_y;
                            px = origin_x + (int)((dx * cos_q14 - dy * sin_q14 + 8192) >> 14);
                            py = origin_y + (int)((dx * sin_q14 + dy * cos_q14 + 8192) >> 14);
                        } else {
                            px = lx;
                            py = ly;
                        }
                        if (pass == 0) {
                            fb_set_px(c, px - 1, py, draw_ink);
                            fb_set_px(c, px + 1, py, draw_ink);
                            fb_set_px(c, px, py - 1, draw_ink);
                            fb_set_px(c, px, py + 1, draw_ink);
                        } else {
                            fb_set_px(c, px, py, draw_ink);
                        }
                    }
                }
            }
        }
    }
}

static void render_text(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const pm_stored_tlv_t *rec,
    const uint8_t *data,
    bool dark_bg,
    bool over_raster
) {
    pm_text_t txt;
    if (pm_decode_text(data, rec->data_len, &txt) != PM_OK || txt.text_len == 0) {
        return;
    }

    uint16_t color = txt.has_color ? txt.color565 : rec->active_color565;
    bool ink = fg_color_to_ink(color, dark_bg);
    bool has_grid = (meta->bg_style == PM_BG_PICTOCHAT_BLUE_GRID || meta->bg_style == PM_BG_WARM_PAPER);
    bool halo = (txt.font_style == 3u) || over_raster || has_grid; /* Meme outline or readable over raster/grid */
    if (over_raster && !dark_bg && pm_rgb565_luma(color) >= 200u) {
        ink = false; /* White text with dark halo over photo */
    }

    /* Logical size = 8 + fontSize * 2 (8..38 logical px) -> screen height ~4..18 px */
    int logical_px = 8 + (int)txt.font_size * 2;
    int screen_px = (logical_px * (int)c->view_w) / (int)(meta->width ? meta->width : 256);
    int scale = (screen_px >= 16) ? 3 : ((screen_px >= 10) ? 2 : 1);

    int anchor_x = map_x(c, meta, txt.x);
    /* Android drawText uses baseline at y -> top of 5x7 glyph is approx y - 6*scale */
    int anchor_y = map_y(c, meta, txt.y) - 6 * scale;

    bool has_rot = txt.has_rotation && txt.rot256 != 0;
    int32_t cos_q14 = has_rot ? pm_cos_q14(txt.rot256) : 16384;
    int32_t sin_q14 = has_rot ? pm_sin_q14[txt.rot256] : 0;

    int cur_x = anchor_x;
    int cur_y = anchor_y;
    int adv_x = 6 * scale;
    int adv_y = 9 * scale;

    for (uint16_t i = 0; i < txt.text_len; i++) {
        char ch = txt.text[i];
        if (ch == '\n') {
            cur_x = anchor_x;
            cur_y += adv_y;
            continue;
        }
        /* Skip UTF-8 continuation bytes so multi-byte emoji don't spam multiple '?' */
        if (((uint8_t)ch & 0xC0u) == 0x80u) {
            continue;
        }
        draw_glyph_5x7(
            c, cur_x, cur_y, ch, scale, ink, halo,
            has_rot, anchor_x, anchor_y + 6 * scale, cos_q14, sin_q14
        );
        cur_x += adv_x;
    }
}

/* --- Inverse-Affine Stamp Renderer (24x24 Flash Bitmaps) --- */

static void render_stamp(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const pm_stored_tlv_t *rec,
    const uint8_t *data,
    bool dark_bg,
    bool over_raster
) {
    pm_stamp_t st;
    if (pm_decode_stamp(data, rec->data_len, &st) != PM_OK) return;

    uint16_t sprite_idx = (st.stamp_id < PM_STAMP_COUNT) ? st.stamp_id : PM_STAMP_FALLBACK_IDX;
    const uint8_t *sprite = pm_stamps_24x24[sprite_idx];

    /* Android base radius = 20 logical units * scale -> diameter = 40 logical units */
    int cx = map_x(c, meta, st.x);
    int cy = map_y(c, meta, st.y);
    int32_t half_size = ((int32_t)20 * (int32_t)st.scale_fp8 * (int32_t)c->view_w) /
                        ((int32_t)256 * (int32_t)(meta->width ? meta->width : 256));
    if (half_size < 4) half_size = 4;
    if (half_size > 60) half_size = 60;

    bool ink = st.has_tint ? fg_color_to_ink(st.tint565, dark_bg) : (!dark_bg);
    uint8_t rot = st.has_rotation ? st.rot256 : 0u;
    /* Inverse rotation (-rot) maps dst -> src */
    int32_t cos_q14 = pm_cos_q14((uint8_t)(0u - rot));
    int32_t sin_q14 = pm_sin_q14[(uint8_t)(0u - rot)];

    /* Bounding radius covers diagonal sqrt(2) * half_size (~1.42) */
    int bound = (rot == 0u) ? (int)half_size : (int)((half_size * 363) >> 8);
    int32_t inv_scale_q12 = ((int32_t)PM_STAMP_W << 12) / (2 * half_size);

    /* Two passes when over_raster: pass 0 draws 1px contrast halo, pass 1 draws solid stamp ink */
    for (int pass = (over_raster ? 0 : 1); pass <= 1; pass++) {
        for (int dy = -bound; dy <= bound; dy++) {
            int py = cy + dy;
            if (py < (int)c->view_y0 || py >= (int)(c->view_y0 + c->view_h)) continue;
            for (int dx = -bound; dx <= bound; dx++) {
                int px = cx + dx;
                if (px < (int)c->view_x0 || px >= (int)(c->view_x0 + c->view_w)) continue;

                int32_t rx = (dx * cos_q14 - dy * sin_q14) >> 14;
                int32_t ry = (dx * sin_q14 + dy * cos_q14) >> 14;

                int sx = (int)(((rx * inv_scale_q12) >> 12) + (int)(PM_STAMP_W / 2u));
                int sy = (int)(((ry * inv_scale_q12) >> 12) + (int)(PM_STAMP_H / 2u));
                if (sx < 0 || sy < 0 || sx >= (int)PM_STAMP_W || sy >= (int)PM_STAMP_H) continue;

                uint8_t b = sprite[(uint32_t)sy * PM_STAMP_ROW_BYTES + ((uint32_t)sx >> 3)];
                if ((b & (uint8_t)(0x80u >> (sx & 7))) != 0) {
                    if (pass == 0) {
                        fb_set_px(c, px - 1, py, !ink);
                        fb_set_px(c, px + 1, py, !ink);
                        fb_set_px(c, px, py - 1, !ink);
                        fb_set_px(c, px, py + 1, !ink);
                    } else {
                        fb_set_px(c, px, py, ink);
                    }
                }
            }
        }
    }
}

/* --- Placeholder Box for Unsupported Rasters (WebP / CompressAI / Partial) --- */

static void draw_placeholder_box(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const pm_raster_header_t *rh,
    const char *line1,
    const char *line2
) {
    int cx = (int)c->view_x0 + ((int)rh->center_x_fp4 * (int)c->view_w) / (16 * (int)meta->width);
    int cy = (int)c->view_y0 + ((int)rh->center_y_fp4 * (int)c->view_h) / (16 * (int)meta->height);
    int bw = ((int)c->view_w * (int)rh->scale_fp8) >> 8;
    int bh = rh->scale_y_fp8 ? (((int)c->view_h * (int)rh->scale_y_fp8) >> 8) : bw;
    if (bw < 40) bw = 40;
    if (bh < 28) bh = 28;
    if (bw > (int)c->view_w - 4) bw = (int)c->view_w - 4;
    if (bh > (int)c->view_h - 4) bh = (int)c->view_h - 4;

    int x0 = cx - bw / 2;
    int y0 = cy - bh / 2;
    int x1 = x0 + bw - 1;
    int y1 = y0 + bh - 1;

    /* Clear interior to white and draw crisp dashed border */
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            bool border = (x == x0 || x == x1 || y == y0 || y == y1);
            if (border) {
                fb_set_px(c, x, y, ((x + y) & 2) == 0);
            } else {
                fb_set_px(c, x, y, false);
            }
        }
    }

    int l1_len = (int)strlen(line1);
    int l2_len = line2 ? (int)strlen(line2) : 0;
    int tx1 = cx - (l1_len * 6) / 2;
    int ty1 = cy - (line2 ? 8 : 3);
    for (int i = 0; i < l1_len; i++) {
        draw_glyph_5x7(c, tx1 + i * 6, ty1, line1[i], 1, true, false, false, 0, 0, 16384, 0);
    }
    if (line2 && l2_len > 0) {
        int tx2 = cx - (l2_len * 6) / 2;
        int ty2 = cy + 2;
        for (int i = 0; i < l2_len; i++) {
            draw_glyph_5x7(c, tx2 + i * 6, ty2, line2[i], 1, true, false, false, 0, 0, 16384, 0);
        }
    }
}

/* --- Inverse-Affine Mini-JBIG Raster Blitter --- */

static void blit_jbig_raster(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const pm_raster_header_t *rh,
    const pm_scratch_t *scratch,
    const pm_jbig_info_t *info
) {
    /* Center in screen coords */
    int cx = (int)c->view_x0 + ((int)rh->center_x_fp4 * (int)c->view_w) / (16 * (int)meta->width);
    int cy = (int)c->view_y0 + ((int)rh->center_y_fp4 * (int)c->view_h) / (16 * (int)meta->height);

    /* displayW = logicalCanvasW * scale * sx = view_w * scale */
    int32_t disp_w = ((int32_t)c->view_w * (int32_t)rh->scale_fp8) >> 8;
    int32_t disp_h;
    if (rh->scale_y_fp8 != 0u) {
        disp_h = ((int32_t)c->view_h * (int32_t)rh->scale_y_fp8) >> 8;
    } else {
        disp_h = (disp_w * (int32_t)info->height) / (int32_t)(info->width ? info->width : 1);
    }
    if (disp_w < 2) disp_w = 2;
    if (disp_h < 2) disp_h = 2;

    int32_t half_w = disp_w / 2;
    int32_t half_h = disp_h / 2;

    int32_t cos_q14 = pm_cos_q14((uint8_t)(0u - rh->rot256));
    int32_t sin_q14 = pm_sin_q14[(uint8_t)(0u - rh->rot256)];

    int32_t inv_x_q12 = ((int32_t)info->width  << 12) / disp_w;
    int32_t inv_y_q12 = ((int32_t)info->height << 12) / disp_h;

    /* Fast tight bounding box in screen space */
    int bx0, by0, bx1, by1;
    if (rh->rot256 == 0u) {
        bx0 = cx - half_w;
        bx1 = cx + half_w;
        by0 = cy - half_h;
        by1 = cy + half_h;
    } else {
        int rmax = (int)((((half_w > half_h ? half_w : half_h) * 363) >> 8) + 2);
        bx0 = cx - rmax;
        bx1 = cx + rmax;
        by0 = cy - rmax;
        by1 = cy + rmax;
    }
    if (bx0 < (int)c->view_x0) bx0 = (int)c->view_x0;
    if (by0 < (int)c->view_y0) by0 = (int)c->view_y0;
    if (bx1 >= (int)(c->view_x0 + c->view_w)) bx1 = (int)(c->view_x0 + c->view_w) - 1;
    if (by1 >= (int)(c->view_y0 + c->view_h)) by1 = (int)(c->view_y0 + c->view_h) - 1;

    for (int py = by0; py <= by1; py++) {
        int dy = py - cy;
        for (int px = bx0; px <= bx1; px++) {
            int dx = px - cx;
            int32_t rx, ry;
            if (rh->rot256 == 0u) {
                rx = dx;
                ry = dy;
            } else {
                rx = (dx * cos_q14 - dy * sin_q14) >> 14;
                ry = (dx * sin_q14 + dy * cos_q14) >> 14;
            }
            if (rh->flip_h) rx = -rx;
            if (rh->flip_v) ry = -ry;

            int sx = (int)(((rx * inv_x_q12) >> 12) + (int)(info->width / 2u));
            int sy = (int)(((ry * inv_y_q12) >> 12) + (int)(info->height / 2u));
            if (sx < 0 || sy < 0 || sx >= (int)info->width || sy >= (int)info->height) {
                continue;
            }
            bool ink = pm_jbig_get_eink_ink(scratch, info, (uint16_t)sx, (uint16_t)sy);
            fb_set_px(c, px, py, ink);
        }
    }
}

pm_status_t pm_render_slot(
    const pm_reasm_t *reasm,
    int8_t slot_index,
    uint8_t target_frame,
    pm_scratch_t *scratch,
    pm_canvas_t *canvas
) {
    if (!reasm || !scratch || !canvas ||
        slot_index < 0 || slot_index >= (int8_t)PM_REASM_SLOTS) {
        return PM_ERR_INVALID;
    }
    const pm_reasm_slot_t *slot = &reasm->slots[slot_index];
    if (!slot->active) return PM_ERR_INVALID;

    memset(canvas, 0, sizeof(*canvas));

    /* Compute aspect-preserving viewport centered inside 122x122 */
    uint16_t mw = slot->meta.width ? slot->meta.width : 256u;
    uint16_t mh = slot->meta.height ? slot->meta.height : 256u;
    if (mw >= mh) {
        canvas->view_w = PM_CANVAS_W;
        canvas->view_h = (uint16_t)(((uint32_t)PM_CANVAS_H * mh + mw / 2u) / mw);
    } else {
        canvas->view_h = PM_CANVAS_H;
        canvas->view_w = (uint16_t)(((uint32_t)PM_CANVAS_W * mw + mh / 2u) / mh);
    }
    if (canvas->view_w < 16u) canvas->view_w = 16u;
    if (canvas->view_h < 16u) canvas->view_h = 16u;
    canvas->view_x0 = (uint16_t)((PM_CANVAS_W - canvas->view_w) / 2u);
    canvas->view_y0 = (uint16_t)((PM_CANVAS_H - canvas->view_h) / 2u);

    /* Fill background theme inside viewport */
    for (int ly = 0; ly < (int)canvas->view_h; ly++) {
        for (int lx = 0; lx < (int)canvas->view_w; lx++) {
            if (bg_pixel_is_ink(&slot->meta, lx, ly)) {
                fb_set_px(canvas, (int)canvas->view_x0 + lx, (int)canvas->view_y0 + ly, true);
            }
        }
    }

    /* Decode Mini-JBIG raster once into scratch if ready for this slot */
    bool jbig_decoded = false;
    pm_jbig_info_t jbig_info;
    memset(&jbig_info, 0, sizeof(jbig_info));
    if (reasm->raster.in_use &&
        reasm->raster.owner_slot == slot_index &&
        reasm->raster.header_received &&
        reasm->raster.header.codec == PM_RASTER_CODEC_MINI_JBIG) {
        if (reasm->raster.too_large) {
            canvas->has_raster_too_large = true;
        } else if (pm_reasm_raster_ready(reasm, slot_index, reasm->raster.raster_id)) {
            if (pm_jbig_decode(
                    reasm->raster.bytes,
                    reasm->raster.header.total_bytes,
                    scratch,
                    &jbig_info) == PM_OK) {
                jbig_decoded = true;
            }
        }
    }

    bool dark_bg = bg_is_dark(&slot->meta);
    bool drew_raster = false;

    /* Replay stored TLVs in exact (seq, tlv_index) Z-order, honoring FRAME_BREAK */
    uint8_t cur_frame = 0u;
    for (uint16_t i = 0; i < slot->tlv_count; i++) {
        const pm_stored_tlv_t *rec = &slot->tlvs[i];
        const uint8_t *data = slot->tlv_arena + rec->arena_offset;

        if (rec->opcode == PM_OP_FRAME_BREAK) {
            uint8_t fidx = 0u;
            bool inherit_prev = false;
            if (pm_decode_frame_break(data, rec->data_len, &fidx, &inherit_prev, NULL) == PM_OK) {
                cur_frame = fidx;
                if (cur_frame == target_frame && !inherit_prev) {
                    /* Fresh frame clears prior frame's ink back to background */
                    for (int ly = 0; ly < (int)canvas->view_h; ly++) {
                        for (int lx = 0; lx < (int)canvas->view_w; lx++) {
                            fb_set_px(
                                canvas,
                                (int)canvas->view_x0 + lx,
                                (int)canvas->view_y0 + ly,
                                bg_pixel_is_ink(&slot->meta, lx, ly)
                            );
                        }
                    }
                    drew_raster = false;
                }
            }
            continue;
        }

        /* Only draw elements up to target_frame (and only frame 0 when target_frame == 0) */
        if (cur_frame > target_frame) {
            break;
        }
        if (target_frame == 0u && cur_frame != 0u) {
            continue;
        }

        switch (rec->opcode) {
            case PM_OP_STROKE_DELTA4:
            case PM_OP_STROKE_ABS:
                render_stroke(canvas, &slot->meta, rec, data, dark_bg);
                break;

            case PM_OP_TEXT:
                render_text(canvas, &slot->meta, rec, data, dark_bg, drew_raster);
                break;

            case PM_OP_STAMP:
                render_stamp(canvas, &slot->meta, rec, data, dark_bg, drew_raster);
                break;

            case PM_OP_RASTER_START: {
                pm_raster_header_t rh;
                const uint8_t *unused_init = NULL;
                uint16_t unused_len = 0;
                if (pm_decode_raster_start(data, rec->data_len, &rh, &unused_init, &unused_len) == PM_OK) {
                    if (rh.codec == PM_RASTER_CODEC_MINI_JBIG) {
                        if (jbig_decoded && reasm->raster.raster_id == rh.raster_id) {
                            blit_jbig_raster(canvas, &slot->meta, &rh, scratch, &jbig_info);
                            drew_raster = true;
                        } else if (canvas->has_raster_too_large) {
                            draw_placeholder_box(canvas, &slot->meta, &rh, "PHOTO >4KB", "ON PHONE");
                        } else {
                            draw_placeholder_box(canvas, &slot->meta, &rh, "LOADING", "PHOTO...");
                        }
                    } else {
                        canvas->has_unsupported_photo = true;
                        draw_placeholder_box(canvas, &slot->meta, &rh, "PHOTO", "ON PHONE");
                    }
                }
                break;
            }

            case PM_OP_RASTER_REF: {
                pm_raster_header_t rh;
                if (pm_decode_raster_ref(data, rec->data_len, &rh) == PM_OK) {
                    if (jbig_decoded && reasm->raster.raster_id == rh.raster_id) {
                        blit_jbig_raster(canvas, &slot->meta, &rh, scratch, &jbig_info);
                        drew_raster = true;
                    }
                }
                break;
            }

            default:
                break;
        }
    }

    return PM_OK;
}
