/*
 * The openbot_home stopwatch on the host, included by obk_home_face_test.c
 * after obk_home_idle_test.h (it shares that file's frame clock, render
 * context, references and checks):
 *
 *   layer     the stopwatch's centre and buttons in obk_home_idle.c's text
 *             layer: the time (its centiseconds on the same ink bottom), the
 *             line or the latest lap and the two buttons against a float
 *             reference within one RGB565 step; a new centisecond redraws
 *             only the time's box, a press only the buttons'; clock to
 *             stopwatch and back leaves nothing of the other; past an hour
 *             the time centres on its own; the widest line and the buttons
 *             inside the rings' clear radius; the low-battery mark beside it
 *
 * With --golden DIR it also writes the stopwatch frames host/obk_home.sh pins.
 */
#include "ui_panel.h"

/* The palette the touch panel's kit gives the stopwatch's buttons (ui_panel.c
 * on the device, which the host does not build). */
void ui_panel_kit_palette(uint32_t tint, ui_panel_palette_t *out)
{
    out->primary = ui_tone_mul(tint, 0xF2F2F2);
    out->primary_ink = ui_tone_grey(tint, 0x161616);
    out->secondary = ui_tone_grey(tint, 0x2A2A2A);
    out->text = ui_tone_ink(tint);
    out->hint = ui_tone_grey(tint, 0x505050);
}

#define SW_TIME_DY_T (-10)
#define SW_LINE_DY_T 29
#define SW_BTN_DX_T 35
#define SW_BTN_DY_T 143
#define SW_BTN_R_T 25.0
#define SW_ICON_R_T 14.0 /* the icons stay inside this (the reset arrow's head reaches 13.2); the reference skips it */

typedef struct {
    const char *big, *small, *line, *lap;
    bool running;
    int pressed;
    uint32_t tint;
} sw_want_t;

static obk_home_sw_view_t s_view;

/* The view the face builds from w (its colours as obk_home_sw_frame takes
 * them from the palette). */
static const obk_home_sw_view_t *sw_view(const sw_want_t *w)
{
    ui_panel_palette_t pal;
    ui_panel_kit_palette(w->tint, &pal);
    s_view = (obk_home_sw_view_t){
        .big = w->big, .small = w->small, .line = w->line, .lap = w->lap, .running = w->running,
        .left_bg = w->pressed == 0 ? pal.hint : pal.secondary, .left_ink = pal.text,
        .right_bg = w->pressed == 1 ? ui_tone_mul(pal.primary, 0xC8C8C8) : pal.primary,
        .right_ink = pal.primary_ink,
    };
    return &s_view;
}

/* The text layer alone, over whatever the canvas holds: the stopwatch's
 * centre (w) or, with w NULL, the time c; at the drift (dx, dy), the mark at
 * low_pct (-1 none). */
static void sw_layer(lv_obj_t *canvas, const sw_want_t *w, const idle_want_t *c, int dx, int dy, int low_pct)
{
    const uint32_t tint = w ? w->tint : c->tint;
    const obk_home_idle_text_t t = {
        .hh = c ? c->hh : 0, .mm = c ? c->mm : 0, .h12 = c ? c->h12 : false, .next = c ? c->next : NULL,
        .ink = want_ink(tint), .hint = ui_tone_grey(tint, UI_HINT_RGB), .opa = 255, .dx = dx, .dy = dy,
        .low_pct = low_pct, .sw = w ? sw_view(w) : NULL,
    };
    obk_home_idle_text_before(canvas, &t);
    obk_home_idle_text_after(canvas);
}

static int tw_space(const lv_font_t *f, const char *s, int space)
{
    int width = 0, n = 0;
    for (const char *p = s; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
            width += g.adv_w;
            n++;
        }
    }
    return n > 0 ? width + space * (n - 1) : 0;
}

/* A disc of radius r at (x, y) in rgb, blended in float into s_exp, by the
 * shapes' coverage ramp; pixels within skip of the centre left alone. */
