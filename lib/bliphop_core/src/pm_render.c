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
#include "pm_emoji.h"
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
    /* F4: Cap brush disc radius so hostile packets cannot burn watchdog time */
    if (radius > 10) radius = 10;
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
    /* F4: Clamp endpoints to canvas bounds and cap iterations to prevent watchdog stalls */
    if (x0 < 0) x0 = 0; else if (x0 >= (int)PM_CANVAS_W) x0 = (int)PM_CANVAS_W - 1;
    if (y0 < 0) y0 = 0; else if (y0 >= (int)PM_CANVAS_H) y0 = (int)PM_CANVAS_H - 1;
    if (x1 < 0) x1 = 0; else if (x1 >= (int)PM_CANVAS_W) x1 = (int)PM_CANVAS_W - 1;
    if (y1 < 0) y1 = 0; else if (y1 >= (int)PM_CANVAS_H) y1 = (int)PM_CANVAS_H - 1;
    if (radius > 10) radius = 10;

    int dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    for (int steps = 0; steps < 512; steps++) {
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

static void draw_stroke_points(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const uint8_t *xs,
    const uint8_t *ys,
    uint16_t point_count,
    uint16_t color565,
    uint8_t brush_size,
    bool is_eraser,
    bool smooth,
    uint8_t brush_style,
    bool dark_bg
) {
    if (point_count == 0u) return;
    bool ink = is_eraser ? false : fg_color_to_ink(color565, dark_bg);
    uint8_t style = is_eraser ? 0u : brush_style;

    /* Scale brush diameter (1..16 logical px) to 122px canvas radius */
    int mw = (int)(meta->width ? meta->width : 256u);
    int px_diam = ((int)brush_size * (int)c->view_w + mw / 2) / mw;
    int radius = (px_diam <= 1) ? 0 : (px_diam / 2);

    if (point_count == 1u) {
        draw_disc(c, meta, map_x(c, meta, xs[0]), map_y(c, meta, ys[0]), radius, ink, is_eraser, style);
        return;
    }

    if (smooth && point_count >= 3u) {
        int p0x = map_x(c, meta, xs[0]);
        int p0y = map_y(c, meta, ys[0]);
        int p1x = map_x(c, meta, xs[1]);
        int p1y = map_y(c, meta, ys[1]);
        int mid_x = (p0x + p1x) / 2;
        int mid_y = (p0y + p1y) / 2;
        draw_thick_line(c, meta, p0x, p0y, mid_x, mid_y, radius, ink, is_eraser, style);

        int prev_mx = mid_x;
        int prev_my = mid_y;
        for (uint16_t i = 1; i + 1 < point_count; i++) {
            int cx = map_x(c, meta, xs[i]);
            int cy = map_y(c, meta, ys[i]);
            int nx = map_x(c, meta, xs[i + 1]);
            int ny = map_y(c, meta, ys[i + 1]);
            int next_mx = (cx + nx) / 2;
            int next_my = (cy + ny) / 2;
            draw_quad_bezier(c, meta, prev_mx, prev_my, cx, cy, next_mx, next_my, radius, ink, is_eraser, style);
            prev_mx = next_mx;
            prev_my = next_my;
        }
        int last_x = map_x(c, meta, xs[point_count - 1]);
        int last_y = map_y(c, meta, ys[point_count - 1]);
        draw_thick_line(c, meta, prev_mx, prev_my, last_x, last_y, radius, ink, is_eraser, style);
    } else {
        for (uint16_t i = 0; i + 1 < point_count; i++) {
            int x0 = map_x(c, meta, xs[i]);
            int y0 = map_y(c, meta, ys[i]);
            int x1 = map_x(c, meta, xs[i + 1]);
            int y1 = map_y(c, meta, ys[i + 1]);
            draw_thick_line(c, meta, x0, y0, x1, y1, radius, ink, is_eraser, style);
        }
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
    draw_stroke_points(
        c, meta, xs, ys, hdr.point_count,
        color, hdr.brush_size, hdr.is_eraser, hdr.smooth, rec->active_brush_style, dark_bg
    );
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

static void draw_glyph_emoji(
    pm_canvas_t *c,
    int x0, int y0,
    uint8_t glyph_idx,
    int emoji_scale,
    bool ink,
    bool halo,
    bool has_rot,
    int origin_x, int origin_y,
    int32_t cos_q14, int32_t sin_q14
) {
    for (int pass = (halo ? 0 : 1); pass <= 1; pass++) {
        bool draw_ink = (pass == 0) ? (!ink) : ink;
        for (uint8_t row = 0; row < PM_EMOJI_HEIGHT; row++) {
            for (uint8_t col = 0; col < PM_EMOJI_WIDTH; col++) {
                if (!pm_emoji_get_pixel(glyph_idx, col, row)) continue;
                for (int sy = 0; sy < emoji_scale; sy++) {
                    for (int sx = 0; sx < emoji_scale; sx++) {
                        int lx = x0 + (int)col * emoji_scale + sx;
                        int ly = y0 + (int)row * emoji_scale + sy;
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
    int emoji_scale = 1;
    int emoji_h = (int)PM_EMOJI_HEIGHT * emoji_scale;
    int emoji_y_offset = (7 * scale - emoji_h) / 2;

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
    int line_adv_y = adv_y;

    uint16_t i = 0;
    bool prev_was_ri = false;
    while (i < txt.text_len) {
        uint32_t cp = 0;
        uint8_t consumed = pm_emoji_decode_utf8(
            (const uint8_t *)(txt.text + i),
            (size_t)(txt.text_len - i),
            &cp
        );
        if (consumed == 0u) break;
        i = (uint16_t)(i + consumed);

        if (cp == (uint32_t)'\n') {
            prev_was_ri = false;
            cur_x = anchor_x;
            cur_y += line_adv_y;
            line_adv_y = adv_y;
            continue;
        }
        if (cp < 0x80u) {
            prev_was_ri = false;
            draw_glyph_5x7(
                c, cur_x, cur_y, (char)cp, scale, ink, halo,
                has_rot, anchor_x, anchor_y + 6 * scale, cos_q14, sin_q14
            );
            cur_x += adv_x;
            continue;
        }
        if (pm_emoji_is_ignorable_modifier(cp)) {
            continue;
        }
        if (pm_emoji_is_regional_indicator(cp)) {
            if (prev_was_ri) {
                prev_was_ri = false;
                continue;
            }
            prev_was_ri = true;
        } else {
            prev_was_ri = false;
        }
        int16_t glyph_idx = pm_emoji_lookup(cp);
        if (glyph_idx >= 0) {
            draw_glyph_emoji(
                c, cur_x, cur_y + emoji_y_offset, (uint8_t)glyph_idx, emoji_scale,
                ink, halo, has_rot, anchor_x, anchor_y + 6 * scale, cos_q14, sin_q14
            );
            cur_x += (int)PM_EMOJI_ADVANCE * emoji_scale;
            if (emoji_h + 2 > line_adv_y) {
                line_adv_y = emoji_h + 2;
            }
        } else {
            draw_glyph_5x7(
                c, cur_x, cur_y, '?', scale, ink, halo,
                has_rot, anchor_x, anchor_y + 6 * scale, cos_q14, sin_q14
            );
            cur_x += adv_x;
        }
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

/* --- F2: Zero-malloc OP_STROKE_PACK (0x0B) range decoder & OP_FILL (0x0C) flood fill --- */
typedef struct {
    const uint8_t *data;
    size_t pos;
    size_t end;
    uint8_t cur_byte;
    uint8_t bits_left;
    uint64_t low;
    uint64_t high;
    uint64_t code;
} pm_sp_dec_t;

static uint32_t pm_sp_read_bit(pm_sp_dec_t *d) {
    if (d->bits_left == 0u) {
        d->cur_byte = (d->pos < d->end) ? d->data[d->pos++] : 0u;
        d->bits_left = 8u;
    }
    d->bits_left--;
    return (uint32_t)((d->cur_byte >> d->bits_left) & 1u);
}

static void pm_sp_init(pm_sp_dec_t *d, const uint8_t *data, size_t offset, size_t len) {
    d->data = data;
    d->pos = offset;
    d->end = offset + len;
    d->cur_byte = 0u;
    d->bits_left = 0u;
    d->low = 0ull;
    d->high = 0xFFFFFFFFull;
    d->code = 0ull;
    for (int i = 0; i < 32; i++) {
        d->code = ((d->code << 1) | pm_sp_read_bit(d)) & 0xFFFFFFFFull;
    }
}

static int pm_sp_decode_sym(pm_sp_dec_t *d, const int *freqs, int count) {
    uint64_t total = 0ull;
    for (int i = 0; i < count; i++) total += (uint64_t)freqs[i];
    if (total == 0ull) return 0;
    uint64_t range = d->high - d->low + 1ull;
    uint64_t scaled = ((d->code - d->low + 1ull) * total - 1ull) / range;
    uint64_t cum = 0ull;
    int sym = count - 1;
    for (int i = 0; i < count; i++) {
        uint64_t next = cum + (uint64_t)freqs[i];
        if (scaled < next) { sym = i; break; }
        cum = next;
    }
    uint64_t cum_hi = cum + (uint64_t)freqs[sym];
    d->high = d->low + (range * cum_hi) / total - 1ull;
    d->low += (range * cum) / total;
    for (;;) {
        if (d->high < 0x80000000ull) {
            /* shift */
        } else if (d->low >= 0x80000000ull) {
            d->low  -= 0x80000000ull;
            d->high -= 0x80000000ull;
            d->code -= 0x80000000ull;
        } else if (d->low >= 0x40000000ull && d->high < 0xC0000000ull) {
            d->low  -= 0x40000000ull;
            d->high -= 0x40000000ull;
            d->code -= 0x40000000ull;
        } else {
            break;
        }
        d->low  = (d->low << 1) & 0xFFFFFFFFull;
        d->high = ((d->high << 1) | 1ull) & 0xFFFFFFFFull;
        d->code = ((d->code << 1) | pm_sp_read_bit(d)) & 0xFFFFFFFFull;
    }
    return sym;
}

static void pm_sp_bump_bucket(int *model, int bucket) {
    model[bucket] += 4;
    int sum = 0;
    for (int i = 0; i < 10; i++) sum += model[i];
    if (sum > 4096) {
        for (int i = 0; i < 10; i++) {
            model[i] = (model[i] >> 1);
            if (model[i] < 1) model[i] = 1;
        }
    }
}

static void pm_sp_bump_bin(int *model, int bit) {
    model[bit] += 1;
    if (model[0] + model[1] > 4096) {
        model[0] = model[0] >> 1; if (model[0] < 1) model[0] = 1;
        model[1] = model[1] >> 1; if (model[1] < 1) model[1] = 1;
    }
}

static int pm_sp_decode_eq_bits(pm_sp_dec_t *d, int nbits) {
    static const int eq[2] = { 1, 1 };
    int v = 0;
    for (int i = 0; i < nbits; i++) {
        v = (v << 1) | pm_sp_decode_sym(d, eq, 2);
    }
    return v;
}

static int pm_sp_decode_unsigned(pm_sp_dec_t *d, int *mag_model) {
    static const int extra_bits[10] = { 0, 0, 0, 1, 2, 3, 4, 5, 6, 9 };
    static const int bucket_base[10] = { 0, 1, 2, 3, 5, 9, 17, 33, 65, 129 };
    int b = pm_sp_decode_sym(d, mag_model, 10);
    pm_sp_bump_bucket(mag_model, b);
    return (extra_bits[b] > 0) ? (bucket_base[b] + pm_sp_decode_eq_bits(d, extra_bits[b])) : bucket_base[b];
}

static int pm_sp_decode_signed(pm_sp_dec_t *d, int *mag_model, int *sign_model) {
    static const int extra_bits[10] = { 0, 0, 0, 1, 2, 3, 4, 5, 6, 9 };
    static const int bucket_base[10] = { 0, 1, 2, 3, 5, 9, 17, 33, 65, 129 };
    int b = pm_sp_decode_sym(d, mag_model, 10);
    pm_sp_bump_bucket(mag_model, b);
    if (b == 0) return 0;
    int sign_bit = pm_sp_decode_sym(d, sign_model, 2);
    pm_sp_bump_bin(sign_model, sign_bit);
    int mag = (extra_bits[b] > 0) ? (bucket_base[b] + pm_sp_decode_eq_bits(d, extra_bits[b])) : bucket_base[b];
    return sign_bit ? -mag : mag;
}

static int pm_clamp_coord(int v, int max_coord) {
    if (v < 0) return 0;
    if (v > max_coord) return max_coord;
    return v;
}

static void render_stroke_pack(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const uint8_t *data,
    uint8_t data_len,
    bool dark_bg
) {
    if (data_len < 4u) return;
    uint8_t hdr = data[0];
    if (((hdr >> 6) & 0x03u) != 0u) return;
    int stroke_count = (int)(hdr & 0x3Fu) + 1;
    uint8_t pack_flags = data[1];
    if ((pack_flags & (uint8_t)(~0x01u)) != 0u) return;
    bool half_res_128 = (pack_flags & 0x01u) != 0u;
    int max_coord = half_res_128 ? 127 : 255;
    uint8_t attr_len = data[2];
    if (3u + (size_t)attr_len >= (size_t)data_len) return;

    pm_sp_dec_t dec;
    pm_sp_init(&dec, data, 3u + (size_t)attr_len, (size_t)data_len - 3u - (size_t)attr_len);

    int jump_mag[10] = { 4, 4, 4, 6, 8, 10, 12, 10, 6, 2 };
    int jump_sign[2] = { 4, 4 };
    int step_mag[10] = { 16, 14, 10, 8, 6, 4, 2, 1, 1, 1 };
    int step_sign[2] = { 4, 4 };
    int cnt_mag[10]  = { 4, 4, 4, 4, 4, 4, 4, 4, 4, 4 };
    int attr_flag[2] = { 6, 2 };
    int mirror_flag[2] = { 6, 2 };

    size_t attr_pos = 3u;
    size_t attr_end = 3u + (size_t)attr_len;

    uint16_t active_color = 0x0000u;
    bool active_eraser = false;
    uint8_t active_brush = 3u;
    bool active_smooth = true;
    uint8_t active_style = 0u;
    int last_x = half_res_128 ? 64 : 128;
    int last_y = half_res_128 ? 64 : 128;
    int total_pts = 0;

    int canvas_w = (int)(meta->width ? meta->width : 256u);
    int mirror_max_x = (canvas_w > 1) ? (canvas_w - 1) : 1;

    for (int s = 0; s < stroke_count; s++) {
        bool any_attr = (s == 0);
        if (s > 0) {
            int bit = pm_sp_decode_sym(&dec, attr_flag, 2);
            pm_sp_bump_bin(attr_flag, bit);
            any_attr = (bit == 1);
        }
        if (any_attr) {
            if (attr_pos >= attr_end) return;
            uint8_t flags = data[attr_pos++];
            bool has_color = (flags & 0x80u) != 0u;
            active_eraser = (flags & 0x40u) != 0u;
            bool has_style = (flags & 0x20u) != 0u;
            active_smooth = (flags & 0x10u) != 0u;
            active_brush = (uint8_t)((flags & 0x0Fu) + 1u);
            if (has_color) {
                if (attr_pos + 2u > attr_end) return;
                active_color = (uint16_t)(((uint16_t)data[attr_pos] << 8) | data[attr_pos + 1u]);
                attr_pos += 2u;
            }
            if (has_style) {
                if (attr_pos >= attr_end) return;
                active_style = (uint8_t)(data[attr_pos++] & 0x0Fu);
            }
        }
        int mirror_bit = pm_sp_decode_sym(&dec, mirror_flag, 2);
        pm_sp_bump_bin(mirror_flag, mirror_bit);
        bool mirror_x = !active_eraser && (mirror_bit == 1);

        int num_pts = pm_sp_decode_unsigned(&dec, cnt_mag) + 1;
        if (num_pts < 1 || num_pts > (int)PM_MAX_STROKE_POINTS) return;
        total_pts += num_pts;
        if (total_pts > 2048) return;

        uint8_t xs[PM_MAX_STROKE_POINTS];
        uint8_t ys[PM_MAX_STROKE_POINTS];
        int jx = pm_sp_decode_signed(&dec, jump_mag, jump_sign);
        int jy = pm_sp_decode_signed(&dec, jump_mag, jump_sign);
        int cx = pm_clamp_coord(last_x + jx, max_coord);
        int cy = pm_clamp_coord(last_y + jy, max_coord);
        xs[0] = (uint8_t)cx;
        ys[0] = (uint8_t)cy;

        if (num_pts >= 2) {
            int vx = pm_sp_decode_signed(&dec, step_mag, step_sign);
            int vy = pm_sp_decode_signed(&dec, step_mag, step_sign);
            cx = pm_clamp_coord(cx + vx, max_coord);
            cy = pm_clamp_coord(cy + vy, max_coord);
            xs[1] = (uint8_t)cx;
            ys[1] = (uint8_t)cy;
            for (int k = 2; k < num_pts; k++) {
                int rx = pm_sp_decode_signed(&dec, step_mag, step_sign);
                int ry = pm_sp_decode_signed(&dec, step_mag, step_sign);
                int dx = (vx / 2) + rx;
                int dy = (vy / 2) + ry;
                cx = pm_clamp_coord(cx + dx, max_coord);
                cy = pm_clamp_coord(cy + dy, max_coord);
                xs[k] = (uint8_t)cx;
                ys[k] = (uint8_t)cy;
                vx = dx;
                vy = dy;
            }
        }
        draw_stroke_points(
            c, meta, xs, ys, (uint16_t)num_pts,
            active_color, active_brush, active_eraser, active_smooth, active_style, dark_bg
        );
        if (mirror_x) {
            uint8_t mxs[PM_MAX_STROKE_POINTS];
            for (int k = 0; k < num_pts; k++) {
                mxs[k] = (uint8_t)pm_clamp_coord(mirror_max_x - (int)xs[k], max_coord);
            }
            if (num_pts == 1) {
                int d0 = 2 * (int)xs[0] - mirror_max_x;
                if (d0 < -2 || d0 > 2) {
                    draw_stroke_points(
                        c, meta, mxs, ys, 1u,
                        active_color, active_brush, false, active_smooth, active_style, dark_bg
                    );
                }
            } else {
                draw_stroke_points(
                    c, meta, mxs, ys, (uint16_t)num_pts,
                    active_color, active_brush, false, active_smooth, active_style, dark_bg
                );
                /* Bridge seam endpoints cleanly when stroke starts or ends on the vertical midline */
                int d_start = 2 * (int)xs[0] - mirror_max_x;
                if (d_start >= -2 && d_start <= 2 && xs[0] != mxs[0]) {
                    uint8_t bx[2] = { xs[0], mxs[0] };
                    uint8_t by[2] = { ys[0], ys[0] };
                    draw_stroke_points(
                        c, meta, bx, by, 2u,
                        active_color, active_brush, false, false, active_style, dark_bg
                    );
                }
                int last_idx = num_pts - 1;
                int d_end = 2 * (int)xs[last_idx] - mirror_max_x;
                if (d_end >= -2 && d_end <= 2 && xs[last_idx] != mxs[last_idx]) {
                    uint8_t bx[2] = { xs[last_idx], mxs[last_idx] };
                    uint8_t by[2] = { ys[last_idx], ys[last_idx] };
                    draw_stroke_points(
                        c, meta, bx, by, 2u,
                        active_color, active_brush, false, false, active_style, dark_bg
                    );
                }
            }
        }
        last_x = cx;
        last_y = cy;
    }
}

static bool fb_get_px(const pm_canvas_t *c, int x, int y) {
    if (x < 0 || x >= (int)PM_CANVAS_W || y < 0 || y >= (int)PM_CANVAS_H) return true;
    size_t idx = (size_t)y * PM_CANVAS_ROW_BYTES + (size_t)(x >> 3);
    return (c->fb[idx] & (uint8_t)(0x80u >> (x & 7))) != 0u;
}

static bool fill_pattern_sample(uint8_t pattern_id, int x, int y) {
    /* Exact 1-bit repeating masks matching Android FillPatternCatalog.kt (IDs 1..5). */
    switch (pattern_id) {
        case 1u: { /* Crosshatch (6x6) */
            static const uint8_t rows[6] = { 0x21u, 0x12u, 0x0Cu, 0x0Cu, 0x12u, 0x21u };
            int px = x % 6; if (px < 0) px += 6;
            int py = y % 6; if (py < 0) py += 6;
            return ((rows[py] >> (5 - px)) & 1u) != 0u;
        }
        case 2u: { /* Stripes (4x4, 2px on / 2px off) */
            return (y & 2) == 0;
        }
        case 3u: { /* Polka Dots (8x8) */
            static const uint8_t rows[8] = { 0x60u, 0xF0u, 0xF0u, 0x60u, 0x06u, 0x0Fu, 0x0Fu, 0x06u };
            int px = x & 7;
            int py = y & 7;
            return ((rows[py] >> (7 - px)) & 1u) != 0u;
        }
        case 4u: { /* Brick (8x8) */
            static const uint8_t rows[8] = { 0x7Fu, 0x7Fu, 0x7Fu, 0x00u, 0xF7u, 0xF7u, 0xF7u, 0x00u };
            int px = x & 7;
            int py = y & 7;
            return ((rows[py] >> (7 - px)) & 1u) != 0u;
        }
        case 5u: { /* Sparkles (12x12) */
            static const uint16_t rows[12] = {
                0x100u, 0x100u, 0x7C0u, 0x104u, 0x100u, 0x000u,
                0x004u, 0x004u, 0x01Fu, 0x204u, 0x004u, 0x000u
            };
            int px = x % 12; if (px < 0) px += 12;
            int py = y % 12; if (py < 0) py += 12;
            return ((rows[py] >> (11 - px)) & 1u) != 0u;
        }
        default:
            return false;
    }
}

static void render_fill(
    pm_canvas_t *c,
    const pm_canvas_meta_t *meta,
    const uint8_t *data,
    uint8_t data_len,
    bool dark_bg,
    pm_scratch_t *scratch
) {
    if (data_len < 4u || !scratch) return;
    uint8_t pattern_id = (data_len >= 5u) ? data[4] : 0u;
    /* 1-bit E-Ink legibility: skip 100% solid fills (patternId == 0) and unknown future patterns
     * so colored solid fills never turn into solid black blobs that obliterate pen linework. */
    if (pattern_id < 1u || pattern_id > 5u) return;

    int sx = map_x(c, meta, (int)data[0]);
    int sy = map_y(c, meta, (int)data[1]);
    uint16_t color565 = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
    bool target_ink = dark_bg ? (pm_rgb565_luma(color565) < 128u) : (pm_rgb565_luma(color565) < 200u);
    int x_min = (int)c->view_x0;
    int y_min = (int)c->view_y0;
    int x_max = (int)(c->view_x0 + c->view_w) - 1;
    int y_max = (int)(c->view_y0 + c->view_h) - 1;
    if (sx < x_min || sx > x_max || sy < y_min || sy > y_max) return;
    bool seed_ink = fb_get_px(c, sx, sy);
    if (seed_ink == target_ink) return;

    /* Reuse scratch->jbig_1bpp.probs (2,048 B at tail of 10,240 B union, unused after JBIG decode)
     * as the 1,952 B flood-fill visited mask — 0 B extra RAM and preserves decoded Mini-JBIG planes! */
    uint8_t *visited_mask = (uint8_t *)scratch->jbig_1bpp.probs;
    memset(visited_mask, 0, PM_CANVAS_FB_BYTES);

    /* Bounded stack-based scanline flood fill (512 B stack, zero malloc) */
    uint16_t stack_xy[256];
    int sp = 0;
    stack_xy[sp++] = (uint16_t)(((uint16_t)sy << 8) | (uint16_t)sx);
    int visited = 0;
    while (sp > 0 && visited < 16384) {
        uint16_t pt = stack_xy[--sp];
        int x = (int)(pt & 0xFFu);
        int y = (int)(pt >> 8);
        if (x < x_min || x > x_max || y < y_min || y > y_max) continue;
        size_t row_off = (size_t)y * PM_CANVAS_ROW_BYTES;
        if ((visited_mask[row_off + (size_t)(x >> 3)] & (uint8_t)(0x80u >> (x & 7))) != 0u) continue;
        if (fb_get_px(c, x, y) != seed_ink) continue;

        int lx = x;
        while (lx > x_min &&
               (visited_mask[row_off + (size_t)((lx - 1) >> 3)] & (uint8_t)(0x80u >> ((lx - 1) & 7))) == 0u &&
               fb_get_px(c, lx - 1, y) == seed_ink) {
            lx--;
        }
        int rx = x;
        while (rx < x_max &&
               (visited_mask[row_off + (size_t)((rx + 1) >> 3)] & (uint8_t)(0x80u >> ((rx + 1) & 7))) == 0u &&
               fb_get_px(c, rx + 1, y) == seed_ink) {
            rx++;
        }
        bool up_pushed = false;
        bool dn_pushed = false;
        for (int cx = lx; cx <= rx; cx++) {
            visited_mask[row_off + (size_t)(cx >> 3)] |= (uint8_t)(0x80u >> (cx & 7));
            if (fill_pattern_sample(pattern_id, cx - x_min, y - y_min)) {
                fb_set_px(c, cx, y, target_ink);
            }
            visited++;
            if (y > y_min) {
                size_t up_off = (size_t)(y - 1) * PM_CANVAS_ROW_BYTES;
                bool up_ok = ((visited_mask[up_off + (size_t)(cx >> 3)] & (uint8_t)(0x80u >> (cx & 7))) == 0u) &&
                             (fb_get_px(c, cx, y - 1) == seed_ink);
                if (up_ok && !up_pushed && sp < 256) {
                    stack_xy[sp++] = (uint16_t)(((uint16_t)(y - 1) << 8) | (uint16_t)cx);
                    up_pushed = true;
                } else if (!up_ok) {
                    up_pushed = false;
                }
            }
            if (y < y_max) {
                size_t dn_off = (size_t)(y + 1) * PM_CANVAS_ROW_BYTES;
                bool dn_ok = ((visited_mask[dn_off + (size_t)(cx >> 3)] & (uint8_t)(0x80u >> (cx & 7))) == 0u) &&
                             (fb_get_px(c, cx, y + 1) == seed_ink);
                if (dn_ok && !dn_pushed && sp < 256) {
                    stack_xy[sp++] = (uint16_t)(((uint16_t)(y + 1) << 8) | (uint16_t)cx);
                    dn_pushed = true;
                } else if (!dn_ok) {
                    dn_pushed = false;
                }
            }
        }
    }
}

static void render_plain_text_card(
    pm_canvas_t *c,
    const char *text,
    bool dark_bg
) {
    if (!c || !text || text[0] == '\0') return;
    bool ink = !dark_bg;
    int x_start = (int)c->view_x0 + 4;
    int x_max = (int)(c->view_x0 + c->view_w) - 4;
    int y_max = (int)(c->view_y0 + c->view_h) - 8;
    int cur_x = x_start;
    int cur_y = (int)c->view_y0 + 6;
    int line_h = 10;

    size_t len = strlen(text);
    size_t i = 0u;
    bool prev_was_ri = false;
    while (i < len && cur_y <= y_max) {
        uint32_t cp = 0u;
        uint8_t consumed = pm_emoji_decode_utf8((const uint8_t *)(text + i), len - i, &cp);
        if (consumed == 0u) break;
        i += consumed;

        if (cp == (uint32_t)'\n') {
            prev_was_ri = false;
            cur_x = x_start;
            cur_y += line_h;
            line_h = 10;
            continue;
        }
        if (pm_emoji_is_ignorable_modifier(cp)) continue;

        if (cp < 0x80u) {
            prev_was_ri = false;
            if (cur_x + 6 > x_max) {
                cur_x = x_start;
                cur_y += line_h;
                line_h = 10;
                if (cur_y > y_max) break;
            }
            draw_glyph_5x7(c, cur_x, cur_y, (char)cp, 1, ink, false, false, 0, 0, 16384, 0);
            cur_x += 6;
        } else {
            if (pm_emoji_is_regional_indicator(cp)) {
                if (prev_was_ri) {
                    prev_was_ri = false;
                    continue;
                }
                prev_was_ri = true;
            } else {
                prev_was_ri = false;
            }
            int16_t gidx = pm_emoji_lookup(cp);
            if (gidx >= 0) {
                if (cur_x + (int)PM_EMOJI_ADVANCE > x_max) {
                    cur_x = x_start;
                    cur_y += line_h;
                    line_h = 10;
                    if (cur_y > y_max) break;
                }
                draw_glyph_emoji(c, cur_x, cur_y - 4, (uint8_t)gidx, 1, ink, false, false, 0, 0, 16384, 0);
                cur_x += (int)PM_EMOJI_ADVANCE;
                if ((int)PM_EMOJI_HEIGHT + 2 > line_h) line_h = (int)PM_EMOJI_HEIGHT + 2;
            }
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

    /* Cross-message delta remix (OP_BASE_REF 0x0D): InkHUD keeps only 4 RAM slots with no
     * history DB, so draw a crisp centered filler badge and stop before replaying floating
     * delta strokes or runaway OP_FILL floods onto blank paper. */
    if (slot->has_base_ref) {
        canvas->has_remix_placeholder = true;
        pm_raster_header_t remix_box;
        memset(&remix_box, 0, sizeof(remix_box));
        remix_box.center_x_fp4 = (uint16_t)(mw * 8u);
        remix_box.center_y_fp4 = (uint16_t)(mh * 8u);
        remix_box.scale_fp8 = 200u;
        remix_box.scale_y_fp8 = 112u;
        draw_placeholder_box(canvas, &slot->meta, &remix_box, "REMIX", "ON PHONE");
        return PM_OK;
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

            case PM_OP_STROKE_PACK:
                render_stroke_pack(canvas, &slot->meta, data, rec->data_len, dark_bg);
                break;

            case PM_OP_FILL:
                render_fill(canvas, &slot->meta, data, rec->data_len, dark_bg, scratch);
                break;

            case PM_OP_FRAME_DELTA:
                /* Frame delta ops apply on top of previous frame; frame 0 static view already renders base elements */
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

    /* Render pure OP_PLAIN_TEXT (0x28) messages cleanly onto the canvas when no drawing TLVs exist */
    if (slot->tlv_count == 0u && slot->has_transcript && !slot->has_audio) {
        render_plain_text_card(canvas, slot->transcript, dark_bg);
    }

    return PM_OK;
}
