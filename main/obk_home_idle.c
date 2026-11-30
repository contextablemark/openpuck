/*
 * The openbot_home idle clock's time: the digits, AM/PM in 12-hour time, and
 * the next alarm, in the middle of the face's rings. See obk_home_idle.h.
 *
 * THE LAYOUT is the stock orb clock's (ui_clock.c's paint), in its fonts, all
 * already in flash: the digits in FONT_CLOCK_DIGITS (Montserrat Medium 52 on
 * this panel), "2:38" in 12-hour time and "14:38" in 24, AM/PM under them in
 * FONT_CLOCK_AMPM with the same spacing, and the next alarm under those. That
 * line is FONT_PANEL_S (18) rather than the stock FONT_SMALL (14, LVGL's
 * built-in Montserrat), which this file could not read glyph by glyph on the
 * host. The column is centred on the panel plus the drift, in whole pixels.
 *
 * THE PIXELS go straight into the canvas from the fonts' 4 bpp glyphs, as the
 * speaking caption's do: not through an LVGL layer, whose finish invalidates
 * the whole canvas, and not as label objects, which would float over the
 * stopwatch and the ring screen. What the text covers is copied aside first
 * and put back before anything else changes under it, so it nests with the
 * dots' own copy-aside erase (drawn after them, erased before them). Only its
 * own box is invalidated, and only on a frame where it changes or the field
 * redrew rows under it (the glow's stripes; never with the rings alone, whose
 * inner edge is about 190 px from the centre and the text's corners under 90).
 */
#include "obk_home_idle.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "obk_home_raster.h"
#include "ui_fonts.h"
#include "ui_scale.h"

/* The stock clock's column, in the 466 px design's pixels (ui_clock.c). */
#define TIME_H PX(52)     /* the digits' line box */
#define TIME_GAP PX(2)
#define AMPM_H PX(18)
#define AMPM_SPACE PX(2)  /* letter spacing */
#define NEXT_BELOW PX(22) /* the next-alarm line's centre under AM/PM's */
/* AM/PM a quarter softer than the digits, as the stock clock's status grey is. */
#define AMPM_OPA 191

/* The copy-aside: wider than "12:38" (about 150 px) or the longest alarm line
 * (about 160), taller than the column with all three lines (about 100). */
#define SAVE_W PX(300)
#define SAVE_H PX(128)

#define LINES 3

typedef struct {
    int16_t x0, y0, x1, y1;
} box_t;

/* What a frame shows. Zeroed before it is filled, so two compare whole. */
typedef struct {
    char digits[8], ampm[4], next[32];
    uint32_t ink, hint;
    uint8_t opa;
    int16_t dx, dy;
} shown_t;

typedef struct {
    const lv_font_t *f;
    const char *s;
    int space;
    int pen_x, top; /* where its first glyph's pen starts, and its line box's top */
    uint16_t col[3]; /* RGB565 channel units, Q8 */
    uint8_t opa;
} line_t;

/* PSRAM, with the pixels: the two texts are 120 bytes internal RAM need not
 * hold. */
typedef struct {
    shown_t want;  /* this frame's */
    shown_t shown; /* on the canvas, over s_box, while s_drawn */
    uint16_t save[]; /* SAVE_W x SAVE_H */
} idle_t;

static idle_t *s_i; /* NULL until init */
static int s_w, s_h;

/* LVGL task state: a few dozen bytes. */
static bool s_drawn;
static box_t s_box;
static box_t s_inv;    /* this frame's box to invalidate; empty x0 > x1 */
static int64_t s_t0;
static obk_home_idle_stats_t s_st;

/* ---------------- the fonts ---------------- */

/* Glyph g's 4 bpp bitmap (rows packed, no padding), or NULL. */
static const uint8_t *glyph_bits(const lv_font_t *f, const lv_font_glyph_dsc_t *g)
{
    const lv_font_fmt_txt_dsc_t *fd = (const lv_font_fmt_txt_dsc_t *)f->dsc;
    if (g->resolved_font != f || fd == NULL || fd->bpp != 4 || fd->bitmap_format != LV_FONT_FMT_TXT_PLAIN ||
        g->stride != 0 || g->box_w == 0 || g->box_h == 0) {
        return NULL;
    }
    return &fd->glyph_bitmap[fd->glyph_dsc[g->gid.index].bitmap_index];
}

static int text_width(const lv_font_t *f, const char *s, int space)
{
    int w = 0, n = 0;
    for (const char *p = s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
            w += g.adv_w;
            n++;
        }
    }
    return n > 0 ? w + space * (n - 1) : 0;
}