static void disc_ref(double x, double y, double r, uint32_t rgb, double skip)
{
    const double C[3] = { ((rgb >> 16) & 0xFF) * 31.0 / 255.0, ((rgb >> 8) & 0xFF) * 63.0 / 255.0,
                          (rgb & 0xFF) * 31.0 / 255.0 };
    for (int py = (int)floor(y - r) - 1; py <= (int)ceil(y + r) + 1; py++) {
        for (int px = (int)floor(x - r) - 1; px <= (int)ceil(x + r) + 1; px++) {
            const double dist = hypot(px + 0.5 - x, py + 0.5 - y);
            if (dist < skip || px < 0 || py < 0 || px >= 466 || py >= 466) {
                continue;
            }
            const double d = dist - r, cov = 0.5 - d < 0 ? 0 : 0.5 - d > 1 ? 1 : 0.5 - d;
            float *e = &s_exp[(py * 466 + px) * 3];
            for (int ch = 0; ch < 3; ch++) {
                e[ch] = (float)(e[ch] + (C[ch] - e[ch]) * cov);
            }
        }
    }
}

/*
 * The canvas against the field with w's centre and buttons (and the mark, as
 * s_bat has it) laid over in float: the worst RGB565 channel error outside the
 * icons, and the time's ink box. The column is ui_clock.c's stopwatch: the
 * digits centred with their smaller centiseconds, the two on the digits' ink
 * bottom, the line or "LAP n . time" under them; the buttons its two discs.
 */
static double sw_vs_ref(lv_obj_t *canvas, const sw_want_t *w, int dx, int dy, lv_area_t *ink)
{
    const uint16_t *base = field_want();
    for (int i = 0; i < 466 * 466; i++) {
        s_exp[i * 3 + 0] = (float)(base[i] >> 11);
        s_exp[i * 3 + 1] = (float)((base[i] >> 5) & 0x3F);
        s_exp[i * 3 + 2] = (float)(base[i] & 0x1F);
    }
    const int cx = 233 + dx, cy = 233 + dy;
    const uint32_t ink_rgb = want_ink(w->tint), hint = ui_tone_grey(w->tint, UI_HINT_RGB);
    const int wb = tw_space(FONT_CLOCK_DIGITS, w->big, 0);
    const int ws = w->small[0] ? tw_space(FONT_PANEL_M, w->small, 0) : 0;
    const int x0 = cx - (wb + ws) / 2, time_cy = cy + SW_TIME_DY_T;
    int bt, bb, st, sb;
    ink_rows_of(FONT_CLOCK_DIGITS, '0', &bt, &bb);
    ink_rows_of(FONT_PANEL_M, '0', &st, &sb);
    const int ink_bottom = time_cy + (bb - bt) / 2, small_cy = ink_bottom - (sb - st) / 2;
    tline_t ls[5];
    int n = 0;
    ls[n] = (tline_t){ .f = FONT_CLOCK_DIGITS, .cx = x0 + wb / 2, .cy = time_cy, .rgb = ink_rgb, .opa = 255,
                       .ink_ch = '0' };
    snprintf(ls[n++].s, sizeof ls[0].s, "%s", w->big);
    if (w->small[0]) {
        ls[n] = (tline_t){ .f = FONT_PANEL_M, .cx = x0 + wb + ws / 2, .cy = small_cy, .rgb = ink_rgb, .opa = 255,
                           .ink_ch = '0' };
        snprintf(ls[n++].s, sizeof ls[0].s, "%s", w->small);
    }
    const int line_cy = cy + SW_LINE_DY_T;
    if (w->lap != NULL) {
        const int wl = tw_space(FONT_PANEL_S, w->line, 2), wr = tw_space(FONT_PANEL_S, w->lap, 2);
        const int lx0 = cx - (wl + 18 + wr) / 2;
        ls[n] = (tline_t){ .f = FONT_PANEL_S, .space = 2, .cx = lx0 + wl / 2, .cy = line_cy, .rgb = hint, .opa = 255 };
        snprintf(ls[n++].s, sizeof ls[0].s, "%s", w->line);
        ls[n] = (tline_t){ .f = FONT_PANEL_S, .space = 2, .cx = lx0 + wl + 18 + wr / 2, .cy = line_cy, .rgb = hint,
                           .opa = 255 };
        snprintf(ls[n++].s, sizeof ls[0].s, "%s", w->lap);
        disc_ref(lx0 + wl + 9, line_cy + 0.5, 1.5, hint, 0);
    } else {
        ls[n] = (tline_t){ .f = FONT_PANEL_S, .space = 2, .cx = cx, .cy = line_cy, .rgb = hint, .opa = 255 };
        snprintf(ls[n++].s, sizeof ls[0].s, "%s", w->line);
    }
    *ink = (lv_area_t){ 466, 466, -1, -1 };
    for (int i = 0; i < n; i++) {
        tline_blend(&ls[i], ink);
    }
    tline_t ml;
    lv_area_t mink = { 466, 466, -1, -1 };
    if (mark_ref(dx, dy, 255, &ml)) {
        tline_blend(&ml, &mink);
    }
    const obk_home_sw_view_t *v = sw_view(w);
    const double by = cy + SW_BTN_DY_T;
    disc_ref(cx - SW_BTN_DX_T, by, SW_BTN_R_T, v->left_bg, SW_ICON_R_T);
    disc_ref(cx + SW_BTN_DX_T, by, SW_BTN_R_T, v->right_bg, SW_ICON_R_T);
    const uint16_t *dev = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    double worst = 0;
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            if (hypot(x + 0.5 - (cx - SW_BTN_DX_T), y + 0.5 - by) < SW_ICON_R_T ||
                hypot(x + 0.5 - (cx + SW_BTN_DX_T), y + 0.5 - by) < SW_ICON_R_T) {
                continue;
            }
            const int i = y * 466 + x;
            const int d[3] = { dev[i] >> 11, (dev[i] >> 5) & 0x3F, dev[i] & 0x1F };
            for (int ch = 0; ch < 3; ch++) {
                const double e = fabs(d[ch] - s_exp[i * 3 + ch]);
                worst = e > worst ? e : worst;
            }
        }
    }
    return worst;
}

