/*
 * Host checks and pictures for OpenBot's home field. Builds main/obk_home_raster.c
 * with host/obk_stubs and compares it with host/obk_home_ref.c. Host only;
 * driven by host/obk_home.sh.
 *
 *   parity                every case below, device against reference: max and
 *                         mean RGB565 error, gradient and dot pixels apart
 *   specparity            the spectrum ring over the rings, at several band
 *                         levels, voice levels, gains and flicker phases
 *   idleparity            the idle clock's rings (dimmed, centre drifted a few
 *                         pixels) against the reference
 *   seq                   60 incremental frames: every changed pixel inside an
 *                         invalidated area, no dot left behind, area count, and
 *                         (one stripe) the last frame equal to a fresh one; with
 *                         --spec the spectrum ring fades in mid-way, follows a
 *                         moving voice, and fades out again; with --idle the
 *                         idle clock's rings dim and drift (faster than they
 *                         do, to move every frame)
 *   overlay               ink drawn over ring 0 after the field, as ui.c's rim
 *                         word and Wi-Fi bars are, then wiped: none of it
 *                         comes back (the rings alone: from the next frame;
 *                         the glow: within a stripe cycle)
 *   states DIR            the golden frames, DIR/<name>.rgb (RGB888)
 *   puck DIR              device and reference frames for the contact sheet
 *   web T INTRO E OUT     a 1464x1158 reference frame laid out as the video
 *   sheet VID OUT         the contact sheet from VID/f<frame>.rgb video frames
 *
 * Options before the mode: --rings (glow off), --stripes N (default 8), --scale
 * PCT (the dot scale, default 140), --gain PCT (ring gain, default 100), --spec
 * (seq: drive the spectrum ring), --idle (seq: the idle clock's rings); the
 * defaults are Kconfig's.
 * Writes RGB888 .rgb; obk_home.sh turns them into PNGs.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_home_raster.h"
#include "obk_home_ref.h"

#define W 466
#define R_PX 179

static obk_home_cfg_t s_cfg = {
    .r_px = R_PX, .dot_scale_pct = 140, .glow_gain_pct = 100, .ring_gain_pct = 100,
    .glow = true, .stripes = 8, /* CONFIG_OPENBOT_HOME_GLOW_STRIPES's default */
    .spectrum = true,           /* room only: it draws nothing until a frame asks */
};
static int s_seq_spec, s_seq_idle;

static float dot_s(void)
{
    return (float)s_cfg.r_px / 200.0f * (float)s_cfg.dot_scale_pct / 100.0f;
}

/* The reference set up as the device draws f. */
static ref_params_t ref_for(const obk_home_frame_t *f, double rot_t, float rot_e)
{
    ref_params_t p = { 0 };
    p.w = W;
    p.h = W;
    p.cx = p.cy = W * 0.5f;
    p.r0 = (float)s_cfg.r_px;
    p.dot_s = dot_s();
    p.t = f->t;
    p.e_glow = f->e_glow;
    p.e_ring = f->e_ring;
    p.intro = f->intro;
    p.rot_given = 1;
    for (int k = 0; k < 3; k++) {
        p.rot[k] = ref_rot(k, rot_t, rot_e);
    }
    p.glow_gain = (float)s_cfg.glow_gain_pct / 100.0f;
    p.ring_gain = (float)s_cfg.ring_gain_pct / 100.0f * (1.0f - f->dim);
    p.glow = s_cfg.glow;
    p.ring_dx = f->ox;
    p.ring_dy = f->oy;
    return p;
}

static obk_home_frame_t frame_at(double t, float eg, float er, float intro, float rot_e)
{
    obk_home_frame_t f = { .t = t, .e_glow = eg, .e_ring = er, .intro = intro };
    obk_home_rot_set(f.rot, t, rot_e);
    return f;
}

static ref_spec_t ref_spec_of(const obk_home_spec_t *g)
{
    return (ref_spec_t){ g->gain, g->low, g->mid, g->high, g->v, g->t, g->rot };
}

static uint16_t s_px[W * W];

static int init_or_die(void)
{
    if (obk_home_init(W, W, &s_cfg) != ESP_OK) {
        fprintf(stderr, "obk_home_init failed\n");
        exit(1);
    }
    return 0;
}

static void compose_fresh(const obk_home_frame_t *f, uint16_t *px)
{
    lv_area_t a[32];
    obk_home_restart();
    obk_home_compose(px, W, f, a, 26);
}

static int in_glass(int x, int y)
{
    const float dx = x + 0.5f - W * 0.5f, dy = y + 0.5f - W * 0.5f;
    return dx * dx + dy * dy <= (W * 0.5f) * (W * 0.5f);
}

/* ---------------- parity ---------------- */

typedef struct {
    const char *name;
    double t;
    float eg, er, intro, rot_e;
} pcase_t;

static const pcase_t CASES[] = {
    { "rest", 7.0, 0.0f, 0.0f, 1.0f, 0.0f },
    { "ready", 19.37, 0.3f, 0.3f, 1.0f, 0.3f },
    { "voice", 63.7, 1.0f, 1.0f, 1.0f, 1.0f },
    { "intro03", 12.2, 0.0f, 0.0f, 0.3f, 0.0f },
    { "intro06", 12.9, 0.3f, 0.3f, 0.6f, 0.3f },
    { "intro01", 8.1, 0.0f, 0.0f, 0.1f, 0.0f },
    { "split", 31.4, 0.45f, 0.9f, 1.0f, 0.45f },
    { "late", 2000.3, 0.3f, 0.7f, 1.0f, 0.3f },
};
#define NCASES (int)(sizeof CASES / sizeof CASES[0])

