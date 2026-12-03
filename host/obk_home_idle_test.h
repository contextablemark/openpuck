/*
 * The openbot_home idle clock on the host, included by obk_home_face_test.c
 * (it shares that file's frame clock, render context and checks):
 *
 *   fade      straight from the face, the rings carry on (clock, rotation)
 *             and dim to OPENBOT_HOME_IDLE_GAIN_PCT over 1.5 s on a
 *             smoothstep while the time fades in; the first frame is drawn
 *             whole and nothing of the face's frame is left; at the build's
 *             frame period (100 ms, and 200 in a build of its own) the fade
 *             and the rings run in real time, through a frame up to twice
 *             late, and a stall is held to twice the period
 *   render    the rings against the float reference (host/obk_home_ref.c) at
 *             the idle gain and the drifted centre, within the parity
 *             tolerances; the time against its own float reference (the
 *             stock clock's column laid out again here, each glyph's 4 bpp
 *             coverage blended in float over the field) within one RGB565
 *             step, in the caption's colour for the tint
 *   battery   the low-battery mark: nothing at a good charge, or low while
 *             charging, or before a reading; low and not charging, the stock
 *             row's battery and percentage in its red, where the stock row
 *             sits, against a float reference (ui_clock.c's rounded boxes
 *             and coverage, the glyphs); redrawn only when it comes, goes or
 *             its percentage moves, its own area, nothing of it left after
 *   minute    the same minute redraws nothing of the time; a new minute
 *             redraws only the time's box (and the dots'), nothing left of
 *             the old digits, every changed pixel invalidated; and so for a
 *             narrower time, 24-hour with the next alarm, the alarm going,
 *             a pixel of drift and a new colour
 *   wake      back to a session: the time gone, the frame drawn whole at
 *             full gain on the panel's centre, and the intro replayed;
 *             woken by a touch with no session, no intro
 *   others    over the stopwatch or a ring the clock starts dim, and
 *             nothing of what they painted is left
 *
 * With --golden DIR it writes the idle frames host/obk_home.sh pins; with
 * --sheet DIR and --movie TINT, the contact sheet's frames and a 30 fps raw
 * RGB stream of falling asleep and waking.
 */
#include <stdlib.h>

#include "obk_home_idle.h"
#include "obk_home_ref.h"
#include "ui_fonts.h"
#include "ui_tone.h"

#define TINT_FUCHSIA 0xE042FFu
#define TINT_GLASS 0x00B2FFu
#define IDLE_DIM_WANT (1.0f - CONFIG_OPENBOT_HOME_IDLE_GAIN_PCT / 100.0f)
/* The gradient's tolerance against the reference: parity's one step, and a
 * tenth more. These frames are incremental, so with the glow each stripe was
 * drawn at its own frame's clock, up to OPENBOT_HOME_GLOW_STRIPES frames
 * before the one compared (host/obk_home_tool.c's parity compares fresh
 * frames, under one step); the blobs' drift over that is a few hundredths of
 * a step, which had these checks pass or fail by the clock they ran at. */
#define TOL_GLOW 1.1
#define TOL_DOT 2.0
#define TOL_TEXT 1.0

typedef struct {
    int hh, mm;
    bool h12;
    const char *next;
    uint32_t tint;
} idle_want_t;

/* The battery as ui.c reports it, for every idle frame from now. */
typedef struct {
    bool valid, low, charging;
    int pct;
} idle_bat_t;
static idle_bat_t s_bat;

static ui_clock_state_t s_clk;

/* One idle frame dt seconds after the last, showing w. */
static const obk_home_frame_t *iframe(double dt, const idle_want_t *w)
{
    s_now += (int64_t)(dt * 1e6);
    s_clk = (ui_clock_state_t){
        .now_ms = (uint32_t)(s_now / 1000), .hh = w->hh, .mm = w->mm, .h12 = w->h12,
        .next = w->next ? w->next : "", .tint_rgb = w->tint, .bat_valid = s_bat.valid, .bat_low = s_bat.low,
        .bat_charging = s_bat.charging, .bat_percent = s_bat.pct,
        /* What the idle clock must never show, whatever it is. */
        .sig_valid = true, .sig_bars = 3,
    };
    if (!obk_home_idle_frame(&s_clk)) {
        printf("  obk_home_idle_frame refused\n");
        s_fail = 1;
    }
    return obk_home_test_last(NULL);
}

static double turns(const obk_home_rot_t *r)
{
    return (double)r->cells + (double)r->frac;
}

/* The drift as the stock clock has it, from the frame clock. */
static void drift(uint32_t now_ms, float *ox, float *oy)
{
    const uint32_t X = 17u * 60u * 1000u, Y = 23u * 60u * 1000u;
    *ox = 3.0f * sinf(6.2831853f * (float)(now_ms % X) / (float)X);
    *oy = 3.0f * sinf(6.2831853f * (float)(now_ms % Y) / (float)Y);
}

/* ---------------- the time's float reference ---------------- */

/* The status word's ink, lifted CAPTION_WHITE_PCT towards white. */
static uint32_t want_ink(uint32_t tint)
{
    const uint32_t ink = ui_tone_ink(tint);
    uint32_t out = 0;
    for (int s = 16; s >= 0; s -= 8) {
        const double c = (ink >> s) & 0xFF;
        out |= (uint32_t)lround(c + (255.0 - c) * CONFIG_OPENBOT_HOME_CAPTION_WHITE_PCT / 100.0) << s;
    }
    return out;
}

typedef struct {
    const lv_font_t *f;
    char s[32];
    int space;
    int cx, cy;
    uint32_t rgb;
    double opa;
    unsigned char ink_ch; /* placed by this character's ink rows; 0: the first */
    int tab;              /* digits centred in cells this wide; 0: the font's spacing */
} tline_t;

/* A glyph's advance on a tline, and its offset in the cell (tab). */
static int tadv(int tab, unsigned char ch, const lv_font_glyph_dsc_t *g, int *shift)
{
    if (tab > 0 && ch >= '0' && ch <= '9') {
        *shift = (tab - (int)g->adv_w) / 2;
        return tab;
    }
    *shift = 0;
    return g->adv_w;
}