/* The first character's ink rows from the line box's top, as ui_paint.c's
 * ui_paint_ink_rows() reads them. */
static void ink_rows(const lv_font_t *f, unsigned char ch, int *top, int *bottom)
{
    lv_font_glyph_dsc_t g;
    const int ascent = f->line_height - f->base_line;
    if (lv_font_get_glyph_dsc(f, &g, ch, 0)) {
        *top = ascent - (g.ofs_y + g.box_h);
        *bottom = ascent - g.ofs_y;
    } else {
        *top = 0;
        *bottom = f->line_height;
    }
}

/* A line centred on cx with its first character's ink centred on cy, as
 * ui_paint_text(..., by_ink = true, ...) places it. */
static void place(line_t *l, int cx, int cy)
{
    int top, bottom;
    ink_rows(l->f, (unsigned char)l->s[0], &top, &bottom);
    l->pen_x = cx - text_width(l->f, l->s, l->space) / 2;
    l->top = cy - (top + bottom) / 2;
}

static void set_col(line_t *l, uint32_t rgb, uint8_t opa)
{
    l->col[0] = (uint16_t)((((rgb >> 16) & 0xFF) * 31 * 256 + 127) / 255);
    l->col[1] = (uint16_t)((((rgb >> 8) & 0xFF) * 63 * 256 + 127) / 255);
    l->col[2] = (uint16_t)(((rgb & 0xFF) * 31 * 256 + 127) / 255);
    l->opa = opa;
}

/* Glyph box of the glyph at pen x on line l. */
static inline void glyph_at(const line_t *l, const lv_font_glyph_dsc_t *g, int x, int *gx, int *gy)
{
    *gx = x + g->ofs_x;
    *gy = l->top + (l->f->line_height - l->f->base_line) - g->box_h - g->ofs_y;
}

/* k's lines, placed; returns how many. */
static int layout(const shown_t *k, line_t out[LINES])
{
    const int cx = s_w / 2 + k->dx, cy = s_h / 2 + k->dy;
    const bool h12 = k->ampm[0] != '\0';
    const int col_h = h12 ? TIME_H + TIME_GAP + AMPM_H : TIME_H;
    const int col_top = cy - col_h / 2;
    const int time_cy = col_top + TIME_H / 2;
    const int ampm_cy = col_top + TIME_H + TIME_GAP + AMPM_H / 2;
    int dt, db;
    ink_rows(FONT_CLOCK_DIGITS, '0', &dt, &db);
    const int time_bottom = time_cy + (db - dt) / 2;
    const int next_cy = h12 ? ampm_cy + NEXT_BELOW : time_bottom + NEXT_BELOW - PX(6);
    int n = 0;
    out[n] = (line_t){ .f = FONT_CLOCK_DIGITS, .s = k->digits };
    set_col(&out[n], k->ink, k->opa);
    place(&out[n++], cx, time_cy);
    if (h12) {
        out[n] = (line_t){ .f = FONT_CLOCK_AMPM, .s = k->ampm, .space = AMPM_SPACE };
        set_col(&out[n], k->ink, (uint8_t)((k->opa * AMPM_OPA + 127) / 255));
        place(&out[n++], cx, ampm_cy);
    }
    if (k->next[0] != '\0') {
        out[n] = (line_t){ .f = FONT_PANEL_S, .s = k->next };
        set_col(&out[n], k->hint, k->opa);
        place(&out[n++], cx, next_cy);
    }
    return n;
}