/* Tolerances, in RGB565 steps of each channel (1/31 red and blue, 1/63 green).
 * Gradient pixels: the ordered dither alone moves a value by up to 31/32 of a
 * step, and the 8 px stretch adds under 0.01, so anything at or past one step
 * is a fault. Dot pixels: the dot is blended over the canvas's RGB565 gradient
 * (up to one step off already, weighted by 1 - alpha) and dithered again. */
#define TOL_GLOW 1.0
#define TOL_DOT 2.0

/* The device's s_px against the reference: full (every layer) and bare (the
 * gradient alone); a pixel is a dot's where the two differ. */
static int compare(const char *name, const float *full, const float *bare)
{
    double gmax = 0, dmax = 0, gsum = 0, dsum = 0, gbias = 0;
    long gn = 0, dn = 0;
    int dat[2] = { 0, 0 };
    for (int y = 0; y < W; y++) {
        for (int x = 0; x < W; x++) {
            if (!in_glass(x, y)) {
                continue;
            }
            const size_t i = (size_t)y * W + x;
            const uint16_t v = s_px[i];
            const int dev[3] = { v >> 11, (v >> 5) & 63, v & 31 };
            const double mx[3] = { 31, 63, 31 };
            int is_dot = 0;
            for (int ch = 0; ch < 3; ch++) {
                is_dot |= fabsf(full[i * 4 + ch] - bare[i * 4 + ch]) > 1e-6f;
            }
            for (int ch = 0; ch < 3; ch++) {
                double ref = full[i * 4 + ch];
                ref = ref > 1 ? 1 : ref;
                const double e = dev[ch] - ref * mx[ch];
                if (is_dot) {
                    dsum += fabs(e);
                    dn++;
                    if (fabs(e) > dmax) {
                        dmax = fabs(e);
                        dat[0] = x;
                        dat[1] = y;
                    }
                } else {
                    gsum += fabs(e);
                    gbias += e;
                    gn++;
                    gmax = fabs(e) > gmax ? fabs(e) : gmax;
                }
            }
        }
    }
    const int bad = gmax >= TOL_GLOW || dmax > TOL_DOT;
    printf("parity[%s%s,s%d] %s gradient max %.3f mean %.3f bias %+.4f | dots max %.3f mean %.3f (%ld px, worst at %d,%d)\n",
           name, s_cfg.glow ? "" : ",rings", s_cfg.dot_scale_pct, bad ? "FAILED" : "ok", gmax, gn ? gsum / gn : 0,
           gn ? gbias / gn : 0, dmax, dn ? dsum / dn : 0, dn / 3, dat[0], dat[1]);
    return bad;
}

static int parity(void)
{
    init_or_die();
    float *full = malloc(sizeof(float) * 4 * W * W);
    float *bare = malloc(sizeof(float) * 4 * W * W);
    int fail = 0;
    for (int c = 0; c < NCASES; c++) {
        const pcase_t *k = &CASES[c];
        const obk_home_frame_t f = frame_at(k->t, k->eg, k->er, k->intro, k->rot_e);
        compose_fresh(&f, s_px);
        ref_params_t p = ref_for(&f, k->t, k->rot_e);
        ref_render(&p, full);
        p.ring_gain = 0.0f;
        ref_render(&p, bare);
        fail |= compare(k->name, full, bare);
    }
    free(full);
    free(bare);
    return fail;
}

/* ---------------- the spectrum ring ---------------- */

typedef struct {
    const char *name;
    double t;
    float e, intro;
    obk_home_spec_t spec;
} scase_t;

/* While listening the rings' energy is 0.3 + 0.7 v; each case a different mix
 * of bands, voice, gain (the fade), flicker phase and turn. */
static const scase_t SCASES[] = {
    { "spec_quiet", 21.3, 0.3f, 1.0f, { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.37f, 0.0f } },
    { "spec_low", 33.1, 0.65f, 1.0f, { 1.0f, 0.9f, 0.3f, 0.1f, 0.5f, 1.3f, 0.21f } },
    { "spec_high", 47.9, 0.72f, 1.0f, { 1.0f, 0.1f, 0.4f, 0.95f, 0.6f, 2.71f, 0.43f } },
    { "spec_full", 58.2, 1.0f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 4.2f, 1.1f } },
    { "spec_fade", 64.0, 0.5f, 1.0f, { 0.4f, 0.5f, 0.7f, 0.6f, 0.45f, 7.9f, 2.0f } },
    { "spec_intro", 9.0, 0.6f, 0.7f, { 1.0f, 0.6f, 0.6f, 0.6f, 0.6f, 0.9f, 3.3f } },
    { "spec_late", 900.7, 0.8f, 1.0f, { 1.0f, 0.4f, 0.8f, 0.7f, 0.8f, 97.3f, 5.9f } },
};
#define NSCASES (int)(sizeof SCASES / sizeof SCASES[0])

static obk_home_frame_t spec_frame(const scase_t *k)
{
    obk_home_frame_t f = frame_at(k->t, k->e, k->e, k->intro, k->e);
    f.spec = k->spec;
    return f;
}