static void ink_rows_of(const lv_font_t *f, unsigned char ch, int *top, int *bottom)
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

/* The stock clock's column (ui_clock.c's paint, in its fonts; the alarm line
 * in FONT_PANEL_S), centred on the panel plus the drift. */
static int want_lines(const idle_want_t *w, int dx, int dy, double opa, tline_t out[3])
{
    const int cx = 233 + dx, cy = 233 + dy;
    const int col_h = w->h12 ? 52 + 2 + 18 : 52, col_top = cy - col_h / 2;
    const int time_cy = col_top + 26, ampm_cy = col_top + 52 + 2 + 9;
    int dt, db;
    ink_rows_of(FONT_CLOCK_DIGITS, '0', &dt, &db);
    const int time_bottom = time_cy + (db - dt) / 2;
    int n = 0;
    out[n] = (tline_t){ .f = FONT_CLOCK_DIGITS, .cx = cx, .cy = time_cy, .rgb = want_ink(w->tint), .opa = opa };
    const int h = w->h12 ? ((w->hh % 12) ? w->hh % 12 : 12) : w->hh;
    snprintf(out[n++].s, sizeof out[0].s, w->h12 ? "%d:%02d" : "%02d:%02d", h, w->mm);
    if (w->h12) {
        out[n] = (tline_t){ .f = FONT_CLOCK_AMPM, .space = 2, .cx = cx, .cy = ampm_cy, .rgb = want_ink(w->tint),
                            .opa = opa * 191.0 / 255.0 };
        snprintf(out[n++].s, sizeof out[0].s, "%s", w->hh < 12 ? "AM" : "PM");
    }
    if (w->next != NULL && w->next[0]) {
        out[n] = (tline_t){ .f = FONT_PANEL_S, .cx = cx, .cy = w->h12 ? ampm_cy + 22 : time_bottom + 16,
                            .rgb = ui_tone_grey(w->tint, UI_HINT_RGB), .opa = opa };
        snprintf(out[n++].s, sizeof out[0].s, "%s", w->next);
    }
    return n;
}

static float s_exp[466 * 466 * 3];

/* ---------------- the low-battery mark's float reference ---------------- */

#define MARK_RED 0xF85044u /* ui_clock.c's COL_LOW */

static int mark_up(void)
{
    return s_bat.valid && s_bat.low && !s_bat.charging;
}

static double rbox_ref(double px, double py, double x0, double y0, double x1, double y1, double rad)
{
    const double hx = (x1 - x0) * 0.5 - rad, hy = (y1 - y0) * 0.5 - rad;
    const double qx = fabs(px - (x0 + x1) * 0.5) - hx, qy = fabs(py - (y0 + y1) * 0.5) - hy;
    const double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    const double in = qx > qy ? qx : qy;
    return sqrt(ox * ox + oy * oy) + (in < 0 ? in : 0) - rad;
}

/* A rounded box as ui_clock.c's box() covers it, blended in float into s_exp. */
static void box_ref(double x0, double y0, double x1, double y1, double rad, double border, double opa)
{
    const double C[3] = { ((MARK_RED >> 16) & 0xFF) * 31.0 / 255.0, ((MARK_RED >> 8) & 0xFF) * 63.0 / 255.0,
                          (MARK_RED & 0xFF) * 31.0 / 255.0 };
    for (int y = (int)floor(y0) - 1; y <= (int)ceil(y1); y++) {
        for (int x = (int)floor(x0) - 1; x <= (int)ceil(x1); x++) {
            double d = rbox_ref(x + 0.5, y + 0.5, x0, y0, x1, y1, rad);
            if (border > 0) {
                d = fabs(d + border * 0.5) - border * 0.5;
            }
            const double cov = 0.5 - d < 0 ? 0 : 0.5 - d > 1 ? 1 : 0.5 - d;
            float *e = &s_exp[(y * 466 + x) * 3];
            for (int ch = 0; ch < 3; ch++) {
                e[ch] = (float)(e[ch] + (C[ch] - e[ch]) * cov * opa / 255.0);
            }
        }
    }
}

static int text_w(const lv_font_t *f, const char *s)
{
    int width = 0;
    for (const char *p = s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
            width += g.adv_w;
        }
    }
    return width;
}

/* Where the mark's row starts: the stock row's place (ui_clock.c: the row
 * centred, its top 104 px down, on the drift), inside the rings' clear
 * radius should they reach it (R 179 has them 180 px out; at R 120, 123). */
static void mark_geom(int dx, int dy, double *x, double *top, char pct[8], int *pct_w)
{
    snprintf(pct, 8, "%d%%", s_bat.pct);
    *pct_w = text_w(FONT_PANEL_S, pct);
    const double width = 24 + 2 + 2 + 10 + *pct_w;
    *x = 233 + dx - width * 0.5;
    *top = 104 + dy;
    const double r0 = CONFIG_OPENBOT_HOME_R_PX, ds = r0 / 200.0 * CONFIG_OPENBOT_HOME_DOT_SCALE_PCT / 100.0;
    const double clear = r0 * 1.03 * 1.08 * 0.96 - 0.006 * r0 * 1.03 - 3.5 * ds - 2.0, hw = width * 0.5 + 1;
    const double lift = sqrt(clear * clear - hw * hw);
    *top = *top < 233 + dy - lift ? 233 + dy - lift : *top;
}

/* The mark's shapes into s_exp; its percentage as a text line for want_lines. */
static int mark_ref(int dx, int dy, double opa, tline_t *line)
{
    if (!mark_up()) {
        return 0;
    }
    double x, top;
    char pct[8];
    int pct_w;
    mark_geom(dx, dy, &x, &top, pct, &pct_w);
    const double mid = top + 10, by = mid - 6;
    box_ref(x, by, x + 24, by + 12, 3, 2, opa);
    const double fw = 18.0 * s_bat.pct / 100.0;
    if (fw > 0) {
        box_ref(x + 3, by + 3, x + 3 + fw, by + 3 + 6, 1, 0, opa);
    }
    box_ref(x + 26, mid - 2.5, x + 28, mid + 2.5, 1, 0, opa);
    *line = (tline_t){ .f = FONT_PANEL_S, .cx = (int)(x + 28 + 10 + pct_w * 0.5), .cy = (int)mid, .rgb = MARK_RED,
                       .opa = opa };
    snprintf(line->s, sizeof line->s, "%s", pct);
    return 1;
}

