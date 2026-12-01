/*
 * The openbot_home idle clock's time: the digits, AM/PM in 12-hour time, and
 * the next alarm, in the middle of the face's rings, and the low-battery mark
 * above them. See obk_home_idle.h.
 *
 * THE LAYOUT is the stock orb clock's (ui_clock.c's paint), in its fonts, all
 * already in flash: the digits in FONT_CLOCK_DIGITS (Montserrat Medium 52 on
 * this panel), "2:38" in 12-hour time and "14:38" in 24, AM/PM under them in
 * FONT_CLOCK_AMPM with the same spacing, and the next alarm under those. That
 * line is FONT_PANEL_S (18) rather than the stock FONT_SMALL (14, LVGL's
 * built-in Montserrat, which the host tests have no copy of to read glyph by
 * glyph). The column is centred on the panel plus the drift, in whole pixels.
 *
 * THE LOW-BATTERY MARK is the stock clock's status row cut down to its warning
 * (ui_clock.c's status_row()): only while the battery is low (its bat_low,
 * the threshold that turns the stock gauge's fill red) and not charging, its
 * battery glyph and percentage, laid out as the stock row lays them out with
 * no Wi-Fi glyph before them and no bolt after, all in its low-battery red
 * (COL_LOW). Never anything else: no Wi-Fi bars, no percentage at a good
 * charge, no bolt. Where the stock row sits, 104 px from the top on the drift
 * (unless the rings are drawn smaller than R 179 has them and reach that far:
 * then just inside their clear radius). The glyph's rounded boxes are the
 * stock clock's signed distances through the same coverage ramp, blended as
 * it blends; the percentage is FONT_PANEL_S, as the alarm line is, for the
 * same reason.
 *
 * THE PIXELS go straight into the canvas from the fonts' 4 bpp glyphs, as the
 * speaking caption's do: not through an LVGL layer, whose finish invalidates
 * the whole canvas, and not as label objects, which would float over the
 * stopwatch and the ring screen. What the text covers is copied aside first
 * and put back before anything else changes under it, so it nests with the
 * dots' erase (drawn after them, put back before them, and clear of ring 0's
 * dots). Only its
 * own box is invalidated, and only on a frame where it changes or the field
 * redrew rows under it (the glow's stripes; never with the rings alone, whose
 * inner edge is about 180 px from the centre at R 179, the text's corners
 * under 105 and the mark's under 145). The mark is a second box, copied aside,
 * put back and invalidated on its own: it changes when it appears, goes, its
 * percentage changes, or (as the time does) it drifts a pixel or fades in.
 */
#include "obk_home_idle.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "obk_home_raster.h"
#include "panel_geom.h"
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

/* The low-battery mark: the stock status row's battery (ui_clock.c), in its
 * low-battery red. */
#define COL_LOW 0xF85044
#define STATUS_TOP PX(104) /* the row's top edge */
#define STATUS_H PX(20)
#define STATUS_GAP PX(10)
#define BAT_W PX(24) /* body, outline included */
#define BAT_H PX(12)
#define BAT_BORDER PX(2)
#define BAT_RADIUS PX(3)
#define BAT_FILL_MAX PX(18) /* fill width at 100 % */
#define BAT_FILL_H PX(6)
#define BAT_NUB_GAP PX(2)
#define BAT_NUB_W PX(2)
#define BAT_NUB_H PX(5)
/* Its copy-aside: wider than the glyph and "100%" (about 80 px), taller than
 * the row. */
#define MARK_W PX(120)
#define MARK_H PX(28)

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

/* What the low-battery mark shows. Zeroed before it is filled. */
typedef struct {
    bool on;
    int16_t pct;
    uint8_t opa;
    int16_t dx, dy;
} mark_t;

/* Field by field: mwant is filled from a compound literal, whose padding is
 * unspecified, so a memcmp could see a change that is not there. */
static bool mark_eq(const mark_t *a, const mark_t *b)
{
    return a->on == b->on && a->pct == b->pct && a->opa == b->opa && a->dx == b->dx && a->dy == b->dy;
}

/* PSRAM, with the pixels: the two texts are 120 bytes internal RAM need not
 * hold. */
typedef struct {
    shown_t want;  /* this frame's */
    shown_t shown; /* on the canvas, over s_box, while s_drawn */
    mark_t mwant, mshown; /* the same for the mark, over s_mbox, while s_mdrawn */
    uint16_t msave[MARK_W * MARK_H];
    uint16_t save[]; /* SAVE_W x SAVE_H */
} idle_t;

static idle_t *s_i; /* NULL until init */
static int s_w, s_h;