static int spec_parity(void)
{
    init_or_die();
    float *full = malloc(sizeof(float) * 4 * W * W);
    float *bare = malloc(sizeof(float) * 4 * W * W);
    int fail = 0;
    for (int c = 0; c < NSCASES; c++) {
        const scase_t *k = &SCASES[c];
        const obk_home_frame_t f = spec_frame(k);
        compose_fresh(&f, s_px);
        obk_home_stats_t st;
        obk_home_last_stats(&st);
        ref_params_t p = ref_for(&f, k->t, k->e);
        ref_render(&p, full);
        const ref_spec_t rs = ref_spec_of(&k->spec);
        const int n = ref_spectrum(&p, &rs, full);
        p.ring_gain = 0.0f;
        ref_render(&p, bare);
        if ((uint32_t)n != st.spec_n) {
            printf("parity[%s] FAILED: %u spectrum dots on the device, %d in the reference\n", k->name, st.spec_n, n);
            fail = 1;
        }
        fail |= compare(k->name, full, bare);
    }
    free(full);
    free(bare);
    return fail;
}

/* ---------------- the idle clock's rings ---------------- */

typedef struct {
    const char *name;
    double t;
    float e, dim, ox, oy;
} icase_t;

/* At rest (the session is over), at the default idle gain (70 %: dim 0.3)
 * and mid-fade, the centre at sub-pixel offsets in each quadrant and at the
 * drift's 3 px reach, and ten hours in. */
static const icase_t ICASES[] = {
    { "idle_a", 100.3, 0.0f, 0.3f, 2.37f, -1.61f },
    { "idle_b", 1234.5, 0.0f, 0.3f, -2.9f, 2.95f },
    { "idle_fade", 50.2, 0.12f, 0.11f, 0.4f, 0.21f },
    { "idle_reach", 777.7, 0.0f, 0.3f, 3.0f, 3.0f },
    { "idle_late", 36007.9, 0.0f, 0.3f, -0.7f, -2.2f },
};
#define NICASES (int)(sizeof ICASES / sizeof ICASES[0])

static obk_home_frame_t idle_frame(const icase_t *k)
{
    obk_home_frame_t f = frame_at(k->t, k->e, k->e, 1.0f, k->e);
    f.dim = k->dim;
    f.ox = k->ox;
    f.oy = k->oy;
    return f;
}

static int idle_parity(void)
{
    init_or_die();
    float *full = malloc(sizeof(float) * 4 * W * W);
    float *bare = malloc(sizeof(float) * 4 * W * W);
    int fail = 0;
    for (int c = 0; c < NICASES; c++) {
        const icase_t *k = &ICASES[c];
        const obk_home_frame_t f = idle_frame(k);
        compose_fresh(&f, s_px);
        ref_params_t p = ref_for(&f, k->t, k->e);
        ref_render(&p, full);
        p.ring_gain = 0.0f;
        ref_render(&p, bare);
        fail |= compare(k->name, full, bare);
    }
    free(full);
    free(bare);
    return fail;
}

/* ---------------- rotation carry ---------------- */

/* A step too small to show must not move a ring by a whole cell. Ring 1 turns
 * backwards, so from frac 0 a tiny step lands a hair below zero, and
 * frac - floor(frac) rounds up to exactly 1.0f. */
static int rotcarry(void)
{
    int fail = 0;
    for (int k = 0; k < 3; k++) {
        obk_home_rot_t rot[3];
        for (int j = 0; j < 3; j++) {
            rot[j] = (obk_home_rot_t){ .cells = 10, .frac = 0.0f };
        }
        obk_home_rot_advance(rot, 0.0f, 1e-9f);
        const double moved = (rot[k].cells + (double)rot[k].frac) - 10.0;
        if (fabs(moved) > 0.01) {
            printf("rotcarry: ring %d moved %.3f cells on a 1 ns step\n", k, moved);
            fail = 1;
        }
    }
    printf("rotcarry %s\n", fail ? "FAILED" : "ok");
    return fail;
}

/* ---------------- incremental frames ---------------- */