/* Pixels in an icon's circle that are neither its button's colour nor
 * between that and its ink: the icon drawn in the wrong colours, or not at
 * all (want_ink set: at least that many pixels at the ink). */
static int icon_ok(lv_obj_t *canvas, int x, int y, uint32_t bg, uint32_t ink, int *inked)
{
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    const double B[3] = { ((bg >> 16) & 0xFF) * 31.0 / 255.0, ((bg >> 8) & 0xFF) * 63.0 / 255.0, (bg & 0xFF) * 31.0 / 255.0 };
    const double I[3] = { ((ink >> 16) & 0xFF) * 31.0 / 255.0, ((ink >> 8) & 0xFF) * 63.0 / 255.0,
                          (ink & 0xFF) * 31.0 / 255.0 };
    int bad = 0;
    *inked = 0;
    for (int py = y - 14; py <= y + 14; py++) {
        for (int pxx = x - 14; pxx <= x + 14; pxx++) {
            if (hypot(pxx + 0.5 - x, py + 0.5 - y) >= SW_ICON_R_T) {
                continue;
            }
            const uint16_t v = px[py * 466 + pxx];
            const double d[3] = { v >> 11, (v >> 5) & 0x3F, v & 0x1F };
            int near_ink = 1;
            for (int ch = 0; ch < 3; ch++) {
                const double lo = (B[ch] < I[ch] ? B[ch] : I[ch]) - 1.0, hi = (B[ch] > I[ch] ? B[ch] : I[ch]) + 1.0;
                bad += d[ch] < lo || d[ch] > hi;
                near_ink &= fabs(d[ch] - I[ch]) <= 1.0;
            }
            *inked += near_ink;
        }
    }
    return bad;
}

/* Pixels off the field outside the three boxes (each if drawn). */
static int sw_off_field(lv_obj_t *canvas)
{
    lv_area_t b[3];
    const int has[3] = { obk_home_idle_text_box(&b[0]), obk_home_idle_mark_box(&b[1]),
                         obk_home_idle_buttons_box(&b[2]) };
    const uint16_t *want = field_want();
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    int n = 0;
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            const lv_area_t p = { x, y, x, y };
            int in = 0;
            for (int k = 0; k < 3; k++) {
                in |= has[k] && inside(&p, &b[k]);
            }
            n += !in && px[y * 466 + x] != want[y * 466 + x];
        }
    }
    return n;
}

