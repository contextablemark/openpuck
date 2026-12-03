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
#include "sdkconfig.h"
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

#if CONFIG_OPENBOT_HOME_STOPWATCH
#define LINES 4 /* the stopwatch's digits, centiseconds, line and lap */
#else
#define LINES 3
#endif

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

#if CONFIG_OPENBOT_HOME_STOPWATCH
/* The stopwatch's column and buttons, ui_clock.c's: the digits' centre and
 * the line's under the panel's, the buttons' centres and radius. The line is
 * FONT_PANEL_S, as the alarm line is, with the stock line's letter spacing,
 * and "LAP n" and its time either side of a dot. */
#define SW_TIME_DY PX(-10)
#define SW_LINE_DY PX(29)
#define SW_LINE_SPACE PX(2)
#define SW_LAP_GAP PX(18)
#define SW_DOT_R PXF(1.5f)
#define SW_BTN_DX PX(35)
#define SW_BTN_DY PX(143)
#define SW_BTN_R PXF(25.0f)
/* The buttons' copy-aside: both discs and a pixel round them (about 122 x 52). */
#define BTN_W PX(140)
#define BTN_H PX(60)
#endif

typedef struct {
    int16_t x0, y0, x1, y1;
} box_t;

/* What a frame shows. Zeroed before it is filled, so two compare whole. */
typedef struct {
    char digits[8], ampm[4], next[32];
#if CONFIG_OPENBOT_HOME_STOPWATCH
    bool sw; /* the stopwatch's centre, in place of the three above */
    char big[12], small[8], line[12], lap[16];
#endif
    uint32_t ink, hint;
    uint8_t opa;
    int16_t dx, dy;
} shown_t;