static int seq(void)
{
    init_or_die();
    static uint16_t prev[W * W], want[W * W], fresh[W * W];
    lv_area_t areas[32];
    obk_home_rot_t rot[3];
    obk_home_rot_set(rot, 7.0, 0.0f);
    memset(s_px, 0, sizeof s_px);
    obk_home_restart();
    int fail = 0, max_areas = 0;
    double sum_inv = 0, sum_glow = 0, sum_dot = 0, sum_areas = 0;
    int n_loop = 0;
    int spec_frames = 0;
    double spec_px = 0, spec_inv = 0, spec_areas = 0;
    float eg = 0.0f, er = 0.0f;
    const float dt = 1.0f / 15.0f;
    obk_home_frame_t f = { 0 };
    for (int i = 0; i < 60; i++) {
        const double t = 7.0 + i * dt;
        const float intro = fminf(1.0f, i * dt / 1.3f);
        /* Wanted energy: rest, then ready, then a voice going up and down. */
        const float want_e = i < 25 ? 0.0f : i < 35 ? 0.3f : 0.3f + 0.7f * (float)(0.5 + 0.5 * sin(i * 0.9));
        er += (want_e - er) * (1.0f - expf(-(want_e > er ? 20.0f : 5.0f) * dt));
        eg += (want_e - eg) * (1.0f - expf(-5.0f * dt));
        obk_home_rot_advance(rot, eg, dt);
        f = (obk_home_frame_t){ .t = t, .e_glow = eg, .e_ring = er, .intro = intro };
        memcpy(f.rot, rot, sizeof rot);
        if (s_seq_idle) {
            /* From frame 30 the idle clock: the rings dim to 70 % over 15
             * frames and their centre drifts, far faster than the real 3 px
             * over 17 and 23 minutes, so that it moves every frame. */
            const float k = i < 30 ? 0.0f : fminf(1.0f, (i - 29) / 15.0f);
            f.dim = 0.3f * k * k * (3.0f - 2.0f * k);
            f.ox = i < 30 ? 0.0f : 3.0f * (float)sin((i - 29) * 0.31);
            f.oy = i < 30 ? 0.0f : 3.0f * (float)sin((i - 29) * 0.23);
        }
        if (s_seq_spec) {
            /* Listening from frame 20 to 44: fades in over 4 frames with a
             * moving voice, then out over 5, and stays off (nothing left). */
            const float gain = i < 20 ? 0.0f : i < 45 ? fminf(1.0f, (i - 19) / 4.0f) : fmaxf(0.0f, 1.0f - (i - 44) / 5.0f);
            const float v = (float)(0.5 + 0.5 * sin(i * 0.7));
            f.spec = (obk_home_spec_t){ gain, v * 0.9f, (float)(0.5 + 0.5 * sin(i * 1.3)), 1.0f - v, v, i * dt,
                                        0.04f * i * dt };
        }
        memcpy(prev, s_px, sizeof prev);
        const int na = obk_home_compose(s_px, W, &f, areas, 26);
        obk_home_stats_t st;
        obk_home_last_stats(&st);
        max_areas = na > max_areas ? na : max_areas;
        if (s_seq_spec) {
            spec_frames += st.spec_n > 0;
            spec_px += st.spec_px;
            spec_inv += st.spec_inv_px;
            spec_areas += st.spec_n > 0 ? st.spec_areas : 0;
            if (f.spec.gain <= 0.0f && st.spec_n != 0) {
                printf("seq[frame %d] FAILED: spectrum gain 0 but %u of its dots drawn\n", i, st.spec_n);
                fail = 1;
            }
            if (f.spec.gain > 0.0f && st.spec_n == 0) {
                printf("seq[frame %d] FAILED: spectrum gain %.2f but none of its dots drawn\n", i, (double)f.spec.gain);
                fail = 1;
            }
        }
        if (intro >= 1.0f) {
            sum_inv += st.inv_px;
            sum_glow += st.glow_px;
            sum_dot += st.dot_px;
            sum_areas += na;
            n_loop++;
        }
        /* Every changed pixel inside some area. */
        int outside = 0;
        for (int y = 0; y < W; y++) {
            for (int x = 0; x < W; x++) {
                if (s_px[y * W + x] == prev[y * W + x]) {
                    continue;
                }
                int in = 0;
                for (int a = 0; a < na && !in; a++) {
                    in = x >= areas[a].x1 && x <= areas[a].x2 && y >= areas[a].y1 && y <= areas[a].y2;
                }
                outside += !in;
            }
        }
        /* No dot left behind: the canvas is the gradient as each row was last
         * drawn (the raster's host-only copy) plus this frame's dots, and
         * black off the glass. */
        const uint16_t *g = obk_home_test_glow();
        for (int y = 0; y < W; y++) {
            for (int x = 0; x < W; x++) {
                want[y * W + x] = (g != NULL && in_glass(x, y)) ? g[y * W + x] : 0;
            }
        }
        obk_home_test_redots(want, W, &f);
        int ghosts = 0;
        for (int p = 0; p < W * W; p++) {
            ghosts += want[p] != s_px[p];
        }
        if (outside || ghosts || na > 26) {
            printf("seq[frame %d] FAILED (%d changed px outside the areas, %d px differ from gradient + dots, %d areas)\n",
                   i, outside, ghosts, na);
            fail = 1;
        }
    }
    /* With one stripe the gradient is redrawn every frame, so the incremental
     * canvas is exactly a fresh frame. */
    int same = -1;
    if (s_cfg.stripes == 1) {
        compose_fresh(&f, fresh);
        same = memcmp(fresh, s_px, sizeof fresh) == 0;
        fail |= !same;
    }
    printf("seq[stripes %d%s,s%d%s] %s (60 frames; max %d areas; loop mean: %.0f px invalidated = %.1f%% of the panel in %.1f areas, "
           "%.0f gradient px, %.0f dot px)%s\n",
           s_cfg.stripes, s_cfg.glow ? "" : ",rings", s_cfg.dot_scale_pct, s_seq_idle ? ",idle" : "",
           fail ? "FAILED" : "ok", max_areas, sum_inv / n_loop,
           100.0 * sum_inv / n_loop / (W * W), sum_areas / n_loop, sum_glow / n_loop, sum_dot / n_loop,
           same < 0 ? "" : same ? "; last frame equals a fresh one" : "; last frame DIFFERS from a fresh one");
    if (s_seq_spec) {
        printf("seq[spectrum%s] %d frames with it up, a frame: %.0f of its dot px, %.0f px and %.1f areas more invalidated\n",
               s_cfg.glow ? "" : ",rings", spec_frames, spec_frames ? spec_px / spec_frames : 0,
               spec_frames ? spec_inv / spec_frames : 0, spec_frames ? spec_areas / spec_frames : 0);
    }
    return fail;
}

/* ---------------- an overlay over the rings, then wiped ---------------- */

