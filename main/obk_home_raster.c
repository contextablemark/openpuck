/*
 * OpenBot's home field, drawn on the puck. A port of HOME_FIELD_FRAGMENT
 * (OpenBot's app/src/lib/home-field.ts) in the dark theme, centred on the
 * panel, checked against host/obk_home_ref.c by host/obk_home.sh.
 *
 * THE GRADIENT. Four Gaussian blobs in the palette's colours, mixed toward
 * white and faded by exp(-rn^2). It is smooth over a hundred pixels, so it is
 * evaluated on an 8 px grid and stretched bilinearly (the stretch's error is
 * under a hundredth of an 8-bit level); every exp is separable, so a grid row
 * costs one divide per point. The stretch is dithered to RGB565 with a 4x4
 * Bayer matrix: the gradient is faint (alpha 0.18), and plain rounding would
 * show seven bands of red across it.
 *
 * It drifts slowly, so it is redrawn a stripe at a time (cfg.stripes frames
 * for the whole disc), straight into the canvas. A stripe whose energy has
 * moved more than STRIPE_E_TOL since it was drawn is redrawn at once, and
 * everything is redrawn while the intro plays, so no seam between stripes is
 * ever more than a fraction of a step.
 *
 * THE RINGS. 84, 74 and 64 dots, each the shader's own: the shader picks, per
 * pixel, the dot of the nearest angular cell, and here each dot is a sprite
 * drawn over its box. They are the same thing wherever a dot's sprite stays
 * inside its cell, which is everywhere but the seam at 9 o'clock: there the
 * shader's atan2 wraps, the cell's index jumps by n, and the dot is split
 * between two identities along the axis. The two seam sprites, and every
 * sprite when the dots are scaled up enough to reach a cell's edge, test
 * which cell each pixel falls in, as the shader does: against the cell's two
 * edges (a cross product each, stepped along the row) and, at the seam, which
 * side of the axis the pixel is.
 *
 * A dot's pixels are, row by row, the run where the squared distance d2 is
 * under hi^2; the runs are worked out with the sprite list. Its profile,
 * 1 - smoothstep(lo, hi, d), is read from two tables built once for the
 * build's dot scale: d from d2 (sqrt in Q12, interpolated on a 1/64 px^2
 * step), then the profile from d - lo (1/1024 px steps; hi - lo is 2.1 dot_s
 * for every dot). d2 is stepped along the row in integers, and the blend is
 * fixed point (Q24), dithered as the gradient is. Nothing per pixel is
 * floating point.
 *
 * ERASING. With the glow, before a dot's run is drawn, what the canvas holds
 * there is copied aside; next frame the copies go back, latest dot first,
 * which leaves the canvas exactly as it was before any of them. Where the
 * gradient has just been redrawn there is nothing to put back. Without the
 * glow nothing is copied: under the dots is black, so last frame's runs are
 * written black. Putting copies back there would also put back whatever ui.c
 * drew over the canvas after the face (the rim's status word, the Wi-Fi bars)
 * once it has wiped it, as dot-shaped litter for good; with the glow, the
 * same litter lasts only until its stripe is next redrawn (at most
 * cfg.stripes frames). The layers drawn after the field, the caption and the
 * idle clock's text, stay inside ring 0, where no ring dot reaches. It is done
 * band by band (48 rows): erase, then draw, while those rows are in the
 * cache. Only the boxes the dots touched are invalidated: per band, one box
 * each side of the centre, so a frame lists at most about twenty areas (LVGL
 * keeps 32 before giving up and redrawing the screen).
 *
 * The rings' identities (the shader's idx) come from the ring's whole cells
 * turned, so the dots that pass the seam are reborn there exactly as on the
 * web. Their hashes are the shader's, evaluated as a GPU with an accurate sin
 * does; the dots match the web's one for one.
 *
 * THE SPECTRUM RING (obk_home_spec_t) is not the web's: it is the puck's own
 * mark for the user speaking, 48 spokes of up to three dots round 0.6 R. Its
 * dots are sprites like the rings', appended to the same list after them, so
 * they are erased, drawn and invalidated by the same code: per band either in
 * the rings' side boxes or as one box round the whole spectrum ring, whichever
 * is fewer pixels that frame. With its gain at 0 it adds no sprite and no
 * work. host/obk_home_ref.c holds its float reference.
 *
 * THE IDLE CLOCK (face_obk_home.c) draws the same rings dimmer, at 1 - dim of
 * their alpha, with their centre drifting a few pixels (ox, oy) against
 * burn-in. Both are zero in a session, where they change nothing.
 */

#include "obk_home_raster.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "obk_home";

/* The gradient's grid step (pixels) and its shift. */
#define GS 8
#define GSH 3

/* Invalidation bands: 48 rows, three of DRAW_ROWS. */
#define BAND_ROWS 48

/* A stripe is redrawn out of turn once its energy is this far from the frame's.
 * 0.25 moves the gradient's peak by 0.18 x 0.35 x 0.25 = 0.016, half an RGB565
 * step of blue at most, which the dither spreads out of sight. */
#define STRIPE_E_TOL 0.25f

/* The intro grows the gradient until 0.8 (R) and fades it in until 0.7, so
 * the whole of it changes every frame; meanwhile alternate frames redraw
 * alternate rows, each row a frame behind its neighbours at most (at the
 * fastest, mid-fade, about half an RGB565 step: the dither's own size). After
 * that only the rings are still drawing in, and the gradient is redrawn a
 * stripe at a time again, after one last whole frame at or past 0.8. */
#define GLOW_INTRO_END 0.8f

/* Sprites per frame: 85 + 75 + 65 with the seam doubled, and room; and the
 * spectrum ring's, when it is built in. */
#define MAX_SPRITES 240
#define SPEC_SPRITES (OBK_HOME_SPOKES * OBK_HOME_SPOKE_DOTS)

/* The web's R is about 200 CSS px; the dots keep that proportion to R. */
#define WEB_R_CSS 200.0f

/* The profile tables. Squared distances are Q16 px^2 and D[] steps 2^-6 px^2,
 * so its index is d2 >> 10; D[] holds sqrt in Q12 px. E[] steps 2^-10 px of
 * d - lo, and holds 1 - smoothstep in Q12, as does every alpha below; it is
 * led by as many 1s as lo can be long, so each dot indexes it at d - lo by
 * starting e_pad - lo in, and d < lo needs no clamp. */
#define D_SH 10
#define ONE_Q12 4096

/* The longest run of a dot on a row: 2 hi + 1 for hi up to 3.5 dot_s, and
 * dot_s is at most 200 / 200 x 300 % (Kconfig's ranges): 22. */
#define MAX_RUN 32

/* sprite_t.own: test each pixel's cell, and at the seam keep one side of the
 * axis (GL y up, as atan2 sees it). */
#define OWN_CELL 1
#define OWN_UPPER 2
#define OWN_LOWER 4

/* HOME_FIELD_COLORS: periwinkle c2, c1, c3, AgentOrb's pink, mint c1. */
static const float C[5][3] = {
    { 0x74 / 255.0f, 0x80 / 255.0f, 0xf1 / 255.0f },
    { 0x8d / 255.0f, 0xc1 / 255.0f, 0xf1 / 255.0f },
    { 0x68 / 255.0f, 0x6f / 255.0f, 0xdf / 255.0f },
    { 0xf1 / 255.0f, 0x53 / 255.0f, 0xaa / 255.0f },
    { 0x23 / 255.0f, 0xd5 / 255.0f, 0xa2 / 255.0f },
};

/* RGB565 channel maxima. */
static const float CH_MAX[3] = { 31.0f, 63.0f, 31.0f };

/* 4x4 Bayer, thresholds (b + .5) / 16: in Q19 for the gradient's stretch,
 * (2b + 1) << 14, and in Q24 for the dots' blend, (2b + 1) << 19. */
#define BAYER_Q(b, q) ((2u * (b) + 1u) << ((q) - 5))
#define BAYER_ROW(q, a, b, c, d) { BAYER_Q(a, q), BAYER_Q(b, q), BAYER_Q(c, q), BAYER_Q(d, q) }
#define BAYER_TABLE(q)                                                                                     \
    { BAYER_ROW(q, 0, 8, 2, 10), BAYER_ROW(q, 12, 4, 14, 6), BAYER_ROW(q, 3, 11, 1, 9), BAYER_ROW(q, 15, 7, 13, 5) }
static const int32_t TH19[4][4] = BAYER_TABLE(19);
static const uint32_t TH24[4][4] = BAYER_TABLE(24);

/* One dot identity's hashes, kept while it is on screen. */
typedef struct {
    int32_t id;
    float jit;    /* (h1 - .5) .012: radius offset, in R */
    float size_u; /* 1.1 + 1.3 h2 (1 - .3 k): size, in dot_s */
    float opb;    /* (.55 + .45 h3)(1 - .3 k) */
    float sinb, cosb; /* of h3 * 6.2831, the twinkle's phase */
} dot_t;

typedef struct {
    int16_t x0, y0, x1, y1;
} rect_t;

/* One dot as drawn: everything the pixel loop needs, in fixed point. */
typedef struct {
    int32_t sxq, syq;   /* centre, screen pixels, Q8 */
    int32_t hi2;        /* outer edge squared, Q16 px^2: pixels with d2 < hi2 */
    int32_t eoff;       /* E[] for this dot: elut + eoff, by d in Q10 px */
    uint32_t a;         /* alpha before the profile, Q12 */
    uint32_t dc[3];     /* colour, Q12 RGB565 channel units */
    int32_t elx, ely;   /* the cell's edges as unit vectors (GL, Q16): */
    int32_t ehx, ehy;   /* angle ca - cell / 2 and ca + cell / 2 */
    uint32_t save;      /* where its runs' copies start in the frame's save[] */
    uint8_t own;        /* OWN_* */
} sprite_t;

/* A box row's run: len pixels from xs, copied aside at save + off. */
typedef struct {
    int16_t xs;
    uint16_t off, len;
} run_t;