/* The box the lines' glyphs cover, clipped to the canvas and the copy-aside. */
static bool cover(const line_t *ls, int n, box_t *b)
{
    int x0 = INT16_MAX, y0 = INT16_MAX, x1 = INT16_MIN, y1 = INT16_MIN;
    for (int i = 0; i < n; i++) {
        const line_t *l = &ls[i];
        int x = l->pen_x;
        for (const char *p = l->s; *p; p++) {
            lv_font_glyph_dsc_t g;
            if (!lv_font_get_glyph_dsc(l->f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
                continue;
            }
            if (g.box_w > 0 && g.box_h > 0) {
                int gx, gy;
                glyph_at(l, &g, x, &gx, &gy);
                x0 = gx < x0 ? gx : x0;
                y0 = gy < y0 ? gy : y0;
                x1 = gx + g.box_w - 1 > x1 ? gx + g.box_w - 1 : x1;
                y1 = gy + g.box_h - 1 > y1 ? gy + g.box_h - 1 : y1;
            }
            x += g.adv_w + l->space;
        }
    }
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > s_w - 1 ? s_w - 1 : x1;
    y1 = y1 > s_h - 1 ? s_h - 1 : y1;
    x1 = x1 - x0 + 1 > SAVE_W ? x0 + SAVE_W - 1 : x1;
    y1 = y1 - y0 + 1 > SAVE_H ? y0 + SAVE_H - 1 : y1;
    *b = (box_t){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
    return x0 <= x1 && y0 <= y1;
}

/* Blend line l into px, inside b only. Returns the pixels written. */
static uint32_t draw_line(uint16_t *px, int32_t stride, const line_t *l, const box_t *b)
{
    const uint32_t cr = l->col[0], cg = l->col[1], cb = l->col[2], opa = l->opa;
    uint32_t n = 0;
    int x = l->pen_x;
    for (const char *p = l->s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (!lv_font_get_glyph_dsc(l->f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
            continue;
        }
        const uint8_t *bits = glyph_bits(l->f, &g);
        if (bits != NULL) {
            int gx, gy;
            glyph_at(l, &g, x, &gx, &gy);
            uint32_t bit = 0; /* nibble index, rows packed */
            for (int r = 0; r < g.box_h; r++) {
                const int y = gy + r;
                for (int c = 0; c < g.box_w; c++, bit++) {
                    const int xx = gx + c;
                    const uint32_t a4 = (bit & 1) ? bits[bit >> 1] & 0x0F : bits[bit >> 1] >> 4;
                    if (a4 == 0 || y < b->y0 || y > b->y1 || xx < b->x0 || xx > b->x1) {
                        continue;
                    }
                    /* a in 0..256: the glyph's coverage times the opacity,
                     * 256 for both full; the blend rounds to nearest. */
                    const uint32_t a = (a4 * 17u * opa * 256u + 32512u) / 65025u;
                    uint16_t *o = &px[(size_t)y * stride + xx];
                    const uint32_t v = *o;
                    const int32_t r5 = (int32_t)(v >> 11), g6 = (int32_t)((v >> 5) & 0x3F), b5 = (int32_t)(v & 0x1F);
                    const int32_t nr = r5 + ((((int32_t)cr - (r5 << 8)) * (int32_t)a + 32768) >> 16);
                    const int32_t ng = g6 + ((((int32_t)cg - (g6 << 8)) * (int32_t)a + 32768) >> 16);
                    const int32_t nb = b5 + ((((int32_t)cb - (b5 << 8)) * (int32_t)a + 32768) >> 16);
                    *o = (uint16_t)((nr << 11) | (ng << 5) | nb);
                    n++;
                }
            }
        }
        x += g.adv_w + l->space;
    }
    return n;
}

static void save_box(const uint16_t *px, int32_t stride, const box_t *b)
{
    const int w = b->x1 - b->x0 + 1;
    for (int y = b->y0; y <= b->y1; y++) {
        memcpy(&s_i->save[(size_t)(y - b->y0) * w], &px[(size_t)y * stride + b->x0], (size_t)w * sizeof(uint16_t));
    }
}

/* Put back rows [ya, yb] of the box. */
static uint32_t restore_rows(uint16_t *px, int32_t stride, const box_t *b, int ya, int yb)
{
    const int w = b->x1 - b->x0 + 1;
    uint32_t n = 0;
    for (int y = ya < b->y0 ? b->y0 : ya; y <= b->y1 && y <= yb; y++) {
        memcpy(&px[(size_t)y * stride + b->x0], &s_i->save[(size_t)(y - b->y0) * w], (size_t)w * sizeof(uint16_t));
        n += (uint32_t)w;
    }
    return n;
}

static void inv_add(const box_t *b)
{
    if (s_inv.x0 > s_inv.x1) {
        s_inv = *b;
        return;
    }
    s_inv.x0 = b->x0 < s_inv.x0 ? b->x0 : s_inv.x0;
    s_inv.y0 = b->y0 < s_inv.y0 ? b->y0 : s_inv.y0;
    s_inv.x1 = b->x1 > s_inv.x1 ? b->x1 : s_inv.x1;
    s_inv.y1 = b->y1 > s_inv.y1 ? b->y1 : s_inv.y1;
}

/* ---------------- the face's side ---------------- */

esp_err_t obk_home_idle_text_init(int w, int h)
{
    if (s_i != NULL) {
        return ESP_OK;
    }
    s_i = heap_caps_calloc(1, sizeof(idle_t) + (size_t)SAVE_W * SAVE_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (s_i == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_w = w;
    s_h = h;
    obk_home_idle_text_reset();
    return ESP_OK;
}

void obk_home_idle_text_reset(void)
{
    s_drawn = false;
    if (s_i != NULL) {
        memset(&s_i->want, 0, sizeof s_i->want);
    }
    s_inv = (box_t){ 1, 0, 0, -1 };
}

bool obk_home_idle_text_box(lv_area_t *a)
{
    if (!s_drawn) {
        return false;
    }
    if (a != NULL) {
        *a = (lv_area_t){ s_box.x0, s_box.y0, s_box.x1, s_box.y1 };
    }
    return true;
}

void obk_home_idle_text_before(lv_obj_t *canvas, const obk_home_idle_text_t *t)
{
    s_t0 = esp_timer_get_time();
    s_inv = (box_t){ 1, 0, 0, -1 };
    s_st = (obk_home_idle_stats_t){ 0 };
    if (s_i == NULL) {
        return;
    }
    memset(&s_i->want, 0, sizeof s_i->want);
    if (t == NULL) {
        return;
    }
    const int hh = ((t->hh % 24) + 24) % 24, mm = ((t->mm % 60) + 60) % 60;
    if (t->h12) {
        snprintf(s_i->want.digits, sizeof s_i->want.digits, "%d:%02d", (hh % 12) ? hh % 12 : 12, mm);
        memcpy(s_i->want.ampm, hh < 12 ? "AM" : "PM", 3);
    } else {
        snprintf(s_i->want.digits, sizeof s_i->want.digits, "%02d:%02d", hh, mm);
    }
    if (t->next != NULL) {
        strlcpy(s_i->want.next, t->next, sizeof s_i->want.next);
    }
    s_i->want.ink = t->ink & 0xFFFFFFu;
    s_i->want.hint = t->hint & 0xFFFFFFu;
    s_i->want.opa = t->opa;
    s_i->want.dx = (int16_t)t->dx;
    s_i->want.dy = (int16_t)t->dy;

    /* Put back what the old text covered, before the rings: unless nothing
     * about it changes. */
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (s_drawn && buf != NULL && buf->data != NULL && memcmp(&s_i->want, &s_i->shown, sizeof s_i->want) != 0) {
        s_st.px += restore_rows((uint16_t *)buf->data, (int32_t)(buf->header.stride / sizeof(uint16_t)), &s_box, 0,
                                s_h - 1);
        inv_add(&s_box);
        s_drawn = false;
    }
}

void obk_home_idle_text_after(lv_obj_t *canvas)
{
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (s_i == NULL || buf == NULL || buf->data == NULL) {
        return;
    }
    uint16_t *px = (uint16_t *)buf->data;
    const int32_t stride = (int32_t)(buf->header.stride / sizeof(uint16_t));
    if (s_drawn && obk_home_rows_redrawn(s_box.y0, s_box.y1)) {
        /* The field drew over some of its rows (a glow stripe, or the whole
         * panel): put back the rest and draw it again. */
        for (int y = s_box.y0; y <= s_box.y1; y++) {
            if (!obk_home_rows_redrawn(y, y)) {
                s_st.px += restore_rows(px, stride, &s_box, y, y);
            }
        }
        inv_add(&s_box);
        s_drawn = false;
    }
    if (!s_drawn && s_i->want.opa > 0 && s_i->want.digits[0] != '\0') {
        line_t ls[LINES];
        const int n = layout(&s_i->want, ls);
        box_t b;
        if (cover(ls, n, &b)) {
            save_box(px, stride, &b);
            for (int i = 0; i < n; i++) {
                s_st.px += draw_line(px, stride, &ls[i], &b);
            }
            s_box = b;
            s_i->shown = s_i->want;
            s_drawn = true;
            inv_add(&b);
        }
    }
    if (s_inv.x0 <= s_inv.x1) {
        const lv_area_t a = { s_inv.x0, s_inv.y0, s_inv.x1, s_inv.y1 };
        lv_obj_invalidate_area(canvas, &a);
        s_st.inv_px = (uint32_t)((a.x2 - a.x1 + 1) * (a.y2 - a.y1 + 1));
        s_st.areas = 1;
    }
    s_st.us = (uint32_t)(esp_timer_get_time() - s_t0);
}

void obk_home_idle_text_last_stats(obk_home_idle_stats_t *s)
{
    if (s != NULL) {
        *s = s_st;
    }
}