static int sw_right(lv_obj_t *canvas, const sw_want_t *w, int dx, int dy, const char *what)
{
    lv_area_t ink, box;
    const double err = sw_vs_ref(canvas, w, dx, dy, &ink);
    const int has = obk_home_idle_text_box(&box), hasb = obk_home_idle_buttons_box(NULL);
    const int off = sw_off_field(canvas);
    int inked_l, inked_r;
    const obk_home_sw_view_t *v = sw_view(w);
    const int bad = icon_ok(canvas, 233 + dx - SW_BTN_DX_T, 233 + dy + SW_BTN_DY_T, v->left_bg, v->left_ink, &inked_l) +
                    icon_ok(canvas, 233 + dx + SW_BTN_DX_T, 233 + dy + SW_BTN_DY_T, v->right_bg, v->right_ink, &inked_r);
    const int ok = has && hasb && inside(&ink, &box) && err <= TOL_TEXT && off == 0 && bad == 0 && inked_l >= 8 &&
                   inked_r >= 8;
    char line[160];
    snprintf(line, sizeof line, "%s: time, line and buttons to their reference", what);
    check(ok, line, err, TOL_TEXT);
    if (!ok) {
        printf("    (box %s, buttons %s, %d px off the field outside them, icons %d bad, %d/%d inked)\n",
               has ? "drawn" : "MISSING", hasb ? "drawn" : "MISSING", off, bad, inked_l, inked_r);
    }
    return ok;
}

static double box_reach(const lv_area_t *b, int dx, int dy)
{
    double worst = 0;
    const int xs[2] = { b->x1, b->x2 + 1 }, ys[2] = { b->y1, b->y2 + 1 };
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            const double r = hypot(xs[i] - (233.0 + dx), ys[j] - (233.0 + dy));
            worst = r > worst ? r : worst;
        }
    }
    return worst;
}