/*
 * ui.c draws over the face's canvas after it (the rim's status word, the
 * Wi-Fi bars) and wipes that with black when it goes. A box of overlay ink
 * across ring 0 at 12 o'clock (where the rim's word sits) for 20 frames, then
 * wiped once: with the rings alone the very next frame is black plus that
 * frame's dots, and stays so for 600 frames (40 s); with the glow, the
 * gradient as drawn plus the dots within a stripe cycle (cfg.stripes frames)
 * and from then on. Never any of the overlay's ink again.
 */
static int overlay(void)
{
    init_or_die();
    static uint16_t want[W * W];
    lv_area_t areas[32];
    const uint16_t INK = 0xF81F;
    const int bx0 = 233 - 50, bx1 = 233 + 50, by0 = 233 - 200, by1 = 233 - 170;
    memset(s_px, 0, sizeof s_px);
    obk_home_restart();
    obk_home_frame_t f = { .t = 7.0, .e_glow = 0.3f, .e_ring = 0.3f, .intro = 1.0f };
    obk_home_rot_set(f.rot, 7.0, 0.3f);
    const int wipe = 20, after = 600;
    const int limit = s_cfg.glow ? s_cfg.stripes : 1; /* frames after the wipe it may take */
    int fail = 0, clean_from = -1, worst_ink = 0, covered = 0;
    for (int i = 0; i <= wipe + after; i++) {
        f.t += 1.0 / 15.0;
        obk_home_rot_advance(f.rot, 0.3f, 1.0f / 15.0f);
        obk_home_compose(s_px, W, &f, areas, 26);
        if (i < wipe) {
            for (int y = by0; y <= by1; y++) {
                for (int x = bx0; x <= bx1; x++) {
                    covered += s_px[y * W + x] != 0 && s_px[y * W + x] != INK && i == wipe - 1;
                    s_px[y * W + x] = INK;
                }
            }
            continue;
        }
        if (i == wipe) {
            for (int y = by0; y <= by1; y++) {
                memset(&s_px[y * W + bx0], 0, (size_t)(bx1 - bx0 + 1) * sizeof(uint16_t));
            }
            continue;
        }
        /* The field alone: the gradient as drawn (or black) and this frame's dots. */
        const uint16_t *g = obk_home_test_glow();
        for (int y = 0; y < W; y++) {
            for (int x = 0; x < W; x++) {
                want[y * W + x] = (g != NULL && in_glass(x, y)) ? g[y * W + x] : 0;
            }
        }
        obk_home_test_redots(want, W, &f);
        int ink = 0, off = 0;
        for (int p = 0; p < W * W; p++) {
            ink += s_px[p] == INK;
            off += s_px[p] != want[p];
        }
        worst_ink = ink > worst_ink ? ink : worst_ink;
        const int k = i - wipe;
        if (off == 0) {
            clean_from = clean_from < 0 ? k : clean_from;
        } else if (clean_from >= 0 || k >= limit) {
            if (!fail) {
                printf("overlay[frame %d after the wipe] FAILED: %d px off the field (%d of them the overlay's ink)\n", k,
                       off, ink);
            }
            fail = 1;
        }
    }
    fail |= clean_from < 0 || clean_from > limit || covered == 0;
    printf("overlay[%s,gain %d] %s (the field drew %d px into its box on its last frame; after the wipe the field alone from frame %d "
           "on, allowed %d; at most %d px of its ink on a frame)\n",
           s_cfg.glow ? "glow" : "rings", s_cfg.ring_gain_pct, fail ? "FAILED" : "ok", covered, clean_from, limit,
           worst_ink);
    return fail;
}

/* ---------------- pictures ---------------- */

static void widen(const uint16_t *px, uint8_t *rgb, int n)
{
    for (int i = 0; i < n; i++) {
        const uint16_t v = px[i];
        rgb[i * 3 + 0] = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
        rgb[i * 3 + 1] = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
        rgb[i * 3 + 2] = (uint8_t)((v & 0x1F) * 255 / 31);
    }
}

static void ref_to_rgb(const float *f, uint8_t *rgb, int n, const float bg[3])
{
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < 3; c++) {
            float v = f[i * 4 + c] + bg[c] * (1.0f - f[i * 4 + 3]);
            int q = (int)lrintf(v * 255.0f);
            rgb[i * 3 + c] = (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : q);
        }
    }
}

static int write_file(const char *path, const void *data, size_t n)
{
    FILE *o = fopen(path, "wb");
    if (o == NULL || fwrite(data, 1, n, o) != n) {
        fprintf(stderr, "cannot write %s\n", path);
        if (o) {
            fclose(o);
        }
        return 1;
    }
    fclose(o);
    return 0;
}

static int states(const char *dir)
{
    init_or_die();
    static uint8_t rgb[W * W * 3];
    int rc = 0;
    for (int c = 0; c < NCASES && rc == 0; c++) {
        const pcase_t *k = &CASES[c];
        const obk_home_frame_t f = frame_at(k->t, k->eg, k->er, k->intro, k->rot_e);
        compose_fresh(&f, s_px);
        widen(s_px, rgb, W * W);
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rgb", dir, k->name);
        rc = write_file(path, rgb, sizeof rgb);
    }
    for (int c = 0; c < NSCASES && rc == 0; c++) {
        const obk_home_frame_t f = spec_frame(&SCASES[c]);
        compose_fresh(&f, s_px);
        widen(s_px, rgb, W * W);
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rgb", dir, SCASES[c].name);
        rc = write_file(path, rgb, sizeof rgb);
    }
    for (int c = 0; c < NICASES && rc == 0; c++) {
        const obk_home_frame_t f = idle_frame(&ICASES[c]);
        compose_fresh(&f, s_px);
        widen(s_px, rgb, W * W);
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rgb", dir, ICASES[c].name);
        rc = write_file(path, rgb, sizeof rgb);
    }
    return rc;
}