/* LVGL task state: a few dozen bytes. */
static bool s_drawn;
static box_t s_box;
static box_t s_inv;    /* this frame's box to invalidate; empty x0 > x1 */
static bool s_mdrawn;  /* the same three for the mark */
static box_t s_mbox;
static box_t s_minv;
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

/* Copy box b of the canvas aside into save, row after row. */
static void save_box(uint16_t *save, const uint16_t *px, int32_t stride, const box_t *b)
{
    const int w = b->x1 - b->x0 + 1;
    for (int y = b->y0; y <= b->y1; y++) {
        memcpy(&save[(size_t)(y - b->y0) * w], &px[(size_t)y * stride + b->x0], (size_t)w * sizeof(uint16_t));
    }
}

/* Put back rows [ya, yb] of the box from save. */
static uint32_t restore_rows(const uint16_t *save, uint16_t *px, int32_t stride, const box_t *b, int ya, int yb)
{
    const int w = b->x1 - b->x0 + 1;
    uint32_t n = 0;
    for (int y = ya < b->y0 ? b->y0 : ya; y <= b->y1 && y <= yb; y++) {
        memcpy(&px[(size_t)y * stride + b->x0], &save[(size_t)(y - b->y0) * w], (size_t)w * sizeof(uint16_t));
        n += (uint32_t)w;
    }
    return n;
}

static void inv_add(box_t *inv, const box_t *b)
{
    if (inv->x0 > inv->x1) {
        *inv = *b;
        return;
    }
    inv->x0 = b->x0 < inv->x0 ? b->x0 : inv->x0;
    inv->y0 = b->y0 < inv->y0 ? b->y0 : inv->y0;
    inv->x1 = b->x1 > inv->x1 ? b->x1 : inv->x1;
    inv->y1 = b->y1 > inv->y1 ? b->y1 : inv->y1;
}

/* ---------------- the low-battery mark ---------------- */

/* Signed distance to a rounded box, negative inside (ui_clock.c's rbox). */
static float rbox(float px, float py, float x0, float y0, float x1, float y1, float rad)
{
    const float hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
    const float qx = fabsf(px - (x0 + x1) * 0.5f) - hx, qy = fabsf(py - (y0 + y1) * 0.5f) - hy;
    const float ox = fmaxf(qx, 0.0f), oy = fmaxf(qy, 0.0f);
    return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0.0f) - rad;
}

/* rgb at a/255 over the RGB565 pixel dst, as ui_paint_blend() rounds it. */
static inline uint16_t blend565(uint16_t dst, uint32_t rgb, uint32_t a)
{
    const uint32_t dr = (((dst >> 11) & 31) * 255 + 15) / 31;
    const uint32_t dg = (((dst >> 5) & 63) * 255 + 31) / 63;
    const uint32_t db = ((dst & 31) * 255 + 15) / 31;
    const uint32_t na = 255 - a;
    const uint32_t r = (((rgb >> 16) & 0xFF) * a + dr * na + 127) / 255;
    const uint32_t g = (((rgb >> 8) & 0xFF) * a + dg * na + 127) / 255;
    const uint32_t b = ((rgb & 0xFF) * a + db * na + 127) / 255;
    return (uint16_t)((((r * 31 + 127) / 255) << 11) | (((g * 63 + 127) / 255) << 5) | ((b * 31 + 127) / 255));
}

/* A rounded box, filled, or with border > 0 only its border, as ui_clock.c's
 * box() draws it, at opa, inside clip only. Returns the pixels written. */
static uint32_t mark_box(uint16_t *px, int32_t stride, const box_t *clip, float x0, float y0, float x1, float y1,
                         float rad, float border, uint8_t opa)
{
    uint32_t n = 0;
    for (int y = (int)floorf(y0) - 1; y <= (int)ceilf(y1); y++) {
        for (int x = (int)floorf(x0) - 1; x <= (int)ceilf(x1); x++) {
            if (x < clip->x0 || x > clip->x1 || y < clip->y0 || y > clip->y1) {
                continue;
            }
            float d = rbox((float)x + 0.5f, (float)y + 0.5f, x0, y0, x1, y1, rad);
            if (border > 0.0f) {
                d = fabsf(d + border * 0.5f) - border * 0.5f;
            }
            const float c = panel_coverage(d);
            const uint32_t a8 = c <= 0.0f ? 0 : c >= 1.0f ? 255 : (uint32_t)(c * 255.0f + 0.5f);
            const uint32_t a = (a8 * opa + 127) / 255;
            if (a > 0) {
                uint16_t *o = &px[(size_t)y * stride + x];
                *o = blend565(*o, COL_LOW, a);
                n++;
            }
        }
    }
    return n;
}

/* Where the mark goes: the battery's left edge and the row's top (floats, as
 * the stock row places its shapes), and its percentage as a line. */