/* Line l's glyphs, 4 bpp coverage in float, over s_exp; ink grows to their box. */
static void tline_blend(const tline_t *l, lv_area_t *ink)
{
    const lv_font_fmt_txt_dsc_t *fd = l->f->dsc;
    int width = 0, chars = 0;
    for (const char *p = l->s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(l->f, &g, (unsigned char)p[0], l->tab > 0 ? 0 : (unsigned char)p[1])) {
            int shift;
            width += tadv(l->tab, (unsigned char)p[0], &g, &shift);
            chars++;
        }
    }
    width += chars > 0 ? l->space * (chars - 1) : 0;
    int top, bottom;
    ink_rows_of(l->f, l->ink_ch ? l->ink_ch : (unsigned char)l->s[0], &top, &bottom);
    int x = l->cx - width / 2;
    const int y_line = l->cy - (top + bottom) / 2;
    const double C[3] = { ((l->rgb >> 16) & 0xFF) * 31.0 / 255.0, ((l->rgb >> 8) & 0xFF) * 63.0 / 255.0,
                          (l->rgb & 0xFF) * 31.0 / 255.0 };
    for (const char *p = l->s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (!lv_font_get_glyph_dsc(l->f, &g, (unsigned char)p[0], l->tab > 0 ? 0 : (unsigned char)p[1])) {
            continue;
        }
        int shift;
        const int adv = tadv(l->tab, (unsigned char)p[0], &g, &shift);
        const uint8_t *bits = &fd->glyph_bitmap[fd->glyph_dsc[g.gid.index].bitmap_index];
        const int gx = x + shift + g.ofs_x, gy = y_line + (l->f->line_height - l->f->base_line) - g.box_h - g.ofs_y;
        for (int r = 0; r < g.box_h; r++) {
            for (int c = 0; c < g.box_w; c++) {
                const int bit = r * g.box_w + c;
                const int a4 = (bit & 1) ? bits[bit >> 1] & 0x0F : bits[bit >> 1] >> 4;
                const int px = gx + c, py = gy + r;
                if (a4 == 0 || px < 0 || py < 0 || px >= 466 || py >= 466) {
                    continue;
                }
                ink->x1 = px < ink->x1 ? px : ink->x1;
                ink->y1 = py < ink->y1 ? py : ink->y1;
                ink->x2 = px > ink->x2 ? px : ink->x2;
                ink->y2 = py > ink->y2 ? py : ink->y2;
                const double a = a4 / 15.0 * l->opa / 255.0;
                float *e = &s_exp[(py * 466 + px) * 3];
                for (int ch = 0; ch < 3; ch++) {
                    e[ch] = (float)(e[ch] + (C[ch] - e[ch]) * a);
                }
            }
        }
        x += adv + l->space;
    }
}

/*
 * The canvas against the field with w's text laid over it in float: the
 * worst RGB565 channel error anywhere, and the ink's box (the pixels any
 * glyph covers). opa is the text's, 0..255.
 */
static double text_vs_ref(lv_obj_t *canvas, const idle_want_t *w, int dx, int dy, double opa, lv_area_t *ink,
                          lv_area_t *mark_ink)
{
    const uint16_t *base = field_want();
    for (int i = 0; i < 466 * 466; i++) {
        s_exp[i * 3 + 0] = (float)(base[i] >> 11);
        s_exp[i * 3 + 1] = (float)((base[i] >> 5) & 0x3F);
        s_exp[i * 3 + 2] = (float)(base[i] & 0x1F);
    }
    tline_t ls[4];
    const int n_time = want_lines(w, dx, dy, opa, ls);
    const int n = n_time + mark_ref(dx, dy, opa, &ls[n_time]);
    *ink = (lv_area_t){ 466, 466, -1, -1 };
    *mark_ink = (lv_area_t){ 466, 466, -1, -1 };
    for (int i = 0; i < n; i++) {
        if (i == n_time) {
            ink = mark_ink; /* the percentage's ink is the mark's */
        }
        tline_blend(&ls[i], ink);
    }
    const uint16_t *dev = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    double worst = 0;
    for (int i = 0; i < 466 * 466; i++) {
        const int d[3] = { dev[i] >> 11, (dev[i] >> 5) & 0x3F, dev[i] & 0x1F };
        for (int ch = 0; ch < 3; ch++) {
            const double e = fabs(d[ch] - s_exp[i * 3 + ch]);
            worst = e > worst ? e : worst;
        }
    }
    return worst;
}

/* ---------------- the rings against the reference ---------------- */

/*
 * The canvas's rings against the float reference at what the face last drew
 * (its rotation, dim and drift), on the glass and outside skip: the worst
 * gradient and dot errors in RGB565 steps (parity's tolerances: under one,
 * and two). Returns whether both pass.
 */