/* Device and reference for the sheet's puck row: DIR/dev_<name>.rgb, DIR/ref_<name>.rgb. */
static int puck(const char *dir)
{
    init_or_die();
    static uint8_t rgb[W * W * 3];
    float *ref = malloc(sizeof(float) * 4 * W * W);
    const float black[3] = { 0, 0, 0 };
    int rc = 0;
    for (int c = 0; c < NCASES && rc == 0; c++) {
        const pcase_t *k = &CASES[c];
        const obk_home_frame_t f = frame_at(k->t, k->eg, k->er, k->intro, k->rot_e);
        compose_fresh(&f, s_px);
        widen(s_px, rgb, W * W);
        char path[512];
        snprintf(path, sizeof path, "%s/dev_%s.rgb", dir, k->name);
        rc |= write_file(path, rgb, sizeof rgb);
        const ref_params_t p = ref_for(&f, k->t, k->rot_e);
        ref_render(&p, ref);
        ref_to_rgb(ref, rgb, W * W, black);
        snprintf(path, sizeof path, "%s/ref_%s.rgb", dir, k->name);
        rc |= write_file(path, rgb, sizeof rgb);
    }
    free(ref);
    return rc;
}

/* The video's layout, measured from its rings (host/obk_home.sh): centre and R
 * in video pixels, dpr 2, the page's dark background. */
#define VW 1464
#define VH 1158
#define V_CX 721.3f
#define V_CY 570.2f
#define V_R 403.0f
static const float PAGE_BG[3] = { 10 / 255.0f, 17 / 255.0f, 22 / 255.0f };

static void web_render(double t, float intro, float e, uint8_t *rgb)
{
    ref_params_t p = { 0 };
    p.w = VW;
    p.h = VH;
    p.cx = V_CX;
    p.cy = VH - V_CY;
    p.r0 = V_R;
    p.dot_s = 2.0f;
    p.t = t;
    p.intro = intro;
    p.e_glow = p.e_ring = e;
    p.glow_gain = p.ring_gain = 1.0f;
    p.glow = 1;
    p.grain = 1;
    float *f = malloc(sizeof(float) * 4 * VW * VH);
    ref_render(&p, f);
    ref_to_rgb(f, rgb, VW * VH, PAGE_BG);
    free(f);
}

/* ---------------- the contact sheet ---------------- */

/* A 5x7 font for the labels: digits, capitals, and . = - : / ( ) % space. */
static const char FONT_CH[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.=-:/()% ";
static const uint8_t FONT[][7] = {
    { 14, 17, 19, 21, 25, 17, 14 }, { 4, 12, 4, 4, 4, 4, 14 }, { 14, 17, 1, 2, 4, 8, 31 },
    { 31, 2, 4, 2, 1, 17, 14 }, { 2, 6, 10, 18, 31, 2, 2 }, { 31, 16, 30, 1, 1, 17, 14 },
    { 6, 8, 16, 30, 17, 17, 14 }, { 31, 1, 2, 4, 8, 8, 8 }, { 14, 17, 17, 14, 17, 17, 14 },
    { 14, 17, 17, 15, 1, 2, 12 }, { 14, 17, 17, 31, 17, 17, 17 }, { 30, 17, 17, 30, 17, 17, 30 },
    { 14, 17, 16, 16, 16, 17, 14 }, { 28, 18, 17, 17, 17, 18, 28 }, { 31, 16, 16, 30, 16, 16, 31 },
    { 31, 16, 16, 30, 16, 16, 16 }, { 14, 17, 16, 23, 17, 17, 15 }, { 17, 17, 17, 31, 17, 17, 17 },
    { 14, 4, 4, 4, 4, 4, 14 }, { 7, 2, 2, 2, 2, 18, 12 }, { 17, 18, 20, 24, 20, 18, 17 },
    { 16, 16, 16, 16, 16, 16, 31 }, { 17, 27, 21, 21, 17, 17, 17 }, { 17, 17, 25, 21, 19, 17, 17 },
    { 14, 17, 17, 17, 17, 17, 14 }, { 30, 17, 17, 30, 16, 16, 16 }, { 14, 17, 17, 17, 21, 18, 13 },
    { 30, 17, 17, 30, 20, 18, 17 }, { 15, 16, 16, 14, 1, 1, 30 }, { 31, 4, 4, 4, 4, 4, 4 },
    { 17, 17, 17, 17, 17, 17, 14 }, { 17, 17, 17, 17, 17, 10, 4 }, { 17, 17, 17, 21, 21, 21, 10 },
    { 17, 17, 10, 4, 10, 17, 17 }, { 17, 17, 10, 4, 4, 4, 4 }, { 31, 1, 2, 4, 8, 16, 31 },
    { 0, 0, 0, 0, 0, 12, 12 }, { 0, 0, 31, 0, 31, 0, 0 }, { 0, 0, 0, 31, 0, 0, 0 },
    { 0, 12, 12, 0, 12, 12, 0 }, { 1, 2, 2, 4, 8, 8, 16 }, { 2, 4, 8, 8, 8, 4, 2 },
    { 8, 4, 2, 2, 2, 4, 8 }, { 24, 25, 2, 4, 8, 19, 3 }, { 0, 0, 0, 0, 0, 0, 0 },
};

typedef struct {
    int w, h;
    uint8_t *rgb;
} img_t;

static void text(img_t *im, int x, int y, int scale, const char *s)
{
    for (; *s; s++, x += 6 * scale) {
        const char *p = strchr(FONT_CH, *s >= 'a' && *s <= 'z' ? *s - 32 : *s);
        if (p == NULL) {
            continue;
        }
        const uint8_t *g = FONT[p - FONT_CH];
        for (int r = 0; r < 7; r++) {
            for (int c = 0; c < 5; c++) {
                if (!(g[r] & (16 >> c))) {
                    continue;
                }
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        const int px = x + c * scale + dx, py = y + r * scale + dy;
                        if (px >= 0 && px < im->w && py >= 0 && py < im->h) {
                            memset(&im->rgb[((size_t)py * im->w + px) * 3], 230, 3);
                        }
                    }
                }
            }
        }
    }
}