typedef struct {
    const lv_font_t *f;
    const char *s;
    int space;
    int tab; /* digits each in a cell this wide, centred in it, and no kerning (0: as the font spaces them) */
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

#if CONFIG_OPENBOT_HOME_STOPWATCH
/* What the stopwatch's buttons show. Compared field by field, as the mark. */
typedef struct {
    bool on, running;
    uint32_t lbg, link, rbg, rink;
    uint8_t opa;
    int16_t dx, dy;
} btn_t;

static bool btn_eq(const btn_t *a, const btn_t *b)
{
    return a->on == b->on && a->running == b->running && a->lbg == b->lbg && a->link == b->link &&
           a->rbg == b->rbg && a->rink == b->rink && a->opa == b->opa && a->dx == b->dx && a->dy == b->dy;
}
#endif

/* PSRAM, with the pixels: the two texts are 120 bytes internal RAM need not
 * hold. */
typedef struct {
    shown_t want;  /* this frame's */
    shown_t shown; /* on the canvas, over s_box, while s_drawn */
    mark_t mwant, mshown; /* the same for the mark, over s_mbox, while s_mdrawn */
    uint16_t msave[MARK_W * MARK_H];
#if CONFIG_OPENBOT_HOME_STOPWATCH
    btn_t bwant, bshown; /* the same for the stopwatch's buttons, over s_bbox, while s_bdrawn */
    uint16_t bsave[BTN_W * BTN_H];
#endif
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
#if CONFIG_OPENBOT_HOME_STOPWATCH
static bool s_bdrawn;  /* and for the stopwatch's buttons */
static box_t s_bbox;
static box_t s_binv;
#endif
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

/* The pen's advance for ch (glyph g), and in *shift how far right of the pen
 * its glyph sits: with tab, a digit is centred in a cell tab wide. */
static int advance(int tab, unsigned char ch, const lv_font_glyph_dsc_t *g, int *shift)
{
    if (tab > 0 && ch >= '0' && ch <= '9') {
        *shift = (tab - (int)g->adv_w) / 2;
        return tab;
    }
    *shift = 0;
    return g->adv_w;
}

static int text_width_tab(const lv_font_t *f, const char *s, int space, int tab)
{
    int w = 0, n = 0;
    for (const char *p = s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(f, &g, (unsigned char)p[0], tab > 0 ? 0 : (unsigned char)p[1])) {
            int shift;
            w += advance(tab, (unsigned char)p[0], &g, &shift);
            n++;
        }
    }
    return n > 0 ? w + space * (n - 1) : 0;
}

static int text_width(const lv_font_t *f, const char *s, int space)
{
    return text_width_tab(f, s, space, 0);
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
static void place_by(line_t *l, int cx, int cy, unsigned char ch)
{
    int top, bottom;
    ink_rows(l->f, ch, &top, &bottom);
    l->pen_x = cx - text_width_tab(l->f, l->s, l->space, l->tab) / 2;
    l->top = cy - (top + bottom) / 2;
}

static void place(line_t *l, int cx, int cy)
{
    place_by(l, cx, cy, (unsigned char)l->s[0]);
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

#if CONFIG_OPENBOT_HOME_STOPWATCH
/* The widest digit's advance in f: the cell each of the stopwatch's digits
 * sits in, so the time holds still as it counts (the font's digits are not
 * all as wide, and a line centred on its own width would shift with them). */
static int digit_cell(const lv_font_t *f)
{
    int w = 0;
    for (unsigned char ch = '0'; ch <= '9'; ch++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(f, &g, ch, 0) && (int)g.adv_w > w) {
            w = g.adv_w;
        }
    }
    return w;
}

/* The stopwatch's lines, placed (and, with a lap, the dot between "LAP n"
 * and its time); returns how many. The digits and the centiseconds are each
 * placed by the ink of a '0', so the two share the digits' ink bottom as
 * ui_clock.c means them to; their digits are fixed-width (digit_cell). */
static int layout_sw(const shown_t *k, line_t out[LINES], float *dot_x, float *dot_y)
{
    const int cx = s_w / 2 + k->dx, cy = s_h / 2 + k->dy;
    const int tb = digit_cell(FONT_CLOCK_DIGITS), ts = digit_cell(FONT_PANEL_M);
    const int wb = text_width_tab(FONT_CLOCK_DIGITS, k->big, 0, tb);
    const int ws = k->small[0] ? text_width_tab(FONT_PANEL_M, k->small, 0, ts) : 0;
    const int x0 = cx - (wb + ws) / 2, time_cy = cy + SW_TIME_DY;
    int bt, bb, st, sb;
    ink_rows(FONT_CLOCK_DIGITS, '0', &bt, &bb);
    ink_rows(FONT_PANEL_M, '0', &st, &sb);
    const int ink_bottom = time_cy + (bb - bt) / 2, small_cy = ink_bottom - (sb - st) / 2;
    int n = 0;
    out[n] = (line_t){ .f = FONT_CLOCK_DIGITS, .s = k->big, .tab = tb };
    set_col(&out[n], k->ink, k->opa);
    place_by(&out[n++], x0 + wb / 2, time_cy, '0');
    if (k->small[0]) {
        out[n] = (line_t){ .f = FONT_PANEL_M, .s = k->small, .tab = ts };
        set_col(&out[n], k->ink, k->opa);
        place_by(&out[n++], x0 + wb + ws / 2, small_cy, '0');
    }
    const int line_cy = cy + SW_LINE_DY;
    *dot_x = -1.0f;
    if (k->lap[0]) {
        const int wl = text_width(FONT_PANEL_S, k->line, SW_LINE_SPACE);
        const int wr = text_width(FONT_PANEL_S, k->lap, SW_LINE_SPACE);
        const int lx0 = cx - (wl + SW_LAP_GAP + wr) / 2;
        out[n] = (line_t){ .f = FONT_PANEL_S, .s = k->line, .space = SW_LINE_SPACE };
        set_col(&out[n], k->hint, k->opa);
        place(&out[n++], lx0 + wl / 2, line_cy);
        out[n] = (line_t){ .f = FONT_PANEL_S, .s = k->lap, .space = SW_LINE_SPACE };
        set_col(&out[n], k->hint, k->opa);
        place(&out[n++], lx0 + wl + SW_LAP_GAP + wr / 2, line_cy);
        *dot_x = (float)(lx0 + wl + SW_LAP_GAP / 2);
        *dot_y = (float)line_cy + 0.5f;
    } else if (k->line[0]) {
        out[n] = (line_t){ .f = FONT_PANEL_S, .s = k->line, .space = SW_LINE_SPACE };
        set_col(&out[n], k->hint, k->opa);
        place(&out[n++], cx, line_cy);
    }
    return n;
}
#endif

/* k's lines, placed; returns how many. */
static int layout(const shown_t *k, line_t out[LINES])
{
#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (k->sw) {
        float dx, dy;
        return layout_sw(k, out, &dx, &dy);
    }
#endif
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
            if (!lv_font_get_glyph_dsc(l->f, &g, (unsigned char)p[0], l->tab > 0 ? 0 : (unsigned char)p[1])) {
                continue;
            }
            int shift;
            const int adv = advance(l->tab, (unsigned char)p[0], &g, &shift);
            if (g.box_w > 0 && g.box_h > 0) {
                int gx, gy;
                glyph_at(l, &g, x + shift, &gx, &gy);
                x0 = gx < x0 ? gx : x0;
                y0 = gy < y0 ? gy : y0;
                x1 = gx + g.box_w - 1 > x1 ? gx + g.box_w - 1 : x1;
                y1 = gy + g.box_h - 1 > y1 ? gy + g.box_h - 1 : y1;
            }
            x += adv + l->space;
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
        if (!lv_font_get_glyph_dsc(l->f, &g, (unsigned char)p[0], l->tab > 0 ? 0 : (unsigned char)p[1])) {
            continue;
        }
        int shift;
        const int adv = advance(l->tab, (unsigned char)p[0], &g, &shift);
        const uint8_t *bits = glyph_bits(l->f, &g);
        if (bits != NULL) {
            int gx, gy;
            glyph_at(l, &g, x + shift, &gx, &gy);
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
        x += adv + l->space;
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

#if CONFIG_OPENBOT_HOME_STOPWATCH
/* ---------------- the stopwatch's buttons ---------------- */

/* Distance from p to the segment a-b. */
static float seg_dist(float px, float py, float ax, float ay, float bx, float by)
{
    const float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float t = (vx * wx + vy * wy) / (vx * vx + vy * vy);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    const float ex = wx - vx * t, ey = wy - vy * t;
    return sqrtf(ex * ex + ey * ey);
}

/* Signed distance to the triangle a, b, c (inside negative). */
static float tri_sdf(float px, float py, const float t[6])
{
    float d = 1e9f, s = 1.0f;
    for (int i = 0, j = 2; i < 3; j = i++) {
        const float ax = t[i * 2], ay = t[i * 2 + 1], bx = t[j * 2], by = t[j * 2 + 1];
        d = fminf(d, seg_dist(px, py, ax, ay, bx, by));
        /* A crossing test for inside. */
        if (((ay > py) != (by > py)) && (px < (bx - ax) * (py - ay) / (by - ay) + ax)) {
            s = -s;
        }
    }
    return s * d;
}

/*
 * Signed distance from (x, y), relative to a button's centre, to its icon:
 * ui_panel.c's strokes for the stopwatch (3 px lines with round ends, the
 * reset arrow's arc, the filled play triangle), as shapes, so the icon is
 * drawn into the canvas straight, as the text is. LVGL's angles: 0 at three
 * o'clock, clockwise.
 */
static float icon_sdf(float x, float y, int which)
{
    const float hw = PXF(1.5f); /* half of the strokes' 3 px */
    float d = 1e9f;
    switch (which) {
    case 0: /* the lap flag */
        d = fminf(d, seg_dist(x, y, PXF(-6), PXF(-9), PXF(-6), PXF(9)));
        d = fminf(d, seg_dist(x, y, PXF(-6), PXF(-8), PXF(7), PXF(-4)));
        d = fminf(d, seg_dist(x, y, PXF(7), PXF(-4), PXF(-6), PXF(0)));
        return d - hw;
    case 1: { /* reset: an arc of radius 8 from 270 round to 180, its head at the end */
        const float r = PXF(8);
        float a = atan2f(y, x) * (180.0f / 3.14159265f);
        a = a < 0.0f ? a + 360.0f : a;
        const float from_start = fmodf(a - 270.0f + 360.0f, 360.0f);
        if (from_start <= 270.0f) {
            d = fabsf(sqrtf(x * x + y * y) - r);
        } else {
            d = fminf(sqrtf(x * x + (y + r) * (y + r)), sqrtf((x + r) * (x + r) + y * y));
        }
        d = fminf(d, seg_dist(x, y, -r, 0.0f, PXF(-11), PXF(-4)));
        d = fminf(d, seg_dist(x, y, -r, 0.0f, PXF(-4), PXF(-3)));
        return d - hw;
    }
    case 2: { /* play, filled */
        const float t[6] = { PXF(-5), PXF(-8), PXF(-5), PXF(8), PXF(8), PXF(0) };
        return tri_sdf(x, y, t);
    }
    default: /* pause */
        d = fminf(d, seg_dist(x, y, PXF(-4), PXF(-7), PXF(-4), PXF(7)));
        d = fminf(d, seg_dist(x, y, PXF(4), PXF(-7), PXF(4), PXF(7)));
        return d - hw;
    }
}

static void btn_centres(const btn_t *b, float *lx, float *rx, float *y)
{
    const float cx = (float)(s_w / 2 + b->dx), cy = (float)(s_h / 2 + b->dy);
    *lx = cx - SW_BTN_DX;
    *rx = cx + SW_BTN_DX;
    *y = cy + SW_BTN_DY;
}

static bool btn_cover(const btn_t *b, box_t *out)
{
    float lx, rx, y;
    btn_centres(b, &lx, &rx, &y);
    int x0 = (int)floorf(lx - SW_BTN_R) - 1, y0 = (int)floorf(y - SW_BTN_R) - 1;
    int x1 = (int)ceilf(rx + SW_BTN_R) + 1, y1 = (int)ceilf(y + SW_BTN_R) + 1;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > s_w - 1 ? s_w - 1 : x1;
    y1 = y1 > s_h - 1 ? s_h - 1 : y1;
    x1 = x1 - x0 + 1 > BTN_W ? x0 + BTN_W - 1 : x1;
    y1 = y1 - y0 + 1 > BTN_H ? y0 + BTN_H - 1 : y1;
    *out = (box_t){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
    return x0 <= x1 && y0 <= y1;
}

/* An anti-aliased disc at (x, y), inside clip only. Returns the pixels written. */
static uint32_t disc_draw(uint16_t *px, int32_t stride, const box_t *clip, float x, float y, float r, uint32_t rgb,
                          uint8_t opa)
{
    uint32_t n = 0;
    for (int yy = (int)floorf(y - r) - 1; yy <= (int)ceilf(y + r) + 1; yy++) {
        for (int xx = (int)floorf(x - r) - 1; xx <= (int)ceilf(x + r) + 1; xx++) {
            if (xx < clip->x0 || xx > clip->x1 || yy < clip->y0 || yy > clip->y1) {
                continue;
            }
            const float dx = (float)xx + 0.5f - x, dy = (float)yy + 0.5f - y;
            const float c = panel_coverage(sqrtf(dx * dx + dy * dy) - r);
            const uint32_t a8 = c <= 0.0f ? 0 : c >= 1.0f ? 255 : (uint32_t)(c * 255.0f + 0.5f);
            const uint32_t a = (a8 * opa + 127) / 255;
            if (a > 0) {
                uint16_t *o = &px[(size_t)yy * stride + xx];
                *o = blend565(*o, rgb, a);
                n++;
            }
        }
    }
    return n;
}

/* An icon (icon_sdf's which) centred on (x, y), inside clip only. */
static uint32_t icon_draw(uint16_t *px, int32_t stride, const box_t *clip, float x, float y, int which, uint32_t rgb,
                          uint8_t opa)
{
    uint32_t n = 0;
    const int reach = PX(14);
    for (int yy = (int)floorf(y) - reach; yy <= (int)ceilf(y) + reach; yy++) {
        for (int xx = (int)floorf(x) - reach; xx <= (int)ceilf(x) + reach; xx++) {
            if (xx < clip->x0 || xx > clip->x1 || yy < clip->y0 || yy > clip->y1) {
                continue;
            }
            const float c = panel_coverage(icon_sdf((float)xx + 0.5f - x, (float)yy + 0.5f - y, which));
            const uint32_t a8 = c <= 0.0f ? 0 : c >= 1.0f ? 255 : (uint32_t)(c * 255.0f + 0.5f);
            const uint32_t a = (a8 * opa + 127) / 255;
            if (a > 0) {
                uint16_t *o = &px[(size_t)yy * stride + xx];
                *o = blend565(*o, rgb, a);
                n++;
            }
        }
    }
    return n;
}

/* The two buttons, as ui_clock.c's stopwatch draws them: the dark one on the
 * left (the flag while running, else reset), the white one on the right
 * (pause while running, else play). */
static uint32_t btn_draw(uint16_t *px, int32_t stride, const btn_t *b, const box_t *clip)
{
    float lx, rx, y;
    btn_centres(b, &lx, &rx, &y);
    uint32_t n = disc_draw(px, stride, clip, lx, y, SW_BTN_R, b->lbg, b->opa);
    n += disc_draw(px, stride, clip, rx, y, SW_BTN_R, b->rbg, b->opa);
    n += icon_draw(px, stride, clip, lx, y, b->running ? 0 : 1, b->link, b->opa);
    n += icon_draw(px, stride, clip, rx, y, b->running ? 3 : 2, b->rink, b->opa);
    return n;
}

bool obk_home_sw_fits(void)
{
    /* The buttons' far edges, a pixel for the coverage ramp, and the drift's
     * 3 px each way (the rings' fractional, the buttons' whole). */
    const float reach = sqrtf((float)(SW_BTN_DX * SW_BTN_DX + SW_BTN_DY * SW_BTN_DY)) + SW_BTN_R + 1.0f +
                        PXF(3.0f) * 1.41421356f;
    return reach < obk_home_clear_radius();
}

bool obk_home_idle_buttons_box(lv_area_t *a)
{
    if (!s_bdrawn) {
        return false;
    }
    if (a != NULL) {
        *a = (lv_area_t){ s_bbox.x0, s_bbox.y0, s_bbox.x1, s_bbox.y1 };
    }
    return true;
}
#endif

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
#if CONFIG_OPENBOT_HOME_STOPWATCH
    s_bdrawn = false;
    if (s_i != NULL) {
        memset(&s_i->bwant, 0, sizeof s_i->bwant);
    }
    s_binv = (box_t){ 1, 0, 0, -1 };
#endif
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
#if CONFIG_OPENBOT_HOME_STOPWATCH
    s_binv = (box_t){ 1, 0, 0, -1 };
#endif
    s_st = (obk_home_idle_stats_t){ 0 };
    if (s_i == NULL) {
        return;
    }
    memset(&s_i->want, 0, sizeof s_i->want);
    memset(&s_i->mwant, 0, sizeof s_i->mwant);
#if CONFIG_OPENBOT_HOME_STOPWATCH
    memset(&s_i->bwant, 0, sizeof s_i->bwant);
#endif
    if (t == NULL) {
        return;
    }
#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (t->sw != NULL) {
        const obk_home_sw_view_t *v = t->sw;
        s_i->want.sw = true;
        strlcpy(s_i->want.big, v->big ? v->big : "", sizeof s_i->want.big);
        strlcpy(s_i->want.small, v->small ? v->small : "", sizeof s_i->want.small);
        strlcpy(s_i->want.line, v->line ? v->line : "", sizeof s_i->want.line);
        strlcpy(s_i->want.lap, v->lap ? v->lap : "", sizeof s_i->want.lap);
        if (t->opa > 0) {
            s_i->bwant = (btn_t){ .on = true, .running = v->running, .lbg = v->left_bg & 0xFFFFFFu,
                                  .link = v->left_ink & 0xFFFFFFu, .rbg = v->right_bg & 0xFFFFFFu,
                                  .rink = v->right_ink & 0xFFFFFFu, .opa = t->opa, .dx = (int16_t)t->dx,
                                  .dy = (int16_t)t->dy };
        }
    } else
#endif
    {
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
#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (s_bdrawn && !btn_eq(&s_i->bwant, &s_i->bshown)) {
        s_st.px += restore_rows(s_i->bsave, px, stride, &s_bbox, 0, s_h - 1);
        inv_add(&s_binv, &s_bbox);
        s_bdrawn = false;
    }
#endif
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
#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (s_bdrawn && redrawn_under(s_i->bsave, px, stride, &s_bbox, &s_binv)) {
        s_bdrawn = false;
    }
    const bool has_text = s_i->want.sw ? s_i->want.big[0] != '\0' : s_i->want.digits[0] != '\0';
#else
    const bool has_text = s_i->want.digits[0] != '\0';
#endif
    if (!s_drawn && s_i->want.opa > 0 && has_text) {
        line_t ls[LINES];
        float dot_x = -1.0f, dot_y = 0.0f;
#if CONFIG_OPENBOT_HOME_STOPWATCH
        const int n = s_i->want.sw ? layout_sw(&s_i->want, ls, &dot_x, &dot_y) : layout(&s_i->want, ls);
#else
        const int n = layout(&s_i->want, ls);
#endif
        box_t b;
        if (cover(ls, n, &b)) {
            save_box(s_i->save, px, stride, &b);
            for (int i = 0; i < n; i++) {
                s_st.px += draw_line(px, stride, &ls[i], &b);
            }
#if CONFIG_OPENBOT_HOME_STOPWATCH
            if (dot_x >= 0.0f) {
                s_st.px += disc_draw(px, stride, &b, dot_x, dot_y, SW_DOT_R, s_i->want.hint, s_i->want.opa);
            }
#else
            (void)dot_x;
            (void)dot_y;
#endif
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
#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (!s_bdrawn && s_i->bwant.on) {
        box_t b;
        if (btn_cover(&s_i->bwant, &b)) {
            save_box(s_i->bsave, px, stride, &b);
            s_st.px += btn_draw(px, stride, &s_i->bwant, &b);
            s_bbox = b;
            s_i->bshown = s_i->bwant;
            s_bdrawn = true;
            inv_add(&s_binv, &b);
        }
    }
#endif
    /* Each its own area: they are a hundred rows apart. */
    invalidate(canvas, &s_inv);
    invalidate(canvas, &s_minv);
#if CONFIG_OPENBOT_HOME_STOPWATCH
    invalidate(canvas, &s_binv);
#endif
    s_st.us = (uint32_t)(esp_timer_get_time() - s_t0);
}

void obk_home_idle_text_last_stats(obk_home_idle_stats_t *s)
{
    if (s != NULL) {
        *s = s_st;
    }
}