static int rings_vs_ref(lv_obj_t *canvas, const obk_home_frame_t *f, const lv_area_t *skip, double *g_max,
                        double *d_max)
{
    static float full[466 * 466 * 4], bare[466 * 466 * 4];
    ref_params_t p = { 0 };
    p.w = p.h = 466;
    p.cx = p.cy = 233.0f;
    p.r0 = CONFIG_OPENBOT_HOME_R_PX;
    p.dot_s = CONFIG_OPENBOT_HOME_R_PX / 200.0f * CONFIG_OPENBOT_HOME_DOT_SCALE_PCT / 100.0f;
    p.t = f->t;
    p.e_glow = f->e_glow;
    p.e_ring = f->e_ring;
    p.intro = f->intro;
    p.rot_given = 1;
    for (int k = 0; k < 3; k++) {
        p.rot[k] = turns(&f->rot[k]) * (6.2831853 / (84 - 10 * k));
    }
    p.glow_gain = CONFIG_OPENBOT_HOME_GLOW_GAIN_PCT / 100.0f;
    p.ring_gain = CONFIG_OPENBOT_HOME_RING_GAIN_PCT / 100.0f * (1.0f - f->dim);
    p.glow = CONFIG_OPENBOT_HOME_GLOW;
    p.ring_dx = f->ox;
    p.ring_dy = f->oy;
    ref_render(&p, full);
    p.ring_gain = 0.0f;
    ref_render(&p, bare);
    const uint16_t *dev = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    *g_max = *d_max = 0;
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            if (!in_glass(x, y) || (skip && x >= skip->x1 && x <= skip->x2 && y >= skip->y1 && y <= skip->y2)) {
                continue;
            }
            const size_t i = (size_t)y * 466 + x;
            const int d[3] = { dev[i] >> 11, (dev[i] >> 5) & 0x3F, dev[i] & 0x1F };
            const double mx[3] = { 31, 63, 31 };
            int is_dot = 0;
            for (int ch = 0; ch < 3; ch++) {
                is_dot |= fabsf(full[i * 4 + ch] - bare[i * 4 + ch]) > 1e-6f;
            }
            for (int ch = 0; ch < 3; ch++) {
                const double ref = full[i * 4 + ch] > 1 ? 1 : full[i * 4 + ch];
                const double e = fabs(d[ch] - ref * mx[ch]);
                double *m = is_dot ? d_max : g_max;
                *m = e > *m ? e : *m;
            }
        }
    }
    return *g_max < TOL_GLOW && *d_max <= TOL_DOT;
}

/* ---------------- incremental frames ---------------- */

static uint16_t s_prev[466 * 466];

static void snap(lv_obj_t *canvas)
{
    memcpy(s_prev, lv_canvas_get_draw_buf(canvas)->data, sizeof s_prev);
    lvgl_fake_reset_invalidations();
}

/* Changed pixels since snap() that no invalidated area covers. */
static int uncovered(lv_obj_t *canvas)
{
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    const lv_area_t *a;
    const int na = lvgl_fake_areas(&a);
    if (lvgl_fake_invalidations() > na) {
        return -1; /* more areas than the fake keeps */
    }
    int n = 0;
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            if (px[y * 466 + x] == s_prev[y * 466 + x]) {
                continue;
            }
            int in = 0;
            for (int i = 0; i < na && !in; i++) {
                in = x >= a[i].x1 && x <= a[i].x2 && y >= a[i].y1 && y <= a[i].y2;
            }
            n += !in;
        }
    }
    return n;
}

static int whole_invalidated(void)
{
    const lv_area_t u = lvgl_fake_union();
    return u.x1 == 0 && u.y1 == 0 && u.x2 == 465 && u.y2 == 465;
}

static int inside(const lv_area_t *in, const lv_area_t *box)
{
    return in->x1 >= box->x1 && in->x2 <= box->x2 && in->y1 >= box->y1 && in->y2 <= box->y2;
}

/* Pixels off the field outside the time's box and the mark's (each if up). */
static int off_field_outside(lv_obj_t *canvas, const lv_area_t *box, const lv_area_t *mbox)
{
    const uint16_t *want = field_want();
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    int n = 0;
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            const lv_area_t p = { x, y, x, y };
            if ((box != NULL && inside(&p, box)) || (mbox != NULL && inside(&p, mbox))) {
                continue;
            }
            n += px[y * 466 + x] != want[y * 466 + x];
        }
    }
    return n;
}

/* The idle frame on the canvas is right: the field alone outside the time's
 * box and the mark's, the time and the mark (or none) to their reference. */
static int idle_right(lv_obj_t *canvas, const idle_want_t *w, double opa, const char *what)
{
    lv_area_t box, mbox, ink, mink;
    const int has = obk_home_idle_text_box(&box), mhas = obk_home_idle_mark_box(&mbox);
    float ox, oy;
    drift(s_clk.now_ms, &ox, &oy);
    const double err = text_vs_ref(canvas, w, (int)lroundf(ox), (int)lroundf(oy), opa, &ink, &mink);
    const int outside = off_field_outside(canvas, has ? &box : NULL, mhas ? &mbox : NULL);
    const int mark_ok = mark_up() && opa > 0 ? mhas && mink.x2 >= 0 && inside(&mink, &mbox) : !mhas;
    const int ok = has && outside == 0 && err <= TOL_TEXT && inside(&ink, &box) && mark_ok;
    char line[160];
    snprintf(line, sizeof line, "%s: field elsewhere, time%s to its reference", what,
             mark_up() ? " and low-battery mark" : "");
    check(ok, line, err, TOL_TEXT);
    if (!ok) {
        printf("    (%d px off the field outside the boxes; box %s, mark %s)\n", outside, has ? "drawn" : "MISSING",
               mhas ? "drawn" : "none");
    }
    return ok;
}