static void sw_layer_tests(lv_obj_t *canvas)
{
    printf("stopwatch (the text layer):\n");
    /* A settled face, no session: the canvas the layer draws over. */
    ui_face_obk_home.activate();
    s_ctx.stopped = true;
    s_ctx.frozen = false;
    s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;
    s_ctx.tint_rgb = TINT_FUCHSIA;
    frames(30, 1.0 / 15.0);
    obk_home_idle_text_reset();
    s_bat = (idle_bat_t){ 0 };

    sw_want_t w = { "12:34", ".56", "RUNNING", NULL, true, -1, TINT_FUCHSIA };
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    sw_right(canvas, &w, 0, 0, "running 12:34.56");

    /* A new centisecond: only the time's box. */
    lv_area_t old_box;
    obk_home_idle_text_box(&old_box);
    snap(canvas);
    w.small = ".57";
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    lv_area_t new_box, u = lvgl_fake_union();
    obk_home_idle_text_box(&new_box);
    const lv_area_t both = { old_box.x1 < new_box.x1 ? old_box.x1 : new_box.x1,
                             old_box.y1 < new_box.y1 ? old_box.y1 : new_box.y1,
                             old_box.x2 > new_box.x2 ? old_box.x2 : new_box.x2,
                             old_box.y2 > new_box.y2 ? old_box.y2 : new_box.y2 };
    check(lvgl_fake_invalidations() == 1 && inside(&u, &both) && uncovered(canvas) == 0,
          "a new centisecond: only the time's box", lvgl_fake_invalidations(), 1);
    sw_right(canvas, &w, 0, 0, "12:34.57");

    /* A press on the right: only the buttons' box; and its release. */
    lv_area_t bbox;
    obk_home_idle_buttons_box(&bbox);
    snap(canvas);
    w.pressed = 1;
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    u = lvgl_fake_union();
    check(lvgl_fake_invalidations() == 1 && inside(&u, &bbox) && uncovered(canvas) == 0,
          "a press: only the buttons' box", lvgl_fake_invalidations(), 1);
    sw_right(canvas, &w, 0, 0, "pause pressed");
    w.pressed = -1;
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    sw_right(canvas, &w, 0, 0, "released");

    /* Paused with a lap, the reset button pressed, drifted. */
    w = (sw_want_t){ "11:58", ".02", "LAP 2", "11:53.36", false, 0, TINT_GLASS };
    snap(canvas);
    sw_layer(canvas, &w, NULL, 2, -3, -1);
    check(uncovered(canvas) == 0, "a lap, drifted: every change invalidated", uncovered(canvas), 0);
    sw_right(canvas, &w, 2, -3, "paused, LAP 2, reset pressed, drifted");

    /* Past an hour: no centiseconds, the time centred on its own. */
    w = (sw_want_t){ "1:02:03", "", "RUNNING", NULL, true, -1, TINT_FUCHSIA };
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    sw_right(canvas, &w, 0, 0, "past an hour, 1:02:03");
    lv_area_t ink;
    sw_vs_ref(canvas, &w, 0, 0, &ink);
    const double mid = (ink.x1 + ink.x2 + 1) * 0.5;
    check(fabs(mid - 233.0) <= 1.5, "  its ink centred on the panel", mid, 233.0);

    /* The widest lines and the buttons inside the rings' clear radius. */
    const double clear = obk_home_clear_radius();
    static const sw_want_t WIDE[2] = {
        { "59:59", ".99", "LAP 99", "59:59.99", true, -1, TINT_FUCHSIA },
        { "1:00:00", "", "LAP 3", "1:00:00", true, -1, TINT_FUCHSIA },
    };
    for (int k = 0; k < 2; k++) {
        sw_layer(canvas, &WIDE[k], NULL, 3, 3, -1);
        lv_area_t b;
        obk_home_idle_text_box(&b);
        const double reach = box_reach(&b, 3, 3);
        check(reach < clear, k ? "an hour's lap: inside the clear radius" : "LAP 99: inside the clear radius", reach,
              clear);
    }
    if (obk_home_sw_fits()) {
        lv_area_t b;
        obk_home_idle_buttons_box(&b);
        const double far = hypot(SW_BTN_DX_T, SW_BTN_DY_T) + SW_BTN_R_T + 1.0 + hypot(3, 3);
        check(b.x1 >= 0 && far < clear, "the buttons, drifted: inside the clear radius", far, clear);
    } else {
        check(clear < hypot(SW_BTN_DX_T, SW_BTN_DY_T) + SW_BTN_R_T + 1.0 + hypot(3, 3),
              "rings too small for the buttons: the stock stopwatch", clear, 0);
    }

    /* The low-battery mark beside it, and going. */
    w = (sw_want_t){ "00:07", ".40", "RUNNING", NULL, true, -1, TINT_FUCHSIA };
    s_bat = (idle_bat_t){ true, true, false, 9 };
    sw_layer(canvas, &w, NULL, 0, 0, 9);
    check(obk_home_idle_mark_box(NULL), "low battery: the mark up beside it", obk_home_idle_mark_box(NULL), 1);
    sw_right(canvas, &w, 0, 0, "with the low-battery mark");
    lv_area_t mbox;
    obk_home_idle_mark_box(&mbox);
    snap(canvas);
    s_bat = (idle_bat_t){ true, false, false, 30 };
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    u = lvgl_fake_union();
    check(lvgl_fake_invalidations() == 1 && inside(&u, &mbox) && !obk_home_idle_mark_box(NULL),
          "the mark going: only its box", lvgl_fake_invalidations(), 1);
    sw_right(canvas, &w, 0, 0, "the mark gone");
    s_bat = (idle_bat_t){ 0 };

    /* The clock and back: nothing of either left. */
    const idle_want_t c = { 14, 38, true, "alarm 7:30 AM", TINT_FUCHSIA };
    snap(canvas);
    sw_layer(canvas, NULL, &c, 0, 0, -1);
    check(uncovered(canvas) == 0 && !obk_home_idle_buttons_box(NULL), "to the clock: buttons gone, all invalidated",
          uncovered(canvas), 0);
    s_clk.now_ms = 0; /* idle_right's drift: none, as drawn */
    idle_right(canvas, &c, 255, "to the clock: the time alone");
    snap(canvas);
    sw_layer(canvas, &w, NULL, 0, 0, -1);
    check(uncovered(canvas) == 0, "and back to the stopwatch: all invalidated", uncovered(canvas), 0);
    sw_right(canvas, &w, 0, 0, "back to the stopwatch");

    /* Nothing left for the tests after these: the layer put back, the face
     * whole again. */
    const obk_home_idle_text_t none = { .opa = 0, .low_pct = -1 };
    obk_home_idle_text_before(canvas, &none);
    obk_home_idle_text_after(canvas);
    check(ALL(canvas) == 0, "the layer put back: the field alone", ALL(canvas), 0);
    obk_home_idle_text_reset();
}