/* One frame's dots: drawn this frame, erased next. */
typedef struct {
    sprite_t *spr;
    rect_t *box;
    run_t *run;     /* rows_cap per sprite, from its box's top row */
    uint16_t *save; /* what the runs covered */
    int n;
    int n_ring;     /* spr[0, n_ring) are the rings', [n_ring, n) the spectrum ring's */
    uint32_t saved; /* save[] used */
} dots_t;

/* A band's dirty box on one side of the centre; empty while x0 > x1. */
typedef struct {
    int16_t x0, y0, x1, y1;
} side_t;

typedef struct {
    int n;
    float cell;
    float ch, sh; /* cos and sin of half a cell */
    dot_t *cache; /* n + 4 slots, by identity mod n + 4 */
    float *cos_j, *sin_j; /* j = -n/2 - 1 .. n/2 + 1 */
} ring_t;

/* Which boxes touch each band, in drawing order: CSR over the bands. */
typedef struct {
    uint16_t *start; /* nb + 1 */
    uint16_t *idx;
} blist_t;

typedef struct {
    int w, h, gw, gh, nb;
    float cx, cy;     /* screen centre, pixels */
    int32_t ccxq, ccyq; /* the rings' centre this frame (cx + ox, cy + oy), Q8 */
    float r0, dot_s, glow_gain, ring_gain;
    bool glow;
    bool spectrum;
    int stripes;
    int max_spr;      /* sprites a frame has room for */
    /* The spectrum ring's spokes at rest: angle m 2 pi / 48, and each one's
     * flicker, 0.6 + 0.4 sin(t hz + ph). */
    float spoke_cos[OBK_HOME_SPOKES], spoke_sin[OBK_HOME_SPOKES];
    float spoke_hz[OBK_HOME_SPOKES], spoke_ph[OBK_HOME_SPOKES];

    int32_t *grid;      /* gw x gh x 3, Q16 RGB565 channel units */
    uint32_t *grid_at;  /* frame stamp per grid row */
    float *ex;          /* 5 x gw: four blobs and the falloff along x */
    float ay[4], R;     /* this frame's blob centres along y, and R */
    /* The grid's colour terms per channel: 0.9 C[i] for the four blobs' colours
     * and the 0.1 (the mix toward white), in Q16 RGB565 channel units, so
     * v = (a / S) sum_i K[i] w_i + a K[4]. */
    float K[3][5];
    int32_t *rowv;      /* gw x 3 values (Q19) and gw x 3 steps per row */
    int16_t *cell_c0, *cell_c1; /* per cell row: the grid columns its 8 rows need */
    int16_t *grid_c0, *grid_c1; /* per grid row: those of the cell rows above and below */
    int16_t *chord0, *chord1; /* the glass's pixels per row */
    int16_t *band_x0, *band_x1;
    ring_t ring[OBK_HOME_RINGS];
    dots_t dots[2];   /* [cur] this frame's, [!cur] last frame's */
    int cur;
    int rows_cap;     /* box rows a sprite can have */
    uint32_t save_cap;
    blist_t bl[2];    /* by band: last frame's dots, this frame's */
    uint16_t *dlut;   /* sqrt, Q12 px, by d2 >> D_SH */
    uint16_t *elut;   /* 1 (e_pad of them), then 1 - smoothstep, Q12, by (d - lo) in Q10 px */
    int e_pad;
    float *stripe_e;
    uint8_t *drawn;  /* per band: gradient redrawn this frame */
    int parity;      /* and in it, only the rows with y & 1 == parity (-1: every row) */
    side_t *sides;   /* per band, left then right: every dot's, then the rings' alone */
    bool last_full;  /* the last frame was drawn whole */
    uint32_t spec_build_us; /* build_spectrum's time in the last build_sprites */

    uint32_t frame;
    float last_intro; /* the intro the gradient was last drawn at */
#ifdef OBK_HOST_TEST
    obk_home_frame_t last; /* what obk_home_draw last drew */
    uint32_t draws;
    uint16_t *test_glow;   /* the gradient as drawn, a second copy */
#endif
    int next_stripe;
    bool full;
    obk_home_stats_t stats;
} raster_t;

/* The hot loops stay out of line: each is timed and counted on its own, and
 * none of them grows obk_home_compose's stack frame. */
#define OUT_OF_LINE __attribute__((noinline))

/* Keep v in a register as it is: stops the compiler hoisting loads out of an
 * unrolled run into registers it then has to spill. */
#define KEEP(v) __asm__("" : "+r"(v))
/* v's next value is not to be worked out before p: one pixel at a time, so
 * an unrolled run does not hold every pixel's values in registers at once. */
#define AFTER(v, p) __asm__("" : "+r"(v) : "r"(p))