typedef struct {
    float x, top;
    char pct[8];
    line_t text;
} mark_place_t;

static void mark_layout(const mark_t *m, mark_place_t *p)
{
    snprintf(p->pct, sizeof p->pct, "%d%%", m->pct);
    const int pct_w = text_width(FONT_PANEL_S, p->pct, 0);
    const int w = BAT_W + BAT_NUB_GAP + BAT_NUB_W + STATUS_GAP + pct_w;
    const float cx = (float)(s_w / 2 + m->dx), cy = (float)(s_h / 2 + m->dy);
    p->x = cx - (float)w * 0.5f;
    p->top = (float)(STATUS_TOP + m->dy);
    /* Inside the rings' clear radius, should they reach the stock row (R under
     * about 150): the row's top corners on it, less a pixel for the rings'
     * drift being fractional where the mark's is whole. */
    const float clear = obk_home_clear_radius() - 1.0f, hw = (float)w * 0.5f + 1.0f;
    if (clear > hw) {
        const float lift = sqrtf(clear * clear - hw * hw);
        p->top = p->top < cy - lift ? cy - lift : p->top;
    }
    const float mid = p->top + STATUS_H * 0.5f;
    p->text = (line_t){ .f = FONT_PANEL_S, .s = p->pct };
    set_col(&p->text, COL_LOW, m->opa);
    place(&p->text, (int32_t)(p->x + BAT_W + BAT_NUB_GAP + BAT_NUB_W + STATUS_GAP + pct_w * 0.5f), (int32_t)mid);
}