/* Area-average src's (sx, sy, sw, sh) into dst at (dx, dy), dw x dh. */
static void blit(img_t *dst, int dx, int dy, int dw, int dh, const uint8_t *src, int srcw, int sx, int sy,
                 int sw, int sh)
{
    for (int y = 0; y < dh; y++) {
        const double y0 = sy + (double)y * sh / dh, y1 = sy + (double)(y + 1) * sh / dh;
        for (int x = 0; x < dw; x++) {
            const double x0 = sx + (double)x * sw / dw, x1 = sx + (double)(x + 1) * sw / dw;
            double acc[3] = { 0, 0, 0 }, wsum = 0;
            for (int yy = (int)floor(y0); yy < (int)ceil(y1); yy++) {
                const double wy = fmin(y1, yy + 1) - fmax(y0, yy);
                for (int xx = (int)floor(x0); xx < (int)ceil(x1); xx++) {
                    const double wx = fmin(x1, xx + 1) - fmax(x0, xx);
                    const uint8_t *p = &src[((size_t)yy * srcw + xx) * 3];
                    for (int c = 0; c < 3; c++) {
                        acc[c] += p[c] * wx * wy;
                    }
                    wsum += wx * wy;
                }
            }
            uint8_t *o = &dst->rgb[((size_t)(dy + y) * dst->w + dx + x) * 3];
            for (int c = 0; c < 3; c++) {
                o[c] = (uint8_t)lrint(acc[c] / wsum);
            }
        }
    }
}

static uint8_t *load(const char *path, size_t n)
{
    uint8_t *b = malloc(n);
    FILE *f = fopen(path, "rb");
    if (f == NULL || fread(b, 1, n, f) != n) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(1);
    }
    fclose(f);
    return b;
}

/* The web's clock in the video: the rings' phases at frames 120, 270, 570 and
 * 990 put uTime at 7 + frame / 30 + 0.05 (within 0.06 s), so the field mounted
 * about 1.5 frames before the recording starts. uIntro starts with the clock,
 * (uTime - 7) / 1.3; the page itself fades in over the first half second,
 * which dims the video's intro frames and the reference's do not have. */
static double video_t(int frame)
{
    return 7.0 + frame / 30.0 + 0.05;
}