/* Statics stay at a pointer: everything else is in the PSRAM pool. */
static raster_t *s_r;

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static inline float smoothstepf(float e0, float e1, float x)
{
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/* floorf for values well inside int's range, without the call. */
static inline int ifloor(float v)
{
    const int i = (int)v;
    return i - (v < (float)i);
}

static inline int ring_n(int k)
{
    return 84 - 10 * k;
}

static inline float ring_cell(int k)
{
    return 6.2831853f / (float)ring_n(k);
}

static inline double ring_speed(int k)
{
    return (k == 1 ? -1.0 : 1.0) * (0.045 + 0.015 * k);
}

/* fract(sin(n * 12.9898) * 43758.5453), rounding to float where a GPU does,
 * with a sin accurate to the float argument. volatile keeps each step rounded
 * (no fused multiply-add), so host and device agree to the bit. */
static float hash1(float n)
{
    volatile float arg = n * 12.9898f;
    volatile float s = (float)sin((double)arg);
    volatile float x = s * 43758.5453f;
    const float v = x;
    return v - floorf(v);
}

static void dot_fill(dot_t *d, int k, int32_t id)
{
    const float fi = (float)id, fk = (float)k;
    volatile float n2 = fi * 1.7f, n3 = fi * 3.3f;
    const float h1 = hash1(fi + fk * 97.0f), h2 = hash1(n2 + fk * 13.0f), h3 = hash1(n3 + fk * 5.0f);
    d->id = id;
    d->jit = (h1 - 0.5f) * 0.012f;
    d->size_u = 1.1f + 1.3f * h2 * (1.0f - 0.3f * fk);
    d->opb = (0.55f + 0.45f * h3) * (1.0f - 0.3f * fk);
    const double ph = (double)h3 * 6.2831;
    d->sinb = (float)sin(ph);
    d->cosb = (float)cos(ph);
}

static const dot_t *dot_get(ring_t *rg, int k, int32_t id)
{
    const int slots = rg->n + 4;
    int s = (int)(id % slots);
    s += s < 0 ? slots : 0;
    dot_t *d = &rg->cache[s];
    if (d->id != id) {
        dot_fill(d, k, id);
    }
    return d;
}

void obk_home_rot_set(obk_home_rot_t rot[OBK_HOME_RINGS], double t, float e)
{
    for (int k = 0; k < OBK_HOME_RINGS; k++) {
        const double x = ring_speed(k) * t * (1.0 + 1.2 * (double)e) / (6.2831853 / ring_n(k));
        const double c = floor(x);
        rot[k].cells = (int32_t)c;
        rot[k].frac = (float)(x - c);
        if (rot[k].frac >= 1.0f) { /* x - c rounded up to 1 */
            rot[k].frac = 0.0f;
            rot[k].cells++;
        }
    }
}

void obk_home_rot_advance(obk_home_rot_t rot[OBK_HOME_RINGS], float e, float dt)
{
    for (int k = 0; k < OBK_HOME_RINGS; k++) {
        float f = rot[k].frac + (float)ring_speed(k) * (1.0f + 1.2f * e) * dt / ring_cell(k);
        const float c = floorf(f);
        rot[k].cells += (int32_t)c;
        f -= c;
        if (f >= 1.0f) { /* f - c rounded up to 1: carry it, as rot_set does */
            f = 0.0f;
            rot[k].cells++;
        }
        rot[k].frac = f;
    }
}

static size_t align8(size_t v)
{
    return (v + 7) & ~(size_t)7;
}

esp_err_t obk_home_init(int w, int h, const obk_home_cfg_t *cfg)
{
    if (s_r != NULL) {
        return ESP_OK; /* tables only depend on the build; a retry keeps them */
    }
    if (w <= 0 || h <= 0 || cfg == NULL || cfg->r_px <= 0 || cfg->dot_scale_pct <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const int gw = (w + GS - 1) / GS + 1, gh = (h + GS - 1) / GS + 1;
    const int nb = (h + BAND_ROWS - 1) / BAND_ROWS;
    const int stripes = cfg->stripes < 1 ? 1 : cfg->stripes > nb ? nb : cfg->stripes;
    const float dot_s = (float)cfg->r_px / WEB_R_CSS * (float)cfg->dot_scale_pct / 100.0f;
    /* The biggest dot reaches 3.5 dot_s (size 2.4, edge 1.1); its soft edge is
     * 2.1 dot_s wide and its lo at most 1.4 dot_s. A bit over, for rounding. */
    const float hi_max = 3.5f * dot_s * 1.001f + 0.01f;
    if (2.0f * hi_max + 1.0f > (float)MAX_RUN) {
        return ESP_ERR_INVALID_ARG; /* outside Kconfig's ranges */
    }
    const int nd = (int)(hi_max * hi_max * 64.0f) + 3;
    const float wedge = 1.1f * dot_s + dot_s;
    const int e_pad = (int)ceilf(1.4f * dot_s * 1.001f * 1024.0f) + 4;
    const int ne = e_pad + (int)ceilf(wedge * 1024.0f) + 8;
    /* A box is at most 2 hi + 2 rows, so touches at most this many bands; and
     * a dot has at most pi (hi + 1/sqrt 2)^2 pixels (each pixel's square lies
     * within that of its centre). */
    const int rows_cap = (int)(2.0f * hi_max) + 3;
    const int max_spr = MAX_SPRITES + (cfg->spectrum ? SPEC_SPRITES : 0);
    const int bl_cap = max_spr * (rows_cap / BAND_ROWS + 2);
    /* Only the glow copies the dots' pixels aside (ERASING). */
    const uint32_t save_cap =
        cfg->glow ? (uint32_t)max_spr * (uint32_t)ceilf(3.1416f * (hi_max + 0.7072f) * (hi_max + 0.7072f)) : 0;

    size_t total = align8(sizeof(raster_t));
    const size_t o_grid = total;
    total += cfg->glow ? align8((size_t)gw * gh * 3 * sizeof(int32_t)) : 0;
    const size_t o_grid_at = total;
    total += align8((size_t)gh * sizeof(uint32_t));
    const size_t o_ex = total;
    total += align8((size_t)5 * gw * sizeof(float));
    const size_t o_rowv = total;
    total += align8((size_t)2 * gw * 3 * sizeof(int32_t));
    const size_t o_cellc = total;
    total += align8((size_t)4 * gh * sizeof(int16_t));
    const size_t o_chord = total;
    total += align8((size_t)2 * h * sizeof(int16_t));
    const size_t o_band = total;
    total += align8((size_t)2 * nb * sizeof(int16_t));
    size_t o_cache[OBK_HOME_RINGS], o_trig[OBK_HOME_RINGS];
    for (int k = 0; k < OBK_HOME_RINGS; k++) {
        o_cache[k] = total;
        total += align8((size_t)(ring_n(k) + 4) * sizeof(dot_t));
        o_trig[k] = total;
        total += align8((size_t)2 * (ring_n(k) + 3) * sizeof(float));
    }
    size_t o_spr[2], o_box[2], o_run[2], o_save[2], o_bl[2];
    for (int i = 0; i < 2; i++) {
        o_spr[i] = total;
        total += align8((size_t)max_spr * sizeof(sprite_t));
        o_box[i] = total;
        total += align8((size_t)max_spr * sizeof(rect_t));
        o_run[i] = total;
        total += align8((size_t)max_spr * rows_cap * sizeof(run_t));
        o_save[i] = total;
        total += align8((size_t)save_cap * sizeof(uint16_t));
        o_bl[i] = total;
        total += align8((size_t)((nb + 1) + bl_cap) * sizeof(uint16_t));
    }
    const size_t o_dlut = total;
    total += align8((size_t)nd * sizeof(uint16_t));
    const size_t o_elut = total;
    total += align8((size_t)ne * sizeof(uint16_t));
    const size_t o_se = total;
    total += align8((size_t)stripes * sizeof(float));
    const size_t o_drawn = total;
    total += align8((size_t)nb);
    const size_t o_sides = total;
    total += align8((size_t)4 * nb * sizeof(side_t));

    uint8_t *pool = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (pool == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the home field (%u B)", (unsigned)total);
        return ESP_ERR_NO_MEM;
    }
    memset(pool, 0, total);
    raster_t *r = (raster_t *)pool;
    r->w = w;
    r->h = h;
    r->gw = gw;
    r->gh = gh;
    r->nb = nb;
    r->cx = (float)w * 0.5f;
    r->cy = (float)h * 0.5f;
    r->r0 = (float)cfg->r_px;
    r->dot_s = dot_s;
    r->glow_gain = (float)cfg->glow_gain_pct / 100.0f;
    r->ring_gain = (float)cfg->ring_gain_pct / 100.0f;
    r->glow = cfg->glow;
    r->spectrum = cfg->spectrum;
    r->stripes = stripes;
    r->max_spr = max_spr;
    r->grid = cfg->glow ? (int32_t *)(pool + o_grid) : NULL;
    r->grid_at = (uint32_t *)(pool + o_grid_at);
    r->ex = (float *)(pool + o_ex);
    r->rowv = (int32_t *)(pool + o_rowv);
    r->cell_c0 = (int16_t *)(pool + o_cellc);
    r->cell_c1 = r->cell_c0 + gh;
    r->grid_c0 = r->cell_c1 + gh;
    r->grid_c1 = r->grid_c0 + gh;
    r->chord0 = (int16_t *)(pool + o_chord);
    r->chord1 = r->chord0 + h;
    r->band_x0 = (int16_t *)(pool + o_band);
    r->band_x1 = r->band_x0 + nb;
    for (int i = 0; i < 2; i++) {
        r->dots[i] = (dots_t){
            .spr = (sprite_t *)(pool + o_spr[i]),
            .box = (rect_t *)(pool + o_box[i]),
            .run = (run_t *)(pool + o_run[i]),
            .save = cfg->glow ? (uint16_t *)(pool + o_save[i]) : NULL,
        };
        r->bl[i] = (blist_t){ (uint16_t *)(pool + o_bl[i]), (uint16_t *)(pool + o_bl[i]) + nb + 1 };
    }
    r->rows_cap = rows_cap;
    r->save_cap = save_cap;
    r->dlut = (uint16_t *)(pool + o_dlut);
    r->elut = (uint16_t *)(pool + o_elut);
    r->e_pad = e_pad;
    r->stripe_e = (float *)(pool + o_se);
    r->drawn = pool + o_drawn;
    r->sides = (side_t *)(pool + o_sides);

    /* The glass: pixels whose centre is inside the panel's circle. */
    const float rad = (float)(w < h ? w : h) * 0.5f;
    for (int y = 0; y < h; y++) {
        const float dy = (float)y + 0.5f - r->cy;
        const float q = rad * rad - dy * dy;
        int x0 = w, x1 = -1;
        if (q > 0.0f) {
            const float half = sqrtf(q);
            x0 = (int)ceilf(r->cx - half - 0.5f);
            x1 = (int)floorf(r->cx + half - 0.5f);
            x0 = x0 < 0 ? 0 : x0;
            x1 = x1 > w - 1 ? w - 1 : x1;
        }
        r->chord0[y] = (int16_t)x0;
        r->chord1[y] = (int16_t)x1;
    }
    for (int gy = 0; gy < gh; gy++) {
        /* A cell row's glass, in grid columns (the right one's too). */
        int x0 = w, x1 = -1;
        for (int y = gy * GS; y < (gy + 1) * GS && y < h; y++) {
            x0 = r->chord0[y] < x0 ? r->chord0[y] : x0;
            x1 = r->chord1[y] > x1 ? r->chord1[y] : x1;
        }
        r->cell_c0[gy] = (int16_t)(x0 <= x1 ? x0 >> GSH : gw);
        r->cell_c1[gy] = (int16_t)(x0 <= x1 ? (x1 >> GSH) + 1 : -1);
    }
    for (int gy = 0; gy < gh; gy++) {
        /* Grid row gy is the bottom of cell row gy - 1 and the top of gy. */
        int c0 = r->cell_c0[gy], c1 = r->cell_c1[gy];
        if (gy > 0) {
            c0 = r->cell_c0[gy - 1] < c0 ? r->cell_c0[gy - 1] : c0;
            c1 = r->cell_c1[gy - 1] > c1 ? r->cell_c1[gy - 1] : c1;
        }
        r->grid_c0[gy] = (int16_t)c0;
        r->grid_c1[gy] = (int16_t)c1;
    }
    for (int b = 0; b < nb; b++) {
        int x0 = w, x1 = -1;
        for (int y = b * BAND_ROWS; y < (b + 1) * BAND_ROWS && y < h; y++) {
            x0 = r->chord0[y] < x0 ? r->chord0[y] : x0;
            x1 = r->chord1[y] > x1 ? r->chord1[y] : x1;
        }
        r->band_x0[b] = (int16_t)x0;
        r->band_x1[b] = (int16_t)x1;
    }

    for (int k = 0; k < OBK_HOME_RINGS; k++) {
        ring_t *rg = &r->ring[k];
        rg->n = ring_n(k);
        rg->cell = ring_cell(k);
        rg->ch = cosf(0.5f * rg->cell);
        rg->sh = sinf(0.5f * rg->cell);
        rg->cache = (dot_t *)(pool + o_cache[k]);
        for (int i = 0; i < rg->n + 4; i++) {
            rg->cache[i].id = INT32_MIN; /* no identity maps here */
        }
        rg->cos_j = (float *)(pool + o_trig[k]);
        rg->sin_j = rg->cos_j + rg->n + 3;
        for (int i = 0; i < rg->n + 3; i++) {
            const double a = (double)(i - rg->n / 2 - 1) * (6.2831853 / rg->n);
            rg->cos_j[i] = (float)cos(a);
            rg->sin_j[i] = (float)sin(a);
        }
    }

    for (int m = 0; m < OBK_HOME_SPOKES; m++) {
        const double a = (double)m * (6.2831853 / OBK_HOME_SPOKES);
        r->spoke_cos[m] = (float)cos(a);
        r->spoke_sin[m] = (float)sin(a);
        /* Each spoke's hashes; volatile keeps the products rounded, as in
         * dot_fill (and host/obk_home_ref.c's ref_spectrum). */
        volatile float n1 = (float)m * 1.7f, n2 = (float)m * 3.3f;
        r->spoke_hz[m] = 5.0f + 4.0f * hash1(n1 + 61.0f);
        r->spoke_ph[m] = hash1(n2 + 67.0f) * 6.2831f;
    }

    static const int BLOB_COLOUR[4] = { 0, 1, 3, 4 };
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < 4; i++) {
            r->K[c][i] = 0.9f * C[BLOB_COLOUR[i]][c] * CH_MAX[c] * 65536.0f;
        }
        r->K[c][4] = 0.1f * CH_MAX[c] * 65536.0f;
    }

    /* The profile: d from d2, then 1 - smoothstep over the soft edge. */
    for (int i = 0; i < nd; i++) {
        r->dlut[i] = (uint16_t)lrintf(sqrtf((float)i * (1.0f / 64.0f)) * 4096.0f);
    }
    for (int j = 0; j < ne; j++) {
        const float u = clampf((float)(j - e_pad) * (1.0f / 1024.0f) / wedge, 0.0f, 1.0f);
        r->elut[j] = (uint16_t)lrintf((1.0f - u * u * (3.0f - 2.0f * u)) * 4096.0f);
    }
#ifdef OBK_HOST_TEST
    if (cfg->glow) {
        r->test_glow = heap_caps_malloc((size_t)w * h * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (r->test_glow != NULL) {
            memset(r->test_glow, 0, (size_t)w * h * sizeof(uint16_t));
        }
    }
#endif

    r->full = true;
    r->parity = -1;
    s_r = r;
    ESP_LOGI(TAG, "home field: R %d px, dot scale %.2f px, %d sprites, %u B PSRAM", cfg->r_px,
             (double)r->dot_s, max_spr, (unsigned)total);
    return ESP_OK;
}

void obk_home_restart(void)
{
    if (s_r != NULL) {
        s_r->full = true;
        s_r->dots[!s_r->cur].n = 0;
        s_r->dots[!s_r->cur].n_ring = 0;
    }
}

/* ---------------- the gradient ---------------- */

static float r_scale(float e, float intro)
{
    return (1.0f + 0.03f * e) * (0.86f + 0.14f * smoothstepf(0.0f, 0.8f, intro));
}

/* 1 / r^2 for the four blobs. */
static const float IBR2[4] = { 1.0f / (0.75f * 0.75f), 1.0f / (0.75f * 0.75f), 1.0f / (0.68f * 0.68f), 1.0f / (0.5f * 0.5f) };

/* The per-frame x table, each blob's exp(-(q.7 - a)^2 / r^2) and the
 * falloff's exp(-q^2) along x, and what the rows need for theirs along y. */
static OUT_OF_LINE void glow_axes(raster_t *r, const obk_home_frame_t *f)
{
    const double t = f->t;
    const float ax[4] = {
        (float)(-0.35 + 0.15 * sin(t * 0.30)), (float)(0.35 + 0.12 * cos(t * 0.22)),
        (float)(0.06 * sin(t * 0.20)), (float)(-0.10 + 0.20 * cos(t * 0.18 + 2.0)),
    };
    r->ay[0] = (float)(0.25 + 0.12 * cos(t * 0.25));
    r->ay[1] = (float)(0.05 + 0.15 * sin(t * 0.33));
    r->ay[2] = (float)(-0.25 + 0.12 * cos(t * 0.27));
    r->ay[3] = (float)(0.50 + 0.10 * sin(t * 0.31));
    const float R = r->r0 * r_scale(f->e_glow, f->intro);
    r->R = R;
    for (int i = 0; i < r->gw; i++) {
        const float q = ((float)(i * GS) + 0.5f - r->cx) / R;
        const float qs = q * 0.7f;
        for (int b = 0; b < 4; b++) {
            const float d = qs - ax[b];
            r->ex[b * r->gw + i] = expf(-(d * d) * IBR2[b]);
        }
        r->ex[4 * r->gw + i] = expf(-(q * q));
    }
}

/* One grid row: the shader's colour and alpha, premultiplied, in Q16 RGB565
 * channel units, clamped so a dither threshold can never carry it past max
 * (the colour mixes the palette, which is under 1, toward white, and the
 * alpha is under 1 for every glow gain Kconfig allows, so the clamp is only a
 * guard). */
static OUT_OF_LINE void glow_grid_row(raster_t *r, int gy, float alpha)
{
    const int gw = r->gw;
    /* This row's along y (GL's y runs up the screen): only the rows drawn need
     * them. */
    float ey[5];
    const float q = (r->cy - ((float)(gy * GS) + 0.5f)) / r->R;
    const float qs = q * 0.7f;
    for (int b = 0; b < 4; b++) {
        const float d = qs - r->ay[b];
        ey[b] = expf(-(d * d) * IBR2[b]);
    }
    ey[4] = expf(-(q * q));
    const float e0 = ey[0], e1 = ey[1], e2 = ey[2], e3 = ey[3] * 0.5f, ef = ey[4] * alpha;
    int32_t *out = &r->grid[(size_t)gy * gw * 3];
    /* Only the columns the glass's rows read. */
    for (int i = r->grid_c0[gy]; i <= r->grid_c1[gy]; i++) {
        const float w0 = r->ex[i] * e0, w1 = r->ex[gw + i] * e1;
        const float w2 = r->ex[2 * gw + i] * e2, w3 = r->ex[3 * gw + i] * e3;
        const float a = r->ex[4 * gw + i] * ef;
        const float m = a / (w0 + w1 + w2 + w3 + 1e-4f);
#define CHANNEL(c, top)                                                                                    \
    do {                                                                                                   \
        const float *K = r->K[c];                                                                          \
        const float v = m * (K[0] * w0 + K[1] * w1 + K[2] * w2 + K[3] * w3) + a * K[4];                    \
        const int32_t q = (int32_t)(v + 0.5f);                                                             \
        out[i * 3 + (c)] = q < 0 ? 0 : q > (top) ? (top) : q;                                              \
    } while (0)
        CHANNEL(0, 31 << 16);
        CHANNEL(1, 63 << 16);
        CHANNEL(2, 31 << 16);
#undef CHANNEL
    }
}

/* Stretch [xa, xb] of one row into o (that row of the canvas) from rv, the
 * row's values at each grid column (Q19, three channels each). Values run in
 * Q19 so the 8 px lerp is exact; the threshold is added in Q19 too and the
 * channel is the top bits. */
static inline void glow_cells(uint16_t *o, const int32_t *rv, const int32_t *th, int xa, int xb)
{
#define PIX(x_, t_)                                                                                        \
    do {                                                                                                   \
        const int32_t t__ = (t_);                                                                          \
        const uint32_t p_ = (uint32_t)((((vr + t__) >> 19) << 11) | (((vg + t__) >> 19) << 5) |            \
                                       ((vb + t__) >> 19));                                                \
        o[x_] = (uint16_t)p_;                                                                              \
        AFTER(vr, p_);                                                                                     \
        AFTER(vg, p_);                                                                                     \
        AFTER(vb, p_);                                                                                     \
        vr += dr;                                                                                          \
        vg += dg;                                                                                          \
        vb += db;                                                                                          \
    } while (0)
    /* (b - a) / 8 per pixel, carried in Q19 as (b - a) Q16 per pixel; a pixel
     * k into a cell starts at a + k (b - a) / 8. */
#define CELL_AT(x_)                                                                                        \
    const int32_t *a = &rv[((x_) >> GSH) * 3];                                                             \
    const int32_t dr = (a[3] - a[0]) >> GSH, dg = (a[4] - a[1]) >> GSH, db = (a[5] - a[2]) >> GSH
    int x = xa;
    /* A part cell first, pixel by pixel. */
    if ((x & (GS - 1)) != 0) {
        const int end = (x | (GS - 1)) < xb ? (x | (GS - 1)) : xb;
        CELL_AT(x);
        const int k = x & (GS - 1);
        int32_t vr = a[0] + dr * k, vg = a[1] + dg * k, vb = a[2] + db * k;
        for (; x <= end; x++) {
            PIX(x, th[x & 3]);
        }
    }
    /* Whole cells straight through, each threshold at a fixed offset from th
     * (reloaded, not hoisted into four more registers). */
    for (; x + GS - 1 <= xb; x += GS) {
        CELL_AT(x);
        int32_t vr = a[0], vg = a[1], vb = a[2];
        uint16_t *const oc = &o[x];
        KEEP(th);
        {
            uint16_t *const o = oc; /* every store at an immediate offset */
            PIX(0, th[0]);
            PIX(1, th[1]);
            PIX(2, th[2]);
            PIX(3, th[3]);
            KEEP(th);
            PIX(4, th[0]);
            PIX(5, th[1]);
            PIX(6, th[2]);
            PIX(7, th[3]);
        }
    }
    /* And the part cell at the end. */
    if (x <= xb) {
        CELL_AT(x);
        int32_t vr = a[0], vg = a[1], vb = a[2];
        for (; x <= xb; x++) {
            PIX(x, th[x & 3]);
        }
    }
#undef CELL_AT
#undef PIX
}

/* Redraw band b's gradient over the glass from the grid (parity 0 or 1: only
 * the rows with y & 1 == parity; -1: all). A row's values per grid column are
 * its cell's top plus fy steps toward the bottom, so each row after a cell's
 * first adds the step instead of working them out again. Returns the pixels
 * written. */
static OUT_OF_LINE uint32_t glow_band(const raster_t *r, uint16_t *px, int32_t stride_px, int b, int parity)
{
    const int gw3 = r->gw * 3;
    const int ya = b * BAND_ROWS, yb = ((b + 1) * BAND_ROWS < r->h ? (b + 1) * BAND_ROWS : r->h) - 1;
    int32_t *rv = r->rowv, *dv = r->rowv + gw3;
    uint32_t n = 0;
    int c0 = 0, c1 = -1;
    for (int y = ya; y <= yb; y++) {
        const int fy = y & (GS - 1);
        if (fy == 0 || y == ya) {
            /* The columns this cell row's widest row needs. */
            const int gy = y >> GSH;
            c0 = r->cell_c0[gy] * 3;
            c1 = r->cell_c1[gy] * 3 + 2;
            const int32_t *top = &r->grid[(size_t)gy * gw3], *bot = top + gw3;
            for (int i = c0; i <= c1; i++) {
                dv[i] = bot[i] - top[i];
                rv[i] = top[i] * GS + dv[i] * fy; /* Q19 */
            }
        } else {
            for (int i = c0; i <= c1; i++) {
                rv[i] += dv[i];
            }
        }
        const int x0 = r->chord0[y], x1 = r->chord1[y];
        if (x0 > x1 || (parity >= 0 && (y & 1) != parity)) {
            continue;
        }
        glow_cells(&px[(size_t)y * stride_px], rv, TH19[y & 3], x0, x1);
#ifdef OBK_HOST_TEST
        if (r->test_glow != NULL && px != r->test_glow) {
            memcpy(&r->test_glow[(size_t)y * r->w + x0], &px[(size_t)y * stride_px + x0],
                   (size_t)(x1 - x0 + 1) * sizeof(uint16_t));
        }
#endif
        n += (uint32_t)(x1 - x0 + 1);
    }
    return n;
}

/* ---------------- the rings ---------------- */

/* Each box row's run: the pixels x with (x + .5 - sx)^2 + dy^2 < hi^2, exactly
 * (in the fixed point the pixels are drawn in). The half width comes from D[]
 * and is then put right a pixel at a time. Returns the pixels in them. */
static uint32_t sprite_runs(const raster_t *r, const sprite_t *sp, const rect_t *box, run_t *run)
{
    const uint16_t *D = r->dlut;
    const int32_t sxq = sp->sxq;
#define SQ(x_)                                                                                             \
    ({                                                                                                     \
        const int32_t d_ = ((x_) << 8) + 128 - sxq;                                                        \
        d_ *d_;                                                                                            \
    })
    uint32_t off = 0;
    /* The pixel whose centre is nearest sx: the run, if any, holds it. */
    const int xc = sxq >> 8;
    const int32_t c2 = SQ(xc);
    for (int y = box->y0; y <= box->y1; y++, run++) {
        run->off = (uint16_t)off;
        run->len = 0;
        const int32_t dy = (y << 8) + 128 - sp->syq;
        const int32_t rem = sp->hi2 - dy * dy;
        if (c2 >= rem) {
            continue;
        }
        const uint32_t i = (uint32_t)rem >> D_SH;
        const int32_t d0 = D[i];
        const int32_t h = (d0 + (((D[i + 1] - d0) * (rem & ((1 << D_SH) - 1))) >> D_SH)) >> 4; /* Q8 */
        /* -h < dx < h, with dx = 256 x + 128 - sxq. */
        int xs = ((sxq - 128 - h) >> 8) + 1, xe = (sxq - 128 + h - 1) >> 8;
        xs = xs < xc ? xs : xc;
        xe = xe > xc ? xe : xc;
        while (xs < xc && SQ(xs) >= rem) {
            xs++;
        }
        while (SQ(xs - 1) < rem) {
            xs--;
        }
        while (xe > xc && SQ(xe) >= rem) {
            xe--;
        }
        while (SQ(xe + 1) < rem) {
            xe++;
        }
        xs = xs > box->x0 ? xs : box->x0;
        xe = xe < box->x1 ? xe : box->x1;
        if (xs <= xe) {
            run->xs = (int16_t)xs;
            run->len = (uint16_t)(xe - xs + 1);
            off += run->len;
        }
    }
#undef SQ
    return off;
}

/* Sprite i's box and fixed point for a dot centred at (sx, sy), screen
 * pixels: its size (the shader's size, pixels), alpha (before the profile)
 * and palette mix (0 pink, 1 periwinkle, both toward white as the shader
 * does). own is left clear. False when the box is off the panel. */
static inline bool sprite_place(const raster_t *r, dots_t *ds, int i, float sx, float sy, float size, float a,
                                float mix)
{
    const float s = r->dot_s;
    const float lo = size - s, hi = size + 1.1f * s;
    int x0 = ifloor(sx - hi), x1 = ifloor(sx + hi), y0 = ifloor(sy - hi), y1 = ifloor(sy + hi);
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > r->w - 1 ? r->w - 1 : x1;
    y1 = y1 > r->h - 1 ? r->h - 1 : y1;
    if (x0 > x1 || y0 > y1) {
        return false;
    }
    sprite_t *sp = &ds->spr[i];
    ds->box[i] = (rect_t){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
    sp->sxq = ifloor(sx * 256.0f + 0.5f);
    sp->syq = ifloor(sy * 256.0f + 0.5f);
    sp->hi2 = (int32_t)(hi * hi * 65536.0f) + 1;
    sp->eoff = r->e_pad - ifloor(lo * 1024.0f + 0.5f);
    sp->a = (uint32_t)ifloor(a * 4096.0f + 0.5f);
    for (int c = 0; c < 3; c++) {
        float dc = C[3][c] + (C[0][c] - C[3][c]) * mix;
        dc = dc + (1.0f - dc) * 0.3f;
        sp->dc[c] = (uint32_t)ifloor(dc * CH_MAX[c] * 4096.0f + 0.5f);
    }
    sp->own = 0;
    return true;
}

/* The spectrum ring's sprites, from n_spr on (obk_home_spec_t; the float
 * version is host/obk_home_ref.c's ref_spectrum). Returns the new count. */
static int build_spectrum(raster_t *r, const obk_home_frame_t *f, dots_t *ds, int n_spr, uint32_t *saved)
{
    const obk_home_spec_t *g = &f->spec;
    if (!r->spectrum || !(g->gain > 0.0f)) {
        return n_spr;
    }
    const float R = r->r0 * r_scale(f->e_ring, f->intro);
    const float ig = smoothstepf(0.55f, 1.0f, f->intro) * (g->gain < 1.0f ? g->gain : 1.0f);
    const float r0 = 0.6f * R, step = 0.095f * R, push = 0.02f * R;
    const float cx = r->cx + f->ox, cy = r->cy + f->oy;
    const float cr = cosf(g->rot), sr = sinf(g->rot);
    for (int m = 0; m < OBK_HOME_SPOKES; m++) {
        const float c = r->spoke_cos[m] * cr - r->spoke_sin[m] * sr;
        const float sn = r->spoke_sin[m] * cr + r->spoke_cos[m] * sr;
        /* Low at the bottom, mid at the sides, high at the top. */
        const float wl = clampf(-sn, 0.0f, 1.0f), wh = clampf(sn, 0.0f, 1.0f), wm = 1.0f - fabsf(sn);
        const float band = wl * g->low + wm * g->mid + wh * g->high;
        const float jit = 0.6f + 0.4f * sinf(g->t * r->spoke_hz[m] + r->spoke_ph[m]);
        const float val = clampf((0.75f * band + 0.35f * g->v) * jit * 1.3f, 0.0f, 1.0f);
        const float mix = 0.5f + 0.5f * sn;
        for (int q = 0; q < OBK_HOME_SPOKE_DOTS; q++) {
            const float fq = clampf(val * (float)OBK_HOME_SPOKE_DOTS - (float)q, 0.0f, 1.0f);
            const float a = ig * (q == 0 ? 0.06f + 0.9f * fq : 0.9f * fq);
            if (a < 0.02f || n_spr >= r->max_spr) {
                continue;
            }
            /* Stacked inward from 0.6 R, the bar leaning in a little as it fills. */
            const float rr = r0 - ((float)q * step + push * val);
            if (!sprite_place(r, ds, n_spr, cx + c * rr, cy - sn * rr, (1.0f + 0.9f * fq) * r->dot_s, a, mix)) {
                continue;
            }
            sprite_t *sp = &ds->spr[n_spr];
            sp->save = *saved;
            *saved += sprite_runs(r, sp, &ds->box[n_spr], &ds->run[(size_t)n_spr * r->rows_cap]);
            n_spr++;
        }
    }
    return n_spr;
}

static OUT_OF_LINE void build_sprites(raster_t *r, const obk_home_frame_t *f)
{
    dots_t *ds = &r->dots[r->cur];
    const float e = f->e_ring;
    const float R = r->r0 * r_scale(e, f->intro);
    const float s = r->dot_s;
    const float alpha = 0.28f * (1.0f + 0.4f * e) * r->ring_gain * (1.0f - f->dim);
    const float cx = r->cx + f->ox, cy = r->cy + f->oy;
    r->ccxq = ifloor(cx * 256.0f + 0.5f);
    r->ccyq = ifloor(cy * 256.0f + 0.5f);
    const double T = fmod(f->t * 0.9, 6.283185307179586);
    const float sin_t = (float)sin(T), cos_t = (float)cos(T);
    int n_spr = 0;
    uint32_t saved = 0;
    for (int k = 0; k < OBK_HOME_RINGS; k++) {
        ring_t *rg = &r->ring[k];
        const float fk = (float)k;
        const int n = rg->n;
        const float cell = rg->cell, frac = f->rot[k].frac;
        const int32_t cells = f->rot[k].cells;
        const float rk = R * (1.08f + 0.085f * fk) * (1.0f - 0.04f * e);
        const float pk = clampf((f->intro - 0.15f - 0.12f * fk) / 0.6f, 0.0f, 1.0f);
        const float sh0 = pk * 3.4f - 0.35f, sh1 = pk * 3.4f;
        const float cos_f = cosf(frac * cell), sin_f = sinf(frac * cell);
        const float ch = rg->ch, sh = rg->sh;
        /* The cells round (-pi, pi]: n + 1 of them, the two ends one dot. */
        const int jlo = -n / 2 + (frac > 0.5f ? -1 : 0);
        const int jhi = jlo + n;
        /* Big enough sprites reach the next cell: test every pixel then. */
        const float hi_max = (1.1f + 1.3f * (1.0f - 0.3f * fk)) * s + 1.1f * s;
        const bool big = hi_max + 1.0f >= 0.5f * cell * (rk * 0.99f - hi_max);
        for (int j = jlo; j <= jhi; j++) {
            const dot_t *d = dot_get(rg, k, j - cells);
            const float ca = ((float)j + frac) * cell;
            const float m = ca - 1.5708f + 3.14159f;
            /* GLSL mod(m, 6.28318): m is in (-pi/2, 3 pi / 2 + a cell), so
             * floor(m / 6.28318) is -1 or 0. */
            const float from_top = fabsf((m < 0.0f ? m + 6.28318f : m) - 3.14159f);
            /* 1 - smoothstep(sh0, sh1, from_top), dividing only on the edge. */
            const float shown = from_top <= sh0 ? 1.0f
                                : from_top >= sh1 ? 0.0f
                                                  : 1.0f - smoothstepf(sh0, sh1, from_top);
            const float tw = 0.6f + 0.4f * (sin_t * d->cosb + cos_t * d->sinb);
            const float a = d->opb * tw * alpha * shown;
            if (a <= 0.0f || n_spr >= MAX_SPRITES) {
                continue;
            }
            const int ti = j + n / 2 + 1;
            const float cj = rg->cos_j[ti], sj = rg->sin_j[ti];
            const float cos_a = cj * cos_f - sj * sin_f, sin_a = sj * cos_f + cj * sin_f;
            const float rr = rk + d->jit * R;
            const float sx = cx + cos_a * rr, sy = cy - sin_a * rr;
            if (!sprite_place(r, ds, n_spr, sx, sy, d->size_u * s, a, 0.5f + 0.5f * sin_a)) {
                continue;
            }
            rect_t *bx = &ds->box[n_spr];
            sprite_t *sp = &ds->spr[n_spr];
            sp->own = (j == jlo || j == jhi || big) ? OWN_CELL : 0;
            sp->own |= j == jlo ? OWN_LOWER : j == jhi ? OWN_UPPER : 0;
            if (sp->own) {
                /* The cell is [ca - cell / 2, ca + cell / 2): its edges. */
                sp->elx = ifloor((cos_a * ch + sin_a * sh) * 65536.0f + 0.5f);
                sp->ely = ifloor((sin_a * ch - cos_a * sh) * 65536.0f + 0.5f);
                sp->ehx = ifloor((cos_a * ch - sin_a * sh) * 65536.0f + 0.5f);
                sp->ehy = ifloor((sin_a * ch + cos_a * sh) * 65536.0f + 0.5f);
            }
            sp->save = saved;
            saved += sprite_runs(r, sp, bx, &ds->run[(size_t)n_spr * r->rows_cap]);
            n_spr++;
        }
    }
    ds->n_ring = n_spr;
    r->spec_build_us = 0;
    if (r->spectrum && f->spec.gain > 0.0f) {
        const int64_t ts = esp_timer_get_time();
        n_spr = build_spectrum(r, f, ds, n_spr, &saved);
        r->spec_build_us = (uint32_t)(esp_timer_get_time() - ts);
    }
    ds->n = n_spr;
    ds->saved = saved;
}

/* A dot's alpha at squared distance d2 (Q16): d from D[], interpolated, then
 * the profile from E[] at d - lo, times the dot's alpha, at most 1 (Q12). */
#define DOT_ALPHA(d2_)                                                                                     \
    ({                                                                                                     \
        const uint32_t i_ = (uint32_t)(d2_) >> D_SH;                                                       \
        const int32_t d0_ = D[i_];                                                                         \
        const int32_t dd_ = d0_ + (((D[i_ + 1] - d0_) * ((d2_) & ((1 << D_SH) - 1))) >> D_SH);             \
        const uint32_t da_ = (E[(dd_ + 2) >> 2] * a) >> 12;                                                \
        da_ > ONE_Q12 ? ONE_Q12 : da_;                                                                     \
    })

/* Blend dc over o[x] at alpha da (Q12) with threshold t (Q24): floor(bg (1 -
 * da) + dc da + t) per channel, exactly as the gradient rounds. One channel
 * after another (AFTER), so they do not all hold registers at once. */
#define DOT_BLEND(x_, da_, t_)                                                                             \
    do {                                                                                                   \
        const uint32_t k_ = (ONE_Q12 - (da_)) << 12, t__ = (t_);                                           \
        const uint32_t bg_ = o[x_];                                                                        \
        uint32_t p_ = (((bg_ >> 11) * k_ + dcr * (da_) + t__) >> 24) << 11;                                \
        AFTER(dcg, p_);                                                                                    \
        p_ |= ((((bg_ >> 5) & 0x3F) * k_ + dcg * (da_) + t__) >> 24) << 5;                                 \
        AFTER(dcb, p_);                                                                                    \
        p_ |= ((bg_ & 0x1F) * k_ + dcb * (da_) + t__) >> 24;                                               \
        o[x_] = (uint16_t)p_;                                                                              \
    } while (0)

/* Draw rows [ya, yb] of sprite i over px, blending with what px holds, and
 * copy each run's pixels aside first (save NULL: don't). Returns the pixels
 * written. */
static OUT_OF_LINE uint32_t draw_sprite(const raster_t *r, uint16_t *px, int32_t stride_px, const dots_t *ds, int i,
                                        uint16_t *save, int ya, int yb)
{
    const sprite_t *sp = &ds->spr[i];
    const rect_t *box = &ds->box[i];
    const run_t *runs = &ds->run[(size_t)i * r->rows_cap];
    const int y0 = box->y0 > ya ? box->y0 : ya, y1 = box->y1 < yb ? box->y1 : yb;
    const uint16_t *D = r->dlut, *E = r->elut + sp->eoff;
    const uint32_t a = sp->a, dcr = sp->dc[0];
    uint32_t dcg = sp->dc[1], dcb = sp->dc[2];
    uint32_t n = 0;
    uint16_t das[MAX_RUN];
    for (int y = y0; y <= y1; y++) {
        const run_t *rn = &runs[y - box->y0];
        const int len = rn->len, xs = rn->xs;
        if (len == 0) {
            continue;
        }
        uint16_t *o = &px[(size_t)y * stride_px];
        if (save != NULL) {
            memcpy(&save[sp->save + rn->off], &o[xs], (size_t)len * sizeof(uint16_t));
        }
        int xa = xs, xb = xs + len - 1;
        if (sp->own) {
            /* The pixel's vector from the rings' centre, GL, in Q8 pixels: vx
             * = x + .5 - cx and vy = cy - y - .5 (at the seam, a pixel on the
             * axis is the upper cell's, as atan2 has it). It is in the cell
             * when it is on or after the cell's first edge and before its
             * second; the cell is convex, so on a row that is one stretch of
             * the run. In 64 bits: the centre drifts by fractions of a pixel. */
            const int64_t vy = (int64_t)r->ccyq - ((y << 8) + 128);
            if (((sp->own & OWN_UPPER) && vy < 0) || ((sp->own & OWN_LOWER) && vy >= 0)) {
                continue;
            }
            const int64_t sl = 256 * (int64_t)sp->ely, sh = 256 * (int64_t)sp->ehy;
            int64_t vx = ((int64_t)xa << 8) + 128 - r->ccxq;
            int64_t cl = sp->elx * vy - sp->ely * vx, chi = sp->ehx * vy - sp->ehy * vx;
            while (xa <= xb && (cl < 0 || chi >= 0)) {
                xa++;
                cl -= sl;
                chi -= sh;
            }
            vx = ((int64_t)xb << 8) + 128 - r->ccxq;
            cl = sp->elx * vy - sp->ely * vx;
            chi = sp->ehx * vy - sp->ehy * vx;
            while (xb >= xa && (cl < 0 || chi >= 0)) {
                xb--;
                cl += sl;
                chi += sh;
            }
            if (xa > xb) {
                continue;
            }
        }
        /* (x + .5 - sx) in Q8, so d2 is Q16 and steps by (dx + 256)^2 - dx^2 =
         * 512 dx + 65536 to the next pixel. The alphas first, then the
         * blends: each loop keeps to the registers it has. */
        const int n_px = xb - xa + 1;
        const int32_t dx = (xa << 8) + 128 - sp->sxq, dy = (y << 8) + 128 - sp->syq;
        int32_t d2 = dx * dx + dy * dy, step = 512 * dx + 65536;
        const uint32_t *th = TH24[y & 3];
        for (int k = 0; k < n_px; k++) {
            das[k] = (uint16_t)DOT_ALPHA(d2);
            d2 += step;
            step += 131072;
        }
        for (int k = 0; k < n_px; k++) {
            const int x = xa + k;
            DOT_BLEND(x, das[k], th[x & 3]);
        }
        n += (uint32_t)n_px;
    }
    return n;
}

#undef DOT_ALPHA
#undef DOT_BLEND

/* Erase rows [ya, yb] of last frame's sprite i, but for those with y & 1 ==
 * fresh (the gradient just redrawn there; -1: none): with the glow, put back
 * what its runs covered before it was drawn; without, write them black.
 * Returns the pixels erased. */
static OUT_OF_LINE uint32_t restore_sprite(const raster_t *r, uint16_t *px, int32_t stride_px, const dots_t *ds,
                                           int i, int ya, int yb, int fresh)
{
    const sprite_t *sp = &ds->spr[i];
    const rect_t *box = &ds->box[i];
    const run_t *runs = &ds->run[(size_t)i * r->rows_cap];
    const int y0 = box->y0 > ya ? box->y0 : ya, y1 = box->y1 < yb ? box->y1 : yb;
    uint32_t n = 0;
    for (int y = y0; y <= y1; y++) {
        const run_t *rn = &runs[y - box->y0];
        if (rn->len != 0 && (y & 1) != fresh) {
            uint16_t *o = &px[(size_t)y * stride_px + rn->xs];
            if (ds->save != NULL) {
                memcpy(o, &ds->save[sp->save + rn->off], (size_t)rn->len * sizeof(uint16_t));
            } else {
                memset(o, 0, (size_t)rn->len * sizeof(uint16_t));
            }
            n += rn->len;
        }
    }
    return n;
}

/* ---------------- the frame ---------------- */

/* Index the boxes by the bands they touch, keeping their order in each band. */
static void band_index(const raster_t *r, const rect_t *boxes, int n, blist_t *bl)
{
    uint16_t *start = bl->start;
    memset(start, 0, (size_t)(r->nb + 1) * sizeof(uint16_t));
    for (int i = 0; i < n; i++) {
        for (int b = boxes[i].y0 / BAND_ROWS; b <= boxes[i].y1 / BAND_ROWS; b++) {
            start[b + 1]++;
        }
    }
    for (int b = 0; b < r->nb; b++) {
        start[b + 1] += start[b]; /* start[b + 1] is now where band b ends */
    }
    const uint16_t total = start[r->nb];
    /* Fill each band from its end down, walking the boxes backwards, so each
     * band lists its boxes in their order. */
    for (int i = n - 1; i >= 0; i--) {
        for (int b = boxes[i].y0 / BAND_ROWS; b <= boxes[i].y1 / BAND_ROWS; b++) {
            bl->idx[--start[b + 1]] = (uint16_t)i;
        }
    }
    /* start[b + 1] has walked down to where band b begins. */
    for (int b = 0; b < r->nb; b++) {
        start[b] = start[b + 1];
    }
    start[r->nb] = total;
}

static inline void side_add(side_t *s, const rect_t *b, int y0, int y1)
{
    if (s->x0 > s->x1) {
        s->x0 = b->x0;
        s->x1 = b->x1;
        s->y0 = (int16_t)y0;
        s->y1 = (int16_t)y1;
        return;
    }
    s->x0 = b->x0 < s->x0 ? b->x0 : s->x0;
    s->x1 = b->x1 > s->x1 ? b->x1 : s->x1;
    s->y0 = y0 < s->y0 ? (int16_t)y0 : s->y0;
    s->y1 = y1 > s->y1 ? (int16_t)y1 : s->y1;
}

/* Per band not redrawn whole, one box each side of the centre over last
 * frame's dots and this frame's (the rings' alone with rings_only), the two
 * merged where they touch. Returns their pixels and how many there are. */
static void sides_fill(const raster_t *r, side_t *sides, const dots_t *od, const dots_t *nd, const uint8_t *drawn,
                       bool rings_only, uint32_t *px_out, int *n_out)
{
    const int nb = r->nb;
    for (int b = 0; b < 2 * nb; b++) {
        sides[b] = (side_t){ 1, 0, 0, -1 };
    }
    for (int pass = 0; pass < 2; pass++) {
        const dots_t *dl = pass ? nd : od;
        const int n = rings_only ? dl->n_ring : dl->n;
        for (int i = 0; i < n; i++) {
            const rect_t *bx = &dl->box[i];
            const int side = (bx->x0 + bx->x1) < (int)(2.0f * r->cx) ? 0 : 1;
            for (int b = bx->y0 / BAND_ROWS; b <= bx->y1 / BAND_ROWS; b++) {
                if (drawn[b]) {
                    continue;
                }
                const int y0 = bx->y0 > b * BAND_ROWS ? bx->y0 : b * BAND_ROWS;
                const int y1 = bx->y1 < (b + 1) * BAND_ROWS - 1 ? bx->y1 : (b + 1) * BAND_ROWS - 1;
                side_add(&sides[2 * b + side], bx, y0, y1);
            }
        }
    }
    uint32_t px = 0;
    int n = 0;
    for (int b = 0; b < nb; b++) {
        side_t *L = &sides[2 * b], *Rt = &sides[2 * b + 1];
        if (L->x0 <= L->x1 && Rt->x0 <= Rt->x1 && L->x1 + 1 >= Rt->x0) {
            const rect_t m = { Rt->x0, Rt->y0, Rt->x1, Rt->y1 };
            side_add(L, &m, Rt->y0, Rt->y1);
            Rt->x0 = 1;
            Rt->x1 = 0;
        }
        for (int s = 0; s < 2; s++) {
            const side_t *sd = &sides[2 * b + s];
            if (sd->x0 <= sd->x1) {
                px += (uint32_t)((sd->x1 - sd->x0 + 1) * (sd->y1 - sd->y0 + 1));
                n++;
            }
        }
    }
    *px_out = px;
    *n_out = n;
}

int obk_home_compose(uint16_t *px, int32_t stride_px, const obk_home_frame_t *f,
                     lv_area_t *areas, int max_areas)
{
    raster_t *r = s_r;
    if (r == NULL || px == NULL) {
        return 0;
    }
    const int64_t t0 = esp_timer_get_time();
    obk_home_stats_t st = { 0 };
    r->frame++;
    const int nb = r->nb;
    const bool full = r->full;
    r->full = false;

    /* Which bands have their gradient redrawn this frame. */
    uint8_t *drawn = r->drawn;
    memset(drawn, 0, (size_t)nb);
    const bool all = full || f->intro < GLOW_INTRO_END || r->last_intro < GLOW_INTRO_END;
    /* Growing and fading in: half the rows a frame (GLOW_INTRO_END). */
    const int parity = !full && r->glow && f->intro < GLOW_INTRO_END ? (int)(r->frame & 1) : -1;
    if (full) {
        memset(drawn, 1, (size_t)nb);
    } else if (r->glow) {
        for (int s = 0; s < r->stripes; s++) {
            const bool due = all || s == r->next_stripe || fabsf(f->e_glow - r->stripe_e[s]) > STRIPE_E_TOL;
            if (due) {
                for (int b = s * nb / r->stripes; b < (s + 1) * nb / r->stripes; b++) {
                    drawn[b] = 1;
                }
            }
        }
        r->next_stripe = (r->next_stripe + 1) % r->stripes;
    }

    /* The gradient, or black, under every band being redrawn. */
    if (r->glow) {
        bool any = false;
        for (int b = 0; b < nb; b++) {
            any |= drawn[b] != 0;
        }
        if (any) {
            glow_axes(r, f);
            const float alpha = 0.18f * (1.0f + 0.35f * f->e_glow) *
                                smoothstepf(0.0f, 0.7f, f->intro) * r->glow_gain;
            for (int b = 0; b < nb; b++) {
                if (!drawn[b]) {
                    continue;
                }
                const int y0 = b * BAND_ROWS, y1 = (b + 1) * BAND_ROWS < r->h ? (b + 1) * BAND_ROWS : r->h;
                for (int gy = y0 >> GSH; gy <= ((y1 - 1) >> GSH) + 1; gy++) {
                    if (r->grid_at[gy] != r->frame) {
                        r->grid_at[gy] = r->frame;
                        glow_grid_row(r, gy, alpha);
                    }
                }
            }
            const int64_t t1 = esp_timer_get_time();
            st.field_us = (uint32_t)(t1 - t0);
            for (int b = 0; b < nb; b++) {
                if (drawn[b]) {
                    st.glow_px += glow_band(r, px, stride_px, b, parity);
                }
            }
            for (int s = 0; s < r->stripes; s++) {
                if (drawn[s * nb / r->stripes]) {
                    r->stripe_e[s] = f->e_glow;
                }
            }
            r->last_intro = all ? f->intro : r->last_intro;
            st.glow_us = (uint32_t)(esp_timer_get_time() - t1);
        }
    }
    if (full) {
        /* Off the glass too: whatever the last face left there goes. */
        for (int y = 0; y < r->h; y++) {
            uint16_t *o = &px[(size_t)y * stride_px];
            if (!r->glow || r->chord0[y] > r->chord1[y]) {
                memset(o, 0, (size_t)r->w * sizeof(uint16_t));
                continue;
            }
            memset(o, 0, (size_t)r->chord0[y] * sizeof(uint16_t));
            memset(o + r->chord1[y] + 1, 0, (size_t)(r->w - 1 - r->chord1[y]) * sizeof(uint16_t));
        }
    }

    /* The dots, band by band: last frame's put back, latest first, wherever
     * the gradient was not just redrawn; then this frame's, each run's pixels
     * copied aside before it is drawn over. */
    const int64_t t2 = esp_timer_get_time();
    const dots_t *od = &r->dots[!r->cur];
    dots_t *nd = &r->dots[r->cur];
    build_sprites(r, f);
    /* With the glow, the copies of what the dots cover. Too many pixels for
     * them can't happen within Kconfig's ranges (save_cap is the most the dots
     * can have); if it did, this frame's dots could not be put back, so the
     * next frame is drawn whole instead. Without the glow there are none. */
    uint16_t *save = nd->save != NULL && nd->saved <= r->save_cap ? nd->save : NULL;
    if (nd->save != NULL && save == NULL) {
        r->full = true;
    }
    band_index(r, od->box, od->n, &r->bl[0]);
    band_index(r, nd->box, nd->n, &r->bl[1]);
    st.spec_build_us = r->spec_build_us;
    st.spec_n = (uint32_t)(nd->n - nd->n_ring);
    int64_t t3 = esp_timer_get_time();
    st.build_us = (uint32_t)(t3 - t2);
    /* Each band lists its boxes in sprite order, so the spectrum ring's (from
     * n_ring on) are at its end: put back first (latest first), drawn last. */
    for (int b = 0; b < nb; b++) {
        const int ya = b * BAND_ROWS, yb = (b + 1) * BAND_ROWS < r->h ? (b + 1) * BAND_ROWS - 1 : r->h - 1;
        /* Every row, or (half the rows redrawn) the other half, or none. */
        const int fresh = !drawn[b] ? -1 : parity >= 0 ? parity : 2;
        if (fresh != 2) {
            const uint16_t *ix = r->bl[0].idx;
            const int e0 = r->bl[0].start[b];
            int e = r->bl[0].start[b + 1] - 1;
            if (e >= e0 && ix[e] >= od->n_ring) {
                for (; e >= e0 && ix[e] >= od->n_ring; e--) {
                    st.spec_erase_px += restore_sprite(r, px, stride_px, od, ix[e], ya, yb, fresh);
                }
                const int64_t ts = esp_timer_get_time();
                st.spec_us += (uint32_t)(ts - t3);
            }
            for (; e >= e0; e--) {
                st.erase_px += restore_sprite(r, px, stride_px, od, ix[e], ya, yb, fresh);
            }
        }
        const int64_t t4 = esp_timer_get_time();
        st.erase_us += (uint32_t)(t4 - t3);
        const uint16_t *ix = r->bl[1].idx;
        const int e1 = r->bl[1].start[b + 1];
        int e = r->bl[1].start[b];
        for (; e < e1 && ix[e] < nd->n_ring; e++) {
            st.dot_px += draw_sprite(r, px, stride_px, nd, ix[e], save, ya, yb);
        }
        if (e < e1) {
            const int64_t ts = esp_timer_get_time();
            for (; e < e1; e++) {
                st.spec_px += draw_sprite(r, px, stride_px, nd, ix[e], save, ya, yb);
            }
            t3 = esp_timer_get_time();
            st.spec_us += (uint32_t)(t3 - ts);
        } else {
            t3 = esp_timer_get_time();
        }
        st.blend_us += (uint32_t)(t3 - t4);
    }
    st.dots_us = (uint32_t)(t3 - t2);
    st.erase_px += st.spec_erase_px;
    st.dot_px += st.spec_px;

    /* What changed: whole redrawn bands, then per band the dots' boxes on each
     * side of the centre, old and new together. */
    int na = 0;
    if (full) {
        areas[na++] = (lv_area_t){ 0, 0, r->w - 1, r->h - 1 };
    } else {
        for (int b = 0; b < nb && na < max_areas; b++) {
            if (!drawn[b]) {
                continue;
            }
            int e = b, x0 = r->band_x0[b], x1 = r->band_x1[b];
            while (e + 1 < nb && drawn[e + 1]) {
                e++;
                x0 = r->band_x0[e] < x0 ? r->band_x0[e] : x0;
                x1 = r->band_x1[e] > x1 ? r->band_x1[e] : x1;
            }
            if (x0 <= x1) {
                areas[na++] = (lv_area_t){ x0, b * BAND_ROWS, x1,
                                           ((e + 1) * BAND_ROWS < r->h ? (e + 1) * BAND_ROWS : r->h) - 1 };
            }
            b = e;
        }
        /* The rings' boxes per band and side. The spectrum ring's join them
         * (no extra area), or go round it as one box, or as that box less
         * the empty square at its centre (up to four pieces): whichever is
         * fewest pixels and fits. */
        side_t *sides = r->sides;
        uint32_t px_all = 0, px_ring = 0;
        int n_all = 0, n_ring = 0;
        sides_fill(r, sides, od, nd, drawn, false, &px_all, &n_all);
        rect_t pieces[4];
        int n_pieces = 0;
        if (od->n > od->n_ring || nd->n > nd->n_ring) {
            side_t *rs = sides + 2 * nb;
            sides_fill(r, rs, od, nd, drawn, true, &px_ring, &n_ring);
            /* U, the box round its dots old and new, and k, the half size of
             * the square at the centre none of them touches. */
            const int cxi = r->w / 2, cyi = r->h / 2;
            rect_t u = { INT16_MAX, INT16_MAX, INT16_MIN, INT16_MIN };
            int k = INT16_MAX;
            for (int pass = 0; pass < 2; pass++) {
                const dots_t *dl = pass ? nd : od;
                for (int i = dl->n_ring; i < dl->n; i++) {
                    const rect_t *bx = &dl->box[i];
                    u.x0 = bx->x0 < u.x0 ? bx->x0 : u.x0;
                    u.y0 = bx->y0 < u.y0 ? bx->y0 : u.y0;
                    u.x1 = bx->x1 > u.x1 ? bx->x1 : u.x1;
                    u.y1 = bx->y1 > u.y1 ? bx->y1 : u.y1;
                    const int kx = bx->x0 >= cxi ? bx->x0 - cxi : bx->x1 < cxi ? cxi - bx->x1 - 1 : 0;
                    const int ky = bx->y0 >= cyi ? bx->y0 - cyi : bx->y1 < cyi ? cyi - bx->y1 - 1 : 0;
                    const int kb = kx > ky ? kx : ky;
                    k = kb < k ? kb : k;
                }
            }
            const uint32_t px_box = (uint32_t)((u.x1 - u.x0 + 1) * (u.y1 - u.y0 + 1));
            rect_t hp[4];
            int nh = 0;
            uint32_t px_hole = px_box;
            if (k >= 4) {
                const int ya = cyi - k > u.y0 ? cyi - k : u.y0, yb = cyi + k - 1 < u.y1 ? cyi + k - 1 : u.y1;
                if (u.y0 <= cyi - k - 1) {
                    hp[nh++] = (rect_t){ u.x0, u.y0, u.x1, (int16_t)(cyi - k - 1) };
                }
                if (cyi + k <= u.y1) {
                    hp[nh++] = (rect_t){ u.x0, (int16_t)(cyi + k), u.x1, u.y1 };
                }
                if (ya <= yb && u.x0 <= cxi - k - 1) {
                    hp[nh++] = (rect_t){ u.x0, (int16_t)ya, (int16_t)(cxi - k - 1), (int16_t)yb };
                }
                if (ya <= yb && cxi + k <= u.x1) {
                    hp[nh++] = (rect_t){ (int16_t)(cxi + k), (int16_t)ya, u.x1, (int16_t)yb };
                }
                px_hole = 0;
                for (int i = 0; i < nh; i++) {
                    px_hole += (uint32_t)((hp[i].x1 - hp[i].x0 + 1) * (hp[i].y1 - hp[i].y0 + 1));
                }
            }
            /* Joined is the default: it never adds an area. */
            uint32_t best = px_all;
            if (nh > 1 && px_ring + px_hole < best && na + n_ring + nh <= max_areas) {
                best = px_ring + px_hole;
                memcpy(pieces, hp, sizeof(rect_t) * (size_t)nh);
                n_pieces = nh;
            }
            if (px_ring + px_box < best && na + n_ring + 1 <= max_areas) {
                best = px_ring + px_box;
                pieces[0] = u;
                n_pieces = 1;
            }
            if (n_pieces > 0) {
                sides = rs;
                st.spec_inv_px = best - px_ring;
                st.spec_areas = (uint32_t)n_pieces;
            } else {
                st.spec_inv_px = px_all - px_ring;
                st.spec_areas = n_all > n_ring ? (uint32_t)(n_all - n_ring) : 0;
            }
        }
        for (int b = 0; b < nb; b++) {
            for (int s = 0; s < 2; s++) {
                const side_t *sd = &sides[2 * b + s];
                if (sd->x0 > sd->x1) {
                    continue;
                }
                if (na >= max_areas) {
                    na = max_areas + 1;
                    break;
                }
                areas[na++] = (lv_area_t){ sd->x0, sd->y0, sd->x1, sd->y1 };
            }
        }
        for (int i = 0; i < n_pieces && na <= max_areas; i++) {
            if (na >= max_areas) {
                na = max_areas + 1;
                break;
            }
            areas[na++] = (lv_area_t){ pieces[i].x0, pieces[i].y0, pieces[i].x1, pieces[i].y1 };
        }
        if (na > max_areas) {
            areas[0] = (lv_area_t){ 0, 0, r->w - 1, r->h - 1 };
            na = 1;
        }
    }
    for (int i = 0; i < na; i++) {
        st.inv_px += (uint32_t)((areas[i].x2 - areas[i].x1 + 1) * (areas[i].y2 - areas[i].y1 + 1));
    }
    st.areas = (uint32_t)na;

    /* This frame's dots are next frame's to put back. */
    r->cur = !r->cur;
    r->last_full = full;
    r->parity = parity;
    r->stats = st;
    return na;
}

bool obk_home_rows_redrawn(int y0, int y1)
{
    const raster_t *r = s_r;
    if (r == NULL) {
        return false;
    }
    if (r->last_full) {
        return true;
    }
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > r->h - 1 ? r->h - 1 : y1;
    for (int b = y0 / BAND_ROWS; b <= y1 / BAND_ROWS && y0 <= y1; b++) {
        if (!r->drawn[b]) {
            continue;
        }
        /* Half the rows (the intro's alternate frames): one of that parity. */
        const int ya = y0 > b * BAND_ROWS ? y0 : b * BAND_ROWS;
        const int yb = y1 < (b + 1) * BAND_ROWS - 1 ? y1 : (b + 1) * BAND_ROWS - 1;
        if (r->parity < 0 || ya < yb || (ya & 1) == r->parity) {
            return true;
        }
    }
    return false;
}

float obk_home_clear_radius(void)
{
    const raster_t *r = s_r;
    if (r == NULL) {
        return 0.0f;
    }
    /* Ring 0 sits at R (1 + .03 e) 1.08 (1 - .04 e), less a dot's jitter of
     * up to .006 R (1 + .03 e): nearest at e = 1, 1.0617 r0. Its biggest dot
     * reaches 3.5 dot_s (size 2.4, edge 1.1), and a pixel whose centre is
     * inside that reaches half a diagonal further: a pixel more, rounded up. */
    const float e = 1.0f, R = r->r0 * (1.0f + 0.03f * e);
    return R * 1.08f * (1.0f - 0.04f * e) - 0.006f * R - 3.5f * r->dot_s - 1.0f;
}

/* At most this many areas a frame: LVGL keeps 32 for the whole display, and the
 * status label and the overlays drawn after the face take a few. */
#define MAX_AREAS 26

void obk_home_draw(lv_obj_t *canvas, const obk_home_frame_t *f)
{
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (s_r == NULL || buf == NULL || buf->data == NULL) {
        return;
    }
    lv_area_t areas[MAX_AREAS];
    /* stride is in BYTES; the raster indexes in pixels. The canvas sits at 0,0
     * and covers the panel, so canvas and widget coordinates coincide. */
    const int n = obk_home_compose((uint16_t *)buf->data, (int32_t)(buf->header.stride / sizeof(uint16_t)),
                                   f, areas, MAX_AREAS);
    for (int i = 0; i < n; i++) {
        lv_obj_invalidate_area(canvas, &areas[i]);
    }
#ifdef OBK_HOST_TEST
    s_r->last = *f;
    s_r->draws++;
#endif
}

void obk_home_clear(lv_obj_t *canvas)
{
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (buf != NULL && buf->data != NULL) {
        memset(buf->data, 0, buf->data_size);
    }
    obk_home_restart();
    lv_obj_invalidate(canvas);
}

void obk_home_last_stats(obk_home_stats_t *s)
{
    if (s != NULL) {
        if (s_r != NULL) {
            *s = s_r->stats;
        } else {
            memset(s, 0, sizeof *s);
        }
    }
}

#ifdef OBK_HOST_TEST
const uint16_t *obk_home_test_glow(void)
{
    return s_r != NULL ? s_r->test_glow : NULL;
}

const obk_home_frame_t *obk_home_test_last(uint32_t *draws)
{
    if (s_r == NULL) {
        return NULL;
    }
    if (draws != NULL) {
        *draws = s_r->draws;
    }
    return &s_r->last;
}

void obk_home_test_redots(uint16_t *px, int32_t stride_px, const obk_home_frame_t *f)
{
    raster_t *r = s_r;
    if (r == NULL) {
        return;
    }
    /* Into the slot the next frame builds into, which nothing reads now. */
    build_sprites(r, f);
    const dots_t *ds = &r->dots[r->cur];
    for (int i = 0; i < ds->n; i++) {
        draw_sprite(r, px, stride_px, ds, i, NULL, 0, r->h - 1);
    }
}
#endif