/* The box the mark covers, clipped to the canvas and its copy-aside. */
static bool mark_cover(const mark_place_t *p, box_t *b)
{
    /* The shapes' loops (mark_box) reach a pixel before each box and to the
     * pixel holding its far edge; the nub is inside the body's rows. */
    const float by = p->top + STATUS_H * 0.5f - BAT_H * 0.5f;
    int x0 = (int)floorf(p->x) - 1, y0 = (int)floorf(by) - 1;
    int x1 = (int)ceilf(p->x + BAT_W + BAT_NUB_GAP + BAT_NUB_W), y1 = (int)ceilf(by + BAT_H);
    box_t t;
    if (cover(&p->text, 1, &t)) {
        x0 = t.x0 < x0 ? t.x0 : x0;
        y0 = t.y0 < y0 ? t.y0 : y0;
        x1 = t.x1 > x1 ? t.x1 : x1;
        y1 = t.y1 > y1 ? t.y1 : y1;
    }
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > s_w - 1 ? s_w - 1 : x1;
    y1 = y1 > s_h - 1 ? s_h - 1 : y1;
    x1 = x1 - x0 + 1 > MARK_W ? x0 + MARK_W - 1 : x1;
    y1 = y1 - y0 + 1 > MARK_H ? y0 + MARK_H - 1 : y1;
    *b = (box_t){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
    return x0 <= x1 && y0 <= y1;
}

/* The mark, as ui_clock.c's status_row() draws the battery and its
 * percentage, inside b only. Returns the pixels written. */
static uint32_t mark_draw(uint16_t *px, int32_t stride, const mark_t *m, const mark_place_t *p, const box_t *b)
{
    const float mid = p->top + STATUS_H * 0.5f, by = mid - BAT_H * 0.5f;
    uint32_t n = mark_box(px, stride, b, p->x, by, p->x + BAT_W, by + BAT_H, BAT_RADIUS, BAT_BORDER, m->opa);
    const int pc = m->pct < 0 ? 0 : m->pct > 100 ? 100 : m->pct;
    const float fw = (float)BAT_FILL_MAX * (float)pc / 100.0f;
    if (fw > 0.0f) {
        const float fx = p->x + BAT_BORDER + PX(1), fy = by + BAT_BORDER + PX(1);
        n += mark_box(px, stride, b, fx, fy, fx + fw, fy + BAT_FILL_H, PXF(1.0f), 0.0f, m->opa);
    }
    const float nx = p->x + BAT_W + BAT_NUB_GAP;
    n += mark_box(px, stride, b, nx, mid - BAT_NUB_H * 0.5f, nx + BAT_NUB_W, mid + BAT_NUB_H * 0.5f, PXF(1.0f), 0.0f,
                  m->opa);
    n += draw_line(px, stride, &p->text, b);
    return n;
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
    s_mdrawn = false;
    if (s_i != NULL) {
        memset(&s_i->want, 0, sizeof s_i->want);
        memset(&s_i->mwant, 0, sizeof s_i->mwant);
    }
    s_inv = (box_t){ 1, 0, 0, -1 };
    s_minv = (box_t){ 1, 0, 0, -1 };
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

bool obk_home_idle_mark_box(lv_area_t *a)
{
    if (!s_mdrawn) {
        return false;
    }
    if (a != NULL) {
        *a = (lv_area_t){ s_mbox.x0, s_mbox.y0, s_mbox.x1, s_mbox.y1 };
    }
    return true;
}

void obk_home_idle_text_before(lv_obj_t *canvas, const obk_home_idle_text_t *t)
{
    s_t0 = esp_timer_get_time();
    s_inv = (box_t){ 1, 0, 0, -1 };
    s_minv = (box_t){ 1, 0, 0, -1 };
    s_st = (obk_home_idle_stats_t){ 0 };
    if (s_i == NULL) {
        return;
    }
    memset(&s_i->want, 0, sizeof s_i->want);
    memset(&s_i->mwant, 0, sizeof s_i->mwant);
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
    if (t->low_pct >= 0 && t->opa > 0) {
        s_i->mwant = (mark_t){ .on = true, .pct = (int16_t)(t->low_pct > 100 ? 100 : t->low_pct), .opa = t->opa,
                               .dx = (int16_t)t->dx, .dy = (int16_t)t->dy };
    }

    /* Put back what the old text and mark covered, before the rings: unless
     * nothing about them changes. */
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (buf == NULL || buf->data == NULL) {
        return;
    }
    uint16_t *px = (uint16_t *)buf->data;
    const int32_t stride = (int32_t)(buf->header.stride / sizeof(uint16_t));
    if (s_drawn && memcmp(&s_i->want, &s_i->shown, sizeof s_i->want) != 0) {
        s_st.px += restore_rows(s_i->save, px, stride, &s_box, 0, s_h - 1);
        inv_add(&s_inv, &s_box);
        s_drawn = false;
    }
    if (s_mdrawn && !mark_eq(&s_i->mwant, &s_i->mshown)) {
        s_st.px += restore_rows(s_i->msave, px, stride, &s_mbox, 0, s_h - 1);
        inv_add(&s_minv, &s_mbox);
        s_mdrawn = false;
    }
}

/* A box drawn over the field whose rows the field redrew (the glow's stripe,
 * or the whole panel): put back the rest, and say it is to be drawn again. */
static bool redrawn_under(const uint16_t *save, uint16_t *px, int32_t stride, const box_t *b, box_t *inv)
{
    if (!obk_home_rows_redrawn(b->y0, b->y1)) {
        return false;
    }
    for (int y = b->y0; y <= b->y1; y++) {
        if (!obk_home_rows_redrawn(y, y)) {
            s_st.px += restore_rows(save, px, stride, b, y, y);
        }
    }
    inv_add(inv, b);
    return true;
}

static void invalidate(lv_obj_t *canvas, const box_t *b)
{
    if (b->x0 <= b->x1) {
        const lv_area_t a = { b->x0, b->y0, b->x1, b->y1 };
        lv_obj_invalidate_area(canvas, &a);
        s_st.inv_px += (uint32_t)((a.x2 - a.x1 + 1) * (a.y2 - a.y1 + 1));
        s_st.areas++;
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
    if (s_drawn && redrawn_under(s_i->save, px, stride, &s_box, &s_inv)) {
        s_drawn = false;
    }
    if (s_mdrawn && redrawn_under(s_i->msave, px, stride, &s_mbox, &s_minv)) {
        s_mdrawn = false;
    }
    if (!s_drawn && s_i->want.opa > 0 && s_i->want.digits[0] != '\0') {
        line_t ls[LINES];
        const int n = layout(&s_i->want, ls);
        box_t b;
        if (cover(ls, n, &b)) {
            save_box(s_i->save, px, stride, &b);
            for (int i = 0; i < n; i++) {
                s_st.px += draw_line(px, stride, &ls[i], &b);
            }
            s_box = b;
            s_i->shown = s_i->want;
            s_drawn = true;
            inv_add(&s_inv, &b);
        }
    }
    if (!s_mdrawn && s_i->mwant.on) {
        mark_place_t mp;
        mark_layout(&s_i->mwant, &mp);
        box_t b;
        if (mark_cover(&mp, &b)) {
            save_box(s_i->msave, px, stride, &b);
            s_st.px += mark_draw(px, stride, &s_i->mwant, &mp, &b);
            s_mbox = b;
            s_i->mshown = s_i->mwant;
            s_mdrawn = true;
            inv_add(&s_minv, &b);
        }
    }
    /* Each its own area: the two are a hundred rows apart. */
    invalidate(canvas, &s_inv);
    invalidate(canvas, &s_minv);
    s_st.us = (uint32_t)(esp_timer_get_time() - s_t0);
}

void obk_home_idle_text_last_stats(obk_home_idle_stats_t *s)
{
    if (s != NULL) {
        *s = s_st;
    }
}