static int sheet(const char *vid, const char *out)
{
    static const int INTRO_F[] = { 3, 10, 18, 26, 38 };
    static const int LOOP_F[] = { 120, 270, 570, 780, 990 };
    const int T = 232, GAP = 8, LAB = 30;
    /* The square the rings fill, in video pixels. */
    const int CS = (int)(2 * 1.33f * V_R), CX0 = (int)(V_CX - CS / 2), CY0 = (int)(V_CY - CS / 2);
    img_t im;
    im.w = 10 * T + 9 * GAP + 2 * GAP;
    const int puck_t = 466;
    im.h = 2 * (T + LAB + GAP) + (LAB + 320 + GAP) + (LAB + puck_t + GAP) * 2 + 2 * GAP + 40;
    im.rgb = calloc((size_t)im.w * im.h, 3);
    uint8_t *web = malloc((size_t)VW * VH * 3);
    char path[512], lab[96];
    int y = GAP;
    text(&im, GAP, y, 3, "OPENBOT HOME FIELD - VIDEO (LEFT OF EACH PAIR) AGAINST THE C REFERENCE (RIGHT)");
    y += 40;

    for (int row = 0; row < 2; row++) {
        const int *fr = row ? LOOP_F : INTRO_F;
        for (int i = 0; i < 5; i++) {
            const int f = fr[i];
            const double t = video_t(f);
            const float intro = row ? 1.0f : fminf(1.0f, (float)((t - 7.0) / 1.3));
            snprintf(path, sizeof path, "%s/f%04d.rgb", vid, f);
            uint8_t *v = load(path, (size_t)VW * VH * 3);
            web_render(t, intro, 0.0f, web);
            const int x = GAP + i * 2 * (T + GAP);
            snprintf(lab, sizeof lab, row ? "F%d T=%.2f" : "F%d INTRO=%.2f", f, row ? t : intro);
            text(&im, x, y + 4, 2, lab);
            blit(&im, x, y + LAB, T, T, v, VW, CX0, CY0, CS, CS);
            blit(&im, x + T + GAP, y + LAB, T, T, web, VW, CX0, CY0, CS, CS);
            free(v);
        }
        y += T + LAB + GAP;
    }

    /* The rings close up: the top arc (periwinkle) and the bottom arc (pink),
     * video above reference, 1.5x. */
    {
        const int f = 270;
        snprintf(path, sizeof path, "%s/f%04d.rgb", vid, f);
        uint8_t *v = load(path, (size_t)VW * VH * 3);
        web_render(video_t(f), 1.0f, 0.0f, web);
        text(&im, GAP, y + 4, 2, "RINGS 1.5X AT F270 - VIDEO ABOVE, REFERENCE BELOW - TOP ARC, BOTTOM ARC, UPPER LEFT ARC");
        const int crops[3][4] = {
            { 561, 50, 400, 100 }, { 521, 980, 400, 100 }, { 230, 180, 400, 100 },
        };
        for (int i = 0; i < 3; i++) {
            const int x = GAP + i * (600 + 3 * GAP);
            blit(&im, x, y + LAB, 600, 150, v, VW, crops[i][0], crops[i][1], crops[i][2], crops[i][3]);
            blit(&im, x, y + LAB + 160, 600, 150, web, VW, crops[i][0], crops[i][1], crops[i][2], crops[i][3]);
        }
        free(v);
        y += LAB + 320 + GAP;
    }

    /* The puck at 1:1: device on top, reference below. */
    static const char *const PUCK[] = { "rest", "ready", "voice", "intro03", "intro06" };
    static const char *const PUCK_LAB[] = { "E=0", "E=0.3", "E=1", "INTRO=0.3", "INTRO=0.6" };
    for (int row = 0; row < 2; row++) {
        char head[96];
        snprintf(head, sizeof head, "PUCK DEVICE RENDERER (RGB565) - R=%d DOT SCALE %.3f", s_cfg.r_px, (double)dot_s());
        text(&im, GAP, y + 4, 2, row ? "PUCK REFERENCE (FLOAT)" : head);
        for (int i = 0; i < 5; i++) {
            snprintf(path, sizeof path, "%s/%s_%s.rgb", out, row ? "ref" : "dev", PUCK[i]);
            uint8_t *p = load(path, (size_t)W * W * 3);
            const int x = GAP + i * (puck_t + 10);
            blit(&im, x, y + LAB, puck_t, puck_t, p, W, 0, 0, W, W);
            if (row == 0) {
                text(&im, x + 180, y + LAB + 4, 2, PUCK_LAB[i]);
            }
            free(p);
        }
        y += LAB + puck_t + GAP;
    }
    snprintf(path, sizeof path, "%s/sheet.rgb", out);
    int rc = write_file(path, im.rgb, (size_t)im.w * im.h * 3);
    printf("%d %d\n", im.w, im.h);
    free(web);
    free(im.rgb);
    return rc;
}

int main(int argc, char **argv)
{
    int a = 1;
    for (; a < argc && strncmp(argv[a], "--", 2) == 0; a++) {
        if (strcmp(argv[a], "--rings") == 0) {
            s_cfg.glow = false;
        } else if (strcmp(argv[a], "--stripes") == 0 && a + 1 < argc) {
            s_cfg.stripes = atoi(argv[++a]);
        } else if (strcmp(argv[a], "--scale") == 0 && a + 1 < argc) {
            s_cfg.dot_scale_pct = atoi(argv[++a]);
        } else if (strcmp(argv[a], "--gain") == 0 && a + 1 < argc) {
            s_cfg.ring_gain_pct = atoi(argv[++a]);
        } else if (strcmp(argv[a], "--spec") == 0) {
            s_seq_spec = 1;
        } else if (strcmp(argv[a], "--idle") == 0) {
            s_seq_idle = 1;
        } else {
            fprintf(stderr, "unknown option %s\n", argv[a]);
            return 2;
        }
    }
    const char *mode = a < argc ? argv[a] : "";
    if (strcmp(mode, "parity") == 0) {
        return parity();
    }
    if (strcmp(mode, "seq") == 0) {
        return seq();
    }
    if (strcmp(mode, "overlay") == 0) {
        return overlay();
    }
    if (strcmp(mode, "rotcarry") == 0) {
        return rotcarry();
    }
    if (strcmp(mode, "specparity") == 0) {
        return spec_parity();
    }
    if (strcmp(mode, "idleparity") == 0) {
        return idle_parity();
    }
    if (strcmp(mode, "states") == 0 && a + 1 < argc) {
        return states(argv[a + 1]);
    }
    if (strcmp(mode, "puck") == 0 && a + 1 < argc) {
        return puck(argv[a + 1]);
    }
    if (strcmp(mode, "web") == 0 && a + 4 < argc) {
        static uint8_t rgb[VW * VH * 3];
        web_render(atof(argv[a + 1]), (float)atof(argv[a + 2]), (float)atof(argv[a + 3]), rgb);
        return write_file(argv[a + 4], rgb, sizeof rgb);
    }
    if (strcmp(mode, "sheet") == 0 && a + 2 < argc) {
        return sheet(argv[a + 1], argv[a + 2]);
    }
    fprintf(stderr, "usage: obk_home_tool [--rings] [--stripes N] [--scale PCT] [--gain PCT] [--spec] [--idle] "
                    "parity | specparity | idleparity | seq | overlay | rotcarry | states DIR | puck DIR | web T INTRO E OUT | sheet VIDDIR OUTDIR\n");
    return 2;
}