static void idle_tests(lv_obj_t *canvas)
{
    const double dt_face = 1.0 / 15.0, dt = CONFIG_OPENBOT_HOME_IDLE_FRAME_MS / 1000.0;
    idle_want_t w = { 14, 38, true, "", TINT_FUCHSIA };
    s_ctx.frozen = false;
    s_ctx.amp = 0.0f;
    s_ctx.band_low = s_ctx.band_mid = s_ctx.band_high = 0.0f;
    s_ctx.tint_rgb = TINT_FUCHSIA;

    /* A session, then stopped for 2 s, as before sleep (30 s on the device). */
    s_ctx.stopped = false;
    s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
    frames(20, dt_face);
    s_ctx.stopped = true;
    s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;
    const obk_home_frame_t f0 = *frames(30, dt_face);

    printf("idle (falling asleep):\n");
    snap(canvas);
    obk_home_idle_owner(true, false);
    const obk_home_frame_t *f = iframe(dt, &w);
    const double u1 = dt / 1.5, dim1 = IDLE_DIM_WANT * u1 * u1 * (3 - 2 * u1);
    check(f->dim > 0.0f && fabs(f->dim - dim1) < 1e-4, "first frame: the session's gain, barely dimmed", f->dim, dim1);
    const double want_turn = 0.045 * 84 / 6.2831853 * dt;
    check(fabs(turns(&f->rot[0]) - turns(&f0.rot[0]) - want_turn) < 0.02 * want_turn &&
              fabs(f->t - f0.t - dt) < 1e-3,
          "the rings carry on: clock and rotation one frame on", turns(&f->rot[0]) - turns(&f0.rot[0]), want_turn);
    check(whole_invalidated(), "drawn whole, the whole canvas invalidated", whole_invalidated(), 1);
    lv_area_t box;
    float last_dim = f->dim;
    int mono = 1;
    double mid = -1;
    /* At the build's frame period, whatever it is: 0.8 s in, mid-fade, and
     * 1.6 s in, done. */
    const int i_mid = (int)lround(0.8 / dt), i_end = (int)lround(1.6 / dt);
    const obk_home_frame_t fa = *f;
    for (int i = 2; i <= i_end; i++) {
        f = iframe(dt, &w);
        mono &= f->dim >= last_dim;
        last_dim = f->dim;
        if (i == i_mid) {
            mid = f->dim; /* smoothstep(0.8 / 1.5) */
            idle_right(canvas, &w, lround(f->dim / IDLE_DIM_WANT * 255.0), "mid-fade, the time at the fade's opacity");
        }
    }
    const double u = i_mid * dt / 1.5, mid_want = IDLE_DIM_WANT * u * u * (3 - 2 * u);
    char rate[120];
    snprintf(rate, sizeof rate, "the rings dim on a smoothstep over 1.5 s (frames of %d ms)",
             CONFIG_OPENBOT_HOME_IDLE_FRAME_MS);
    check(mono && fabs(mid - mid_want) < 0.004, rate, mid, mid_want);
    check(fabsf(f->dim - IDLE_DIM_WANT) < 1e-6f, "and hold at the idle gain", f->dim, IDLE_DIM_WANT);
    const double spun = turns(&f->rot[0]) - turns(&fa.rot[0]), spun_want = 0.045 * 84 / 6.2831853 * (i_end - 1) * dt;
    snprintf(rate, sizeof rate, "ring 0 turned in real time over those %.1f s", (i_end - 1) * dt);
    check(fabs(spun - spun_want) < 0.02 * spun_want && fabs(f->t - fa.t - (i_end - 1) * dt) < 1e-3, rate, spun,
          spun_want);
    /* A frame late by most of a period (jitter), then one twice late: both
     * in real time; so is one late over a live session, where ui.c keeps the
     * stock 200 ms; one later still is a stall, held to twice the slower of
     * the two periods. */
    const double cap = 2.0 * fmax(dt, 0.2);
    const double LATE[4] = { 1.9 * dt, 2.0 * dt, 1.9 * 0.2, 5.0 * fmax(dt, 0.2) };
    for (int k = 0; k < 4; k++) {
        const obk_home_frame_t fb = *f;
        f = iframe(LATE[k], &w);
        const double step = fmin(LATE[k], cap);
        const double got = turns(&f->rot[0]) - turns(&fb.rot[0]), want_t = 0.045 * 84 / 6.2831853 * step;
        snprintf(rate, sizeof rate, "a frame %.2f s on: the rings %.2f s on", LATE[k], step);
        check(fabs(got - want_t) < 0.02 * want_t, rate, got, want_t);
    }
    check(f->e_ring < 0.01f && f->spec.gain == 0.0f, "energy 0, no spectrum ring", f->e_ring, 0.0);
    idle_right(canvas, &w, 255, "faded in (2:38 PM)");
    double gm, dm;
    obk_home_idle_text_box(&box);
    const int rr = rings_vs_ref(canvas, f, &box, &gm, &dm);
    printf("  rings vs reference (idle gain %d%%, centre %+.2f,%+.2f): gradient max %.3f, dots max %.3f\n",
           CONFIG_OPENBOT_HOME_IDLE_GAIN_PCT, (double)f->ox, (double)f->oy, gm, dm);
    check(rr, "the idle rings within parity's tolerances", dm, TOL_DOT);

    printf("idle (the time):\n");
    obk_home_idle_stats_t is;
    lv_area_t box0;
    obk_home_idle_text_box(&box0);
    snap(canvas);
    iframe(dt, &w);
    obk_home_idle_text_last_stats(&is);
    lv_area_t box1;
    obk_home_idle_text_box(&box1);
    /* (With the glow, unless a stripe was redrawn under it.) */
    const uint32_t under = obk_home_rows_redrawn(box1.y1, box1.y2);
    check(is.areas == under && (under || is.px == 0) && memcmp(&box0, &box1, sizeof box0) == 0,
          "the same minute: the time not touched", is.areas, under);
    check(uncovered(canvas) == 0, "every changed pixel invalidated", uncovered(canvas), 0);

    /* Each a change the time must follow, without leaving the last behind. */
    static const struct {
        const char *what;
        int hh, mm;
        bool h12;
        const char *next;
        uint32_t tint;
        double jump; /* seconds, before the frame */
    } STEPS[] = {
        { "a new minute (2:39 PM)", 14, 39, true, "", TINT_FUCHSIA, 0 },
        { "12:59 PM", 12, 59, true, "", TINT_FUCHSIA, 0 },
        { "narrower: 1:00 PM", 13, 0, true, "", TINT_FUCHSIA, 0 },
        { "24-hour with the next alarm (21:52)", 21, 52, false, "alarm Wed 07:30", TINT_FUCHSIA, 0 },
        { "the alarm line goes", 21, 53, false, "", TINT_FUCHSIA, 0 },
        { "12-hour with an alarm (9:05 AM)", 9, 5, true, "alarm 7:30 AM", TINT_FUCHSIA, 0 },
        { "four minutes on: drifted", 9, 9, true, "alarm 7:30 AM", TINT_FUCHSIA, 4 * 60 + 15 },
        { "a new colour (glass)", 9, 9, true, "alarm 7:30 AM", TINT_GLASS, 0 },
    };
    for (size_t k = 0; k < sizeof STEPS / sizeof STEPS[0]; k++) {
        w = (idle_want_t){ STEPS[k].hh, STEPS[k].mm, STEPS[k].h12, STEPS[k].next, STEPS[k].tint };
        float ox0, oy0;
        drift(s_clk.now_ms, &ox0, &oy0);
        snap(canvas);
        if (STEPS[k].jump > 0) {
            s_now += (int64_t)(STEPS[k].jump * 1e6);
        }
        obk_home_idle_text_box(&box0);
        const obk_home_frame_t *fk = iframe(dt, &w);
        obk_home_idle_text_last_stats(&is);
        obk_home_idle_text_box(&box1);
        obk_home_stats_t hs;
        obk_home_last_stats(&hs);
        const lv_area_t *a;
        const int na = lvgl_fake_areas(&a);
        /* The time's one area comes last, after the dots', and covers the old
         * box and the new. */
        const lv_area_t *ta = na > 0 ? &a[na - 1] : NULL;
        const int covers = ta && ta->x1 <= box0.x1 && ta->y1 <= box0.y1 && ta->x2 >= box0.x2 && ta->y2 >= box0.y2 &&
                           ta->x1 <= box1.x1 && ta->y1 <= box1.y1 && ta->x2 >= box1.x2 && ta->y2 >= box1.y2;
        char line[160];
        snprintf(line, sizeof line, "%s: one area more than the dots', the old box and the new", STEPS[k].what);
        check(is.areas == 1 && (uint32_t)na == hs.areas + 1 && covers, line, na, hs.areas + 1);
        snprintf(line, sizeof line, "%s: every changed pixel invalidated", STEPS[k].what);
        check(uncovered(canvas) == 0, line, uncovered(canvas), 0);
        idle_right(canvas, &w, 255, STEPS[k].what);
        if (STEPS[k].jump > 0) {
            float ox, oy;
            drift(s_clk.now_ms, &ox, &oy);
            check(fabsf(fk->ox - ox) < 1e-4f && fabsf(fk->oy - oy) < 1e-4f &&
                      (lroundf(ox) != lroundf(ox0) || lroundf(oy) != lroundf(oy0)),
                  "the rings and the time drifted as the stock clock does", fk->ox, ox);
        }
    }
    /* Eight frames more: each glow stripe redrawn since the jump. */
    for (int i = 0; i < 9; i++) {
        f = iframe(dt, &w);
    }
    obk_home_idle_text_box(&box);
    const int drifted_ok = rings_vs_ref(canvas, f, &box, &gm, &dm);
    check(drifted_ok, "the drifted rings still within parity's tolerances", dm, TOL_DOT);
    if (!drifted_ok) {
        printf("    (gradient max %.3f, dots max %.3f)\n", gm, dm);
    }

    printf("idle (the low-battery mark):\n");
    {
        static const struct {
            const char *what;
            bool valid, low, charging;
            int bat;
            int up;     /* the mark is on the canvas after */
            int areas;  /* the idle text's areas that frame */
        } B[] = {
            { "a good charge: no mark (nor Wi-Fi bars, nor a percentage)", true, false, false, 64, 0, 0 },
            { "low (14%), not charging: the mark", true, true, false, 14, 1, 1 },
            { "the same: not touched", true, true, false, 14, 1, 0 },
            { "13%: the mark again, its box alone", true, true, false, 13, 1, 1 },
            { "low but charging: no mark, nothing of it left", true, true, true, 13, 0, 1 },
            { "unplugged, still low (9%): back", true, true, false, 9, 1, 1 },
            { "no reading: gone", false, true, false, 9, 0, 1 },
            { "low again (9%)", true, true, false, 9, 1, 1 },
            { "charged past the threshold, unplugged: gone", true, false, false, 31, 0, 1 },
        };
        for (size_t k = 0; k < sizeof B / sizeof B[0]; k++) {
            s_bat = (idle_bat_t){ B[k].valid, B[k].low, B[k].charging, B[k].bat };
            lv_area_t tb0, tb1, mb0 = { 0 }, mb1 = { 0 };
            obk_home_idle_text_box(&tb0);
            const int was = obk_home_idle_mark_box(&mb0);
            snap(canvas);
            iframe(dt, &w);
            obk_home_idle_text_last_stats(&is);
            obk_home_idle_text_box(&tb1);
            const int up = obk_home_idle_mark_box(&mb1);
            const lv_area_t *a;
            const int na = lvgl_fake_areas(&a);
            /* With the glow, a stripe redrawn under the time or the mark redraws
             * that too (each its own area); otherwise the time is not touched. */
            const int t_under = obk_home_rows_redrawn(tb1.y1, tb1.y2);
            const int m_area = B[k].areas || (was && up && obk_home_rows_redrawn(mb1.y1, mb1.y2));
            const int want_areas = m_area + t_under;
            /* The mark's area, when there is one, is the last, after the dots'
             * and the time's; it covers its old box and its new one. */
            const lv_area_t *ma = na > 0 ? &a[na - 1] : NULL;
            const int covers = !m_area ||
                               (ma && (!was || inside(&mb0, ma)) && (!up || inside(&mb1, ma)) && !inside(&tb1, ma));
            char line[200];
            snprintf(line, sizeof line, "%s: %s, %d area(s) of its own", B[k].what, B[k].up ? "up" : "none",
                     B[k].areas);
            check(up == B[k].up && (int)is.areas == want_areas && (want_areas > 0 || is.px == 0) && covers &&
                      memcmp(&tb0, &tb1, sizeof tb0) == 0,
                  line, is.areas, want_areas);
            snprintf(line, sizeof line, "%s: every changed pixel invalidated", B[k].what);
            check(uncovered(canvas) == 0, line, uncovered(canvas), 0);
            idle_right(canvas, &w, 255, B[k].what);
            if (up && k == 1) {
                /* Where the stock row sits: its top 104 px down (and the drift),
                 * clear of the time; and inside the rings' clear radius. */
                float ox, oy;
                drift(s_clk.now_ms, &ox, &oy);
                double x, top;
                char pct[8];
                int pw;
                mark_geom((int)lroundf(ox), (int)lroundf(oy), &x, &top, pct, &pw);
                const double r0 = CONFIG_OPENBOT_HOME_R_PX;
                const double clear = r0 * 1.03 * 1.08 * 0.96 - 0.006 * r0 * 1.03 -
                                     3.5 * r0 / 200.0 * CONFIG_OPENBOT_HOME_DOT_SCALE_PCT / 100.0;
                double far = 0;
                for (int c = 0; c < 4; c++) {
                    const double cx = (c & 1 ? mb1.x2 + 1 : mb1.x1) - 233.0 - ox;
                    const double cy = (c & 2 ? mb1.y2 + 1 : mb1.y1) - 233.0 - oy;
                    far = fmax(far, sqrt(cx * cx + cy * cy));
                }
                check((r0 < 150 || fabs(top - (104 + lroundf(oy))) < 1e-9) && mb1.y2 < tb1.y1 && far < clear,
                      "the mark: the stock row's place, above the time, clear of the rings", far, clear);
            }
        }
        s_bat = (idle_bat_t){ 0 };
    }

    printf("idle (waking into a session):\n");
    obk_home_idle_owner(false, false);
    s_ctx.stopped = false;
    s_ctx.behaviour = UI_BEHAVIOUR_CONNECTING;
    snap(canvas);
    f = frame(dt_face);
#if CONFIG_OPENBOT_HOME_INTRO_ON_SESSION
    check(fabs(f->intro - dt_face / 1.3) < 1e-4, "the intro replays", f->intro, dt_face / 1.3);
#endif
    check(f->dim == 0.0f && f->ox == 0.0f && f->oy == 0.0f, "full gain, on the panel's centre", f->dim, 0.0);
    check(whole_invalidated() && ALL(canvas) == 0 && !obk_home_idle_text_box(NULL),
          "drawn whole: the time gone, nothing left", ALL(canvas), 0);
    frames(30, dt_face);

    printf("idle (over the stopwatch or a ring):\n");
    s_ctx.stopped = true;
    s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;
    frames(10, dt_face);
    w = (idle_want_t){ 7, 30, false, "", TINT_GLASS };
    obk_home_idle_owner(true, false);
    iframe(dt, &w);
    /* The clock goes to the stopwatch, which paints the whole canvas... */
    obk_home_idle_owner(false, false);
    uint16_t *px = (uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    for (int i = 0; i < 466 * 466; i++) {
        px[i] = (uint16_t)(i * 2654435761u >> 16);
    }
    /* ...and back to the clock, from something that owned the screen. */
    obk_home_idle_owner(true, true);
    f = iframe(dt, &w);
    check(fabsf(f->dim - IDLE_DIM_WANT) < 1e-6f, "starts at the idle gain, no fade", f->dim, IDLE_DIM_WANT);
    idle_right(canvas, &w, 255, "nothing of the stopwatch left (07:30)");
    /* A ring takes the screen, and gives it straight back to the face. */
    obk_home_idle_owner(false, false);
    for (int i = 0; i < 466 * 466; i++) {
        px[i] = 0xF800;
    }
    snap(canvas);
    f = frame(dt_face);
    check(f->intro == 1.0f && f->dim == 0.0f, "woken with no session: no intro, full gain", f->intro, 1.0);
    check(whole_invalidated() && ALL(canvas) == 0, "drawn whole, nothing of the ring left", ALL(canvas), 0);

    /* The face just switched to (the intro from 0), and the clock up at
     * once over something that owned the screen: the time at full opacity
     * while the intro grows the glow on alternate rows each frame. The time
     * is drawn once and kept: each frame puts back the rows the glow did not
     * redraw and blends again only over those it did, never twice. */
    printf("idle (over a ring, while the intro plays):\n");
    ui_face_obk_home.activate();
    w = (idle_want_t){ 10, 10, false, "", TINT_FUCHSIA };
    obk_home_idle_owner(true, true);
    int intro_frames = 0, right = 1;
    for (int i = 0; i < 14; i++) {
        f = iframe(dt, &w);
        if (i > 0 && f->intro < 0.8f) {
            intro_frames++;
            right &= idle_right(canvas, &w, 255, "intro, alternate rows");
        }
    }
    check(intro_frames >= 5 && right, "the time right on every frame of the intro", intro_frames, 5);
}

/* ---------------- pictures ---------------- */

static void widen565(const uint16_t *px, uint8_t *rgb)
{
    for (int i = 0; i < 466 * 466; i++) {
        rgb[i * 3 + 0] = (uint8_t)(((px[i] >> 11) & 0x1F) * 255 / 31);
        rgb[i * 3 + 1] = (uint8_t)(((px[i] >> 5) & 0x3F) * 255 / 63);
        rgb[i * 3 + 2] = (uint8_t)((px[i] & 0x1F) * 255 / 31);
    }
}

static int write_canvas(lv_obj_t *canvas, const char *path)
{
    static uint8_t rgb[466 * 466 * 3];
    widen565((const uint16_t *)lv_canvas_get_draw_buf(canvas)->data, rgb);
    FILE *o = fopen(path, "wb");
    if (o == NULL || fwrite(rgb, 1, sizeof rgb, o) != sizeof rgb) {
        fprintf(stderr, "cannot write %s\n", path);
        if (o) {
            fclose(o);
        }
        return 1;
    }
    fclose(o);
    return 0;
}

/* The pinned idle frames: each from a fresh face, a fixed run of frames. */
static int idle_golden(lv_obj_t *canvas, const char *dir)
{
    static const struct {
        const char *name;
        idle_want_t w;
        uint32_t at_s; /* the frame clock, for the drift */
        idle_bat_t bat;
    } G[] = {
        { "idle_time_1438_fuchsia", { 14, 38, true, "", TINT_FUCHSIA }, 95, { true, false, false, 64 } },
        { "idle_time_2152_alarm_glass", { 21, 52, false, "alarm Wed 07:30", TINT_GLASS }, 700, { false, false, false, 0 } },
        { "idle_time_0905_alarm_fuchsia", { 9, 5, true, "alarm 7:30 AM", TINT_FUCHSIA }, 1900, { true, true, true, 12 } },
        { "idle_time_1438_low_fuchsia", { 14, 38, true, "", TINT_FUCHSIA }, 95, { true, true, false, 9 } },
        { "idle_time_2152_alarm_low_glass", { 21, 52, false, "alarm Wed 07:30", TINT_GLASS }, 700, { true, true, false, 14 } },
    };
    int rc = 0;
    for (size_t g = 0; g < sizeof G / sizeof G[0] && rc == 0; g++) {
        ui_face_obk_home.activate();
        s_now = 1000000;
        s_ctx.stopped = true;
        s_ctx.frozen = false;
        s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;
        frames(30, 1.0 / 15.0);
        s_now = (int64_t)G[g].at_s * 1000000 - 2000000;
        s_bat = G[g].bat;
        obk_home_idle_owner(true, false);
        for (int i = 0; i < 20; i++) {
            iframe(0.1, &G[g].w);
        }
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rgb", dir, G[g].name);
        rc = write_canvas(canvas, path);
    }
    s_bat = (idle_bat_t){ 0 };
    return rc;
}

/* The contact sheet's frames, DIR/<tint>_<n>.rgb, for each tint: a session
 * (ready, then a voice), stopped, the fade, the idle clock minutes on, and
 * waking into a session. Their labels go to DIR/labels.txt. */
static int idle_sheet(lv_obj_t *canvas, const char *dir)
{
    static const uint32_t TINTS[2] = { TINT_FUCHSIA, TINT_GLASS };
    static const char *const TN[2] = { "fuchsia", "glass" };
    char path[512];
    snprintf(path, sizeof path, "%s/labels.txt", dir);
    FILE *lab = fopen(path, "w");
    if (lab == NULL) {
        return 1;
    }
    int rc = 0;
    for (int t = 0; t < 2 && rc == 0; t++) {
        int n = 0;
#define SHOT(label)                                                                                          \
    do {                                                                                                     \
        snprintf(path, sizeof path, "%s/%s_%d.rgb", dir, TN[t], n++);                                        \
        rc |= write_canvas(canvas, path);                                                                    \
        if (t == 0) {                                                                                        \
            fprintf(lab, "%s\n", label);                                                                     \
        }                                                                                                    \
    } while (0)
        ui_face_obk_home.activate();
        s_now = 1000000;
        s_ctx = (ui_render_ctx_t){ .canvas = canvas, .tint_rgb = TINTS[t] };
        s_ctx.stopped = false;
        s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
        frames(40, 1.0 / 15.0);
        SHOT("SESSION READY");
        s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
        s_ctx.source = UI_SRC_AGENT;
        s_ctx.amp = 0.5f;
        frames(15, 1.0 / 15.0);
        SHOT("SESSION VOICE");
        s_ctx.amp = 0.0f;
        s_ctx.stopped = true;
        s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;
        frames(45, 1.0 / 15.0);
        SHOT("STOPPED 3S");
        idle_want_t w = { 14, 38, true, "", TINTS[t] };
        obk_home_idle_owner(true, false);
        iframe(0.1, &w);
        SHOT("ASLEEP 0.1S");
        for (int i = 0; i < 5; i++) {
            iframe(0.1, &w);
        }
        SHOT("FADE 0.6S");
        for (int i = 0; i < 9; i++) {
            iframe(0.1, &w);
        }
        SHOT("IDLE 1.5S");
        static const struct {
            int add_s;
            const char *label;
            idle_want_t w;
        } LATER[] = {
            { 3 * 60, "IDLE 3 MIN", { 14, 41, true, "", 0 } },
            { 8 * 60, "IDLE 11 MIN ALARM", { 14, 49, true, "alarm 7:30 AM", 0 } },
            { 6 * 60, "IDLE 17 MIN 24H", { 14, 55, false, "alarm Wed 07:30", 0 } },
        };
        for (int i = 0; i < 3; i++) {
            w = LATER[i].w;
            w.tint = TINTS[t];
            s_now += (int64_t)LATER[i].add_s * 1000000;
            iframe(0.1, &w);
            iframe(0.1, &w);
            SHOT(LATER[i].label);
        }
        obk_home_idle_owner(false, false);
        s_ctx.stopped = false;
        s_ctx.behaviour = UI_BEHAVIOUR_CONNECTING;
        frames(8, 1.0 / 15.0);
        SHOT("WAKE INTRO 0.5S");
        frames(30, 1.0 / 15.0);
        SHOT("WAKE 2.5S");
#undef SHOT
    }
    fclose(lab);
    return rc;
}

/* A 30 fps RGB24 stream on stdout: a session, stopped, falling asleep (the
 * idle clock at its own rate), a minute changing, and waking into a session. */
static int idle_movie(lv_obj_t *canvas, uint32_t tint)
{
    static uint8_t rgb[466 * 466 * 3];
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
#define EMIT(times)                                                                                          \
    do {                                                                                                     \
        widen565(px, rgb);                                                                                   \
        for (int r_ = 0; r_ < (times); r_++) {                                                               \
            if (fwrite(rgb, 1, sizeof rgb, stdout) != sizeof rgb) {                                          \
                return 1;                                                                                    \
            }                                                                                                \
        }                                                                                                    \
    } while (0)
    ui_face_obk_home.activate();
    s_now = 1000000;
    s_ctx = (ui_render_ctx_t){ .canvas = canvas, .tint_rgb = tint };
    s_ctx.stopped = false;
    s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
    for (int i = 0; i < 45; i++) { /* 3 s at 15 fps */
        frame(1.0 / 15.0);
        EMIT(2);
    }
    s_ctx.stopped = true;
    s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;
    for (int i = 0; i < 30; i++) {
        frame(1.0 / 15.0);
        EMIT(2);
    }
    const int per = CONFIG_OPENBOT_HOME_IDLE_FRAME_MS * 30 / 1000;
    idle_want_t w = { 14, 38, true, "", tint };
    obk_home_idle_owner(true, false);
    for (int i = 0; i < 1000 / CONFIG_OPENBOT_HOME_IDLE_FRAME_MS * 6; i++) { /* 6 s asleep */
        if (i == 1000 / CONFIG_OPENBOT_HOME_IDLE_FRAME_MS * 4) {
            w.mm = 39;
        }
        iframe(CONFIG_OPENBOT_HOME_IDLE_FRAME_MS / 1000.0, &w);
        EMIT(per > 0 ? per : 1);
    }
    obk_home_idle_owner(false, false);
    s_ctx.stopped = false;
    s_ctx.behaviour = UI_BEHAVIOUR_CONNECTING;
    for (int i = 0; i < 45; i++) {
        if (i == 15) {
            s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
        }
        frame(1.0 / 15.0);
        EMIT(2);
    }
#undef EMIT
    return 0;
}
