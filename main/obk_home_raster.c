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
 * for the whole disc) into its own PSRAM buffer, and copied to the canvas
 * with it. A stripe whose energy has moved more than STRIPE_E_TOL since it
 * was drawn is redrawn at once, and everything is redrawn while the intro
 * plays, so no seam between stripes is ever more than a fraction of a step.
 *
 * THE RINGS. 84, 74 and 64 dots, each the shader's own: the shader picks, per
 * pixel, the dot of the nearest angular cell, and here each dot is a sprite
 * drawn over its box. They are the same thing wherever a dot's sprite stays
 * inside its cell, which is everywhere but the seam at 9 o'clock: there the
 * shader's atan2 wraps, the cell's index jumps by n, and the dot is split
 * between two identities along the axis. The two seam sprites, and every
 * sprite when the dots are scaled up enough to reach a cell's edge, test
 * which cell each pixel falls in, as the shader does.
 *
 * Each frame erases last frame's dots (from the gradient buffer) and draws the
 * new ones over the canvas, and invalidates only those boxes: per 48-row band,
 * one box each side of the centre, so a frame lists at most about twenty areas
 * (LVGL keeps 32 before giving up and redrawing the screen).
 *
 * The rings' identities (the shader's idx) come from the ring's whole cells
 * turned, so the dots that pass the seam are reborn there exactly as on the
 * web. Their hashes are the shader's, evaluated as a GPU with an accurate sin
 * does; the dots match the web's one for one.
 */

#include "obk_home_raster.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "obk_home";

#define PI_F 3.14159265f

/* The gradient's grid step (pixels) and its shift. */
#define GS 8
#define GSH 3

/* Invalidation bands: 48 rows, three of DRAW_ROWS. */
#define BAND_ROWS 48

/* A stripe is redrawn out of turn once its energy is this far from the frame's.
 * 0.25 moves the gradient's peak by 0.18 x 0.35 x 0.25 = 0.016, half an RGB565
 * step of blue at most, which the dither spreads out of sight. */
#define STRIPE_E_TOL 0.25f

/* Sprites per frame: 85 + 75 + 65 with the seam doubled, and room. */
#define MAX_SPRITES 240

/* The web's R is about 200 CSS px; the dots keep that proportion to R. */
#define WEB_R_CSS 200.0f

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

/* 4x4 Bayer, thresholds (b + .5) / 16. */
static const uint8_t BAYER[4][4] = {
    { 0, 8, 2, 10 },
    { 12, 4, 14, 6 },
    { 3, 11, 1, 9 },
    { 15, 7, 13, 5 },
};

/* One dot identity's hashes, kept while it is on screen. */
typedef struct {
    int32_t id;
    float jit;    /* (h1 - .5) .012: radius offset, in R */
    float size_u; /* 1.1 + 1.3 h2 (1 - .3 k): size, in dot_s */
    float opb;    /* (.55 + .45 h3)(1 - .3 k) */
    float sinb, cosb; /* of h3 * 6.2831, the twinkle's phase */
} dot_t;

typedef struct {
    float sx, sy;     /* centre, screen pixels */
    float lo, hi, inv; /* smoothstep edges, 1 / (hi - lo) */
    float a;          /* alpha before the profile */
    float dc[3];      /* colour, in RGB565 channel units */
    float cell, frac; /* for the cell test */
    int16_t j;
    uint8_t own;      /* test each pixel's cell */
} sprite_t;

typedef struct {
    int16_t x0, y0, x1, y1;
} rect_t;

/* A band's dirty box on one side of the centre; empty while x0 > x1. */
typedef struct {
    int16_t x0, y0, x1, y1;
} side_t;

typedef struct {
    int n;
    float cell;
    dot_t *cache; /* n + 4 slots, by identity mod n + 4 */
    float *cos_j, *sin_j; /* j = -n/2 - 1 .. n/2 + 1 */
} ring_t;

typedef struct {
    int w, h, gw, gh, nb;
    float cx, cy;     /* screen centre, pixels */
    float r0, dot_s, glow_gain, ring_gain;
    bool glow;
    int stripes;

    uint16_t *glowbuf;  /* the gradient alone, as on the canvas */
    int32_t *grid;      /* gw x gh x 3, Q16 RGB565 channel units */
    uint32_t *grid_at;  /* frame stamp per grid row */
    float *ex, *ey;     /* 5 x gw, 5 x gh: four blobs and the falloff */
    int32_t *rowv;      /* gw x 3, Q16 */
    int16_t *chord0, *chord1; /* the glass's pixels per row */
    int16_t *band_x0, *band_x1;
    ring_t ring[OBK_HOME_RINGS];
    sprite_t *spr;
    int nspr;
    rect_t *rect_old, *rect_new;
    int nold, nnew;
    float *stripe_e;
    uint8_t *drawn;  /* per band: gradient redrawn this frame */
    side_t *sides;   /* per band, left then right */

    uint32_t frame;
#ifdef OBK_HOST_TEST
    obk_home_frame_t last; /* what obk_home_draw last drew */
    uint32_t draws;
#endif
    int next_stripe;
    bool full;
    obk_home_stats_t stats;
} raster_t;

/* The hot loops stay out of line: each is timed and counted on its own, and
 * none of them grows obk_home_compose's stack frame. */
#define OUT_OF_LINE __attribute__((noinline))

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
        rot[k].frac = f < 1.0f ? f : 0.0f;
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
    if (w <= 0 || h <= 0 || cfg == NULL || cfg->r_px <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const int gw = (w + GS - 1) / GS + 1, gh = (h + GS - 1) / GS + 1;
    const int nb = (h + BAND_ROWS - 1) / BAND_ROWS;
    const int stripes = cfg->stripes < 1 ? 1 : cfg->stripes > nb ? nb : cfg->stripes;

    size_t total = align8(sizeof(raster_t));
    const size_t o_glow = total;
    total += cfg->glow ? align8((size_t)w * h * sizeof(uint16_t)) : 0;
    const size_t o_grid = total;
    total += align8((size_t)gw * gh * 3 * sizeof(int32_t));
    const size_t o_grid_at = total;
    total += align8((size_t)gh * sizeof(uint32_t));
    const size_t o_ex = total;
    total += align8((size_t)5 * gw * sizeof(float));
    const size_t o_ey = total;
    total += align8((size_t)5 * gh * sizeof(float));
    const size_t o_rowv = total;
    total += align8((size_t)gw * 3 * sizeof(int32_t));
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
    const size_t o_spr = total;
    total += align8((size_t)MAX_SPRITES * sizeof(sprite_t));
    const size_t o_rect = total;
    total += align8((size_t)2 * MAX_SPRITES * sizeof(rect_t));
    const size_t o_se = total;
    total += align8((size_t)stripes * sizeof(float));
    const size_t o_drawn = total;
    total += align8((size_t)nb);
    const size_t o_sides = total;
    total += align8((size_t)2 * nb * sizeof(side_t));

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
    r->dot_s = (float)cfg->r_px / WEB_R_CSS * (float)cfg->dot_scale_pct / 100.0f;
    r->glow_gain = (float)cfg->glow_gain_pct / 100.0f;
    r->ring_gain = (float)cfg->ring_gain_pct / 100.0f;
    r->glow = cfg->glow;
    r->stripes = stripes;
    r->glowbuf = cfg->glow ? (uint16_t *)(pool + o_glow) : NULL;
    r->grid = (int32_t *)(pool + o_grid);
    r->grid_at = (uint32_t *)(pool + o_grid_at);
    r->ex = (float *)(pool + o_ex);
    r->ey = (float *)(pool + o_ey);
    r->rowv = (int32_t *)(pool + o_rowv);
    r->chord0 = (int16_t *)(pool + o_chord);
    r->chord1 = r->chord0 + h;
    r->band_x0 = (int16_t *)(pool + o_band);
    r->band_x1 = r->band_x0 + nb;
    r->spr = (sprite_t *)(pool + o_spr);
    r->rect_old = (rect_t *)(pool + o_rect);
    r->rect_new = r->rect_old + MAX_SPRITES;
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
    r->full = true;
    s_r = r;
    ESP_LOGI(TAG, "home field: R %d px, dot scale %.2f px, %u B PSRAM", cfg->r_px,
             (double)r->dot_s, (unsigned)total);
    return ESP_OK;
}

void obk_home_restart(void)
{
    if (s_r != NULL) {
        s_r->full = true;
        s_r->nold = 0;
    }
}

/* ---------------- the gradient ---------------- */

static float r_scale(float e, float intro)
{
    return (1.0f + 0.03f * e) * (0.86f + 0.14f * smoothstepf(0.0f, 0.8f, intro));
}

/* The per-frame axis tables: each blob's exp(-(q.7 - a)^2 / r^2) and the
 * falloff's exp(-q^2), along x and along y. */
static OUT_OF_LINE void glow_axes(raster_t *r, const obk_home_frame_t *f)
{
    const double t = f->t;
    const float ax[4] = {
        (float)(-0.35 + 0.15 * sin(t * 0.30)), (float)(0.35 + 0.12 * cos(t * 0.22)),
        (float)(0.06 * sin(t * 0.20)), (float)(-0.10 + 0.20 * cos(t * 0.18 + 2.0)),
    };
    const float ay[4] = {
        (float)(0.25 + 0.12 * cos(t * 0.25)), (float)(0.05 + 0.15 * sin(t * 0.33)),
        (float)(-0.25 + 0.12 * cos(t * 0.27)), (float)(0.50 + 0.10 * sin(t * 0.31)),
    };
    static const float BR2[4] = { 0.75f * 0.75f, 0.75f * 0.75f, 0.68f * 0.68f, 0.5f * 0.5f };
    const float R = r->r0 * r_scale(f->e_glow, f->intro);
    for (int i = 0; i < r->gw; i++) {
        const float q = ((float)(i * GS) + 0.5f - r->cx) / R;
        const float qs = q * 0.7f;
        for (int b = 0; b < 4; b++) {
            const float d = qs - ax[b];
            r->ex[b * r->gw + i] = expf(-(d * d) / BR2[b]);
        }
        r->ex[4 * r->gw + i] = expf(-(q * q));
    }
    for (int i = 0; i < r->gh; i++) {
        /* GL's y runs up the screen. */
        const float q = (r->cy - ((float)(i * GS) + 0.5f)) / R;
        const float qs = q * 0.7f;
        for (int b = 0; b < 4; b++) {
            const float d = qs - ay[b];
            r->ey[b * r->gh + i] = expf(-(d * d) / BR2[b]);
        }
        r->ey[4 * r->gh + i] = expf(-(q * q));
    }
}

/* One grid row: the shader's colour and alpha, premultiplied, in Q16 RGB565
 * channel units, clamped so a dither threshold can never carry it past max. */
static OUT_OF_LINE void glow_grid_row(raster_t *r, int gy, float alpha)
{
    const int gw = r->gw, gh = r->gh;
    const float e0 = r->ey[0 * gh + gy], e1 = r->ey[1 * gh + gy], e2 = r->ey[2 * gh + gy];
    const float e3 = r->ey[3 * gh + gy], ef = r->ey[4 * gh + gy] * alpha;
    int32_t *out = &r->grid[(size_t)gy * gw * 3];
    for (int i = 0; i < gw; i++) {
        const float w0 = r->ex[i] * e0, w1 = r->ex[gw + i] * e1;
        const float w2 = r->ex[2 * gw + i] * e2, w3 = r->ex[3 * gw + i] * e3 * 0.5f;
        const float inv = 1.0f / (w0 + w1 + w2 + w3 + 1e-4f);
        const float a = r->ex[4 * gw + i] * ef;
        for (int c = 0; c < 3; c++) {
            float col = (C[0][c] * w0 + C[1][c] * w1 + C[3][c] * w2 + C[4][c] * w3) * inv;
            col = col + (1.0f - col) * 0.10f;
            const float v = clampf(col * a, 0.0f, 1.0f) * CH_MAX[c];
            out[i * 3 + c] = (int32_t)(v * 65536.0f + 0.5f);
        }
    }
}

/* Stretch one screen row from the grid into the gradient buffer and the
 * canvas. Values run in Q19 so the 8 px lerp is exact; the threshold is added
 * in Q19 too and the channel is the top bits. */
static OUT_OF_LINE uint32_t glow_row(raster_t *r, uint16_t *px, int32_t stride_px, int y)
{
    const int x0 = r->chord0[y], x1 = r->chord1[y];
    if (x0 > x1) {
        return 0;
    }
    const int gy = y >> GSH, fy = y & (GS - 1);
    const int32_t *top = &r->grid[(size_t)gy * r->gw * 3];
    const int32_t *bot = top + r->gw * 3;
    const int g0 = x0 >> GSH, g1 = (x1 >> GSH) + 1;
    int32_t *rv = r->rowv;
    for (int i = g0 * 3; i < (g1 + 1) * 3; i++) {
        rv[i] = top[i] * GS + (bot[i] - top[i]) * fy; /* Q19 */
    }
    const uint8_t *bay = BAYER[y & 3];
    const int32_t th[4] = {
        (2 * bay[0] + 1) << 14, (2 * bay[1] + 1) << 14, (2 * bay[2] + 1) << 14, (2 * bay[3] + 1) << 14,
    };
    uint16_t *g = &r->glowbuf[(size_t)y * r->w];
    uint16_t *o = &px[(size_t)y * stride_px];
    int x = x0;
    /* Whole 8 px cells, unrolled: the four thresholds stay in registers and
     * every store takes an immediate offset. The same arithmetic as below. */
    const int32_t t0 = th[0], t1 = th[1], t2 = th[2], t3 = th[3];
#define PIX(i, t)                                                                                          \
    do {                                                                                                   \
        const uint16_t p_ = (uint16_t)((((vr + (t)) >> 19) << 11) | (((vg + (t)) >> 19) << 5) |           \
                                       ((vb + (t)) >> 19));                                                \
        gp[i] = p_;                                                                                        \
        op[i] = p_;                                                                                        \
        vr += dr;                                                                                          \
        vg += dg;                                                                                          \
        vb += db;                                                                                          \
    } while (0)
    while (x <= x1) {
        if ((x & (GS - 1)) == 0 && x + GS - 1 <= x1) {
            const int32_t *a = &rv[(x >> GSH) * 3];
            const int32_t dr = (a[3] - a[0]) >> GSH, dg = (a[4] - a[1]) >> GSH, db = (a[5] - a[2]) >> GSH;
            int32_t vr = a[0], vg = a[1], vb = a[2];
            uint16_t *gp = &g[x], *op = &o[x];
            PIX(0, t0);
            PIX(1, t1);
            PIX(2, t2);
            PIX(3, t3);
            PIX(4, t0);
            PIX(5, t1);
            PIX(6, t2);
            PIX(7, t3);
            x += GS;
            continue;
        }
        const int gi = x >> GSH;
        const int end = ((gi + 1) << GSH) - 1 < x1 ? ((gi + 1) << GSH) - 1 : x1;
        const int32_t *a = &rv[gi * 3];
        /* (b - a) / 8 per pixel, carried in Q19 as (b - a) Q16 per pixel. */
        const int32_t dr = (a[3] - a[0]) >> GSH, dg = (a[4] - a[1]) >> GSH, db = (a[5] - a[2]) >> GSH;
        const int k = x - (gi << GSH);
        int32_t vr = a[0] + dr * k, vg = a[1] + dg * k, vb = a[2] + db * k;
        for (; x <= end; x++) {
            const int32_t t = th[x & 3];
            const uint16_t p = (uint16_t)((((vr + t) >> 19) << 11) | (((vg + t) >> 19) << 5) | ((vb + t) >> 19));
            g[x] = p;
            o[x] = p;
            vr += dr;
            vg += dg;
            vb += db;
        }
    }
#undef PIX
    return (uint32_t)(x1 - x0 + 1);
}

/* ---------------- the rings ---------------- */

static OUT_OF_LINE void build_sprites(raster_t *r, const obk_home_frame_t *f)
{
    const float e = f->e_ring;
    const float R = r->r0 * r_scale(e, f->intro);
    const float s = r->dot_s;
    const float alpha = 0.28f * (1.0f + 0.4f * e) * r->ring_gain;
    const double T = fmod(f->t * 0.9, 6.283185307179586);
    const float sin_t = (float)sin(T), cos_t = (float)cos(T);
    r->nspr = 0;
    for (int k = 0; k < OBK_HOME_RINGS; k++) {
        ring_t *rg = &r->ring[k];
        const float fk = (float)k;
        const int n = rg->n;
        const float cell = rg->cell, frac = f->rot[k].frac;
        const int32_t cells = f->rot[k].cells;
        const float rk = R * (1.08f + 0.085f * fk) * (1.0f - 0.04f * e);
        const float pk = clampf((f->intro - 0.15f - 0.12f * fk) / 0.6f, 0.0f, 1.0f);
        const float cos_f = cosf(frac * cell), sin_f = sinf(frac * cell);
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
            const float from_top = fabsf(m - 6.28318f * floorf(m / 6.28318f) - 3.14159f);
            const float shown = 1.0f - smoothstepf(pk * 3.4f - 0.35f, pk * 3.4f, from_top);
            const float tw = 0.6f + 0.4f * (sin_t * d->cosb + cos_t * d->sinb);
            const float a = d->opb * tw * alpha * shown;
            if (a <= 0.0f || r->nspr >= MAX_SPRITES) {
                continue;
            }
            const int ti = j + n / 2 + 1;
            const float cj = rg->cos_j[ti], sj = rg->sin_j[ti];
            const float cos_a = cj * cos_f - sj * sin_f, sin_a = sj * cos_f + cj * sin_f;
            const float rr = rk + d->jit * R;
            sprite_t *sp = &r->spr[r->nspr++];
            sp->sx = r->cx + cos_a * rr;
            sp->sy = r->cy - sin_a * rr;
            const float size = d->size_u * s;
            sp->lo = size - s;
            sp->hi = size + 1.1f * s;
            sp->inv = 1.0f / (sp->hi - sp->lo);
            sp->a = a;
            const float mix = 0.5f + 0.5f * sin_a;
            for (int c = 0; c < 3; c++) {
                float dc = C[3][c] + (C[0][c] - C[3][c]) * mix;
                dc = dc + (1.0f - dc) * 0.3f;
                sp->dc[c] = dc * CH_MAX[c];
            }
            sp->cell = cell;
            sp->frac = frac;
            sp->j = (int16_t)j;
            sp->own = (j == jlo || j == jhi || big) ? 1 : 0;
        }
    }
}

/* Draw one sprite over px, blending with what px holds. Returns its box. */
static OUT_OF_LINE uint32_t draw_sprite(const raster_t *r, uint16_t *px, int32_t stride_px, const sprite_t *sp,
                            rect_t *box)
{
    int x0 = (int)floorf(sp->sx - sp->hi), x1 = (int)floorf(sp->sx + sp->hi);
    int y0 = (int)floorf(sp->sy - sp->hi), y1 = (int)floorf(sp->sy + sp->hi);
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > r->w - 1 ? r->w - 1 : x1;
    y1 = y1 > r->h - 1 ? r->h - 1 : y1;
    box->x0 = (int16_t)x0;
    box->y0 = (int16_t)y0;
    box->x1 = (int16_t)x1;
    box->y1 = (int16_t)y1;
    const float hi2 = sp->hi * sp->hi;
    uint32_t n = 0;
    for (int y = y0; y <= y1; y++) {
        const float dy = (float)y + 0.5f - sp->sy;
        const float dy2 = dy * dy;
        const uint8_t *bay = BAYER[y & 3];
        uint16_t *o = &px[(size_t)y * stride_px];
        for (int x = x0; x <= x1; x++) {
            const float dx = (float)x + 0.5f - sp->sx;
            const float d2 = dx * dx + dy2;
            if (d2 >= hi2) {
                continue;
            }
            if (sp->own) {
                const float ang = atan2f(r->cy - ((float)y + 0.5f), (float)x + 0.5f - r->cx);
                if ((int)floorf(ang / sp->cell - sp->frac + 0.5f) != sp->j) {
                    continue;
                }
            }
            const float u = clampf((sqrtf(d2) - sp->lo) * sp->inv, 0.0f, 1.0f);
            float da = (1.0f - u * u * (3.0f - 2.0f * u)) * sp->a;
            da = da > 1.0f ? 1.0f : da;
            const uint16_t bg = o[x];
            const float br = (float)(bg >> 11), bgn = (float)((bg >> 5) & 0x3F), bb = (float)(bg & 0x1F);
            const float th = ((float)bay[x & 3] + 0.5f) * (1.0f / 16.0f);
            const int qr = (int)(br + (sp->dc[0] - br) * da + th);
            const int qg = (int)(bgn + (sp->dc[1] - bgn) * da + th);
            const int qb = (int)(bb + (sp->dc[2] - bb) * da + th);
            o[x] = (uint16_t)((qr << 11) | (qg << 5) | qb);
            n++;
        }
    }
    return n;
}

/* ---------------- the frame ---------------- */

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
    if (full) {
        memset(drawn, 1, (size_t)nb);
    } else if (r->glow) {
        const bool all = f->intro < 1.0f;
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
                if (!drawn[b]) {
                    continue;
                }
                for (int y = b * BAND_ROWS; y < (b + 1) * BAND_ROWS && y < r->h; y++) {
                    st.glow_px += glow_row(r, px, stride_px, y);
                }
            }
            for (int s = 0; s < r->stripes; s++) {
                if (drawn[s * nb / r->stripes]) {
                    r->stripe_e[s] = f->e_glow;
                }
            }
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

    const int64_t t2 = esp_timer_get_time();
    /* Erase last frame's dots wherever the gradient was not just redrawn. */
    for (int i = 0; i < r->nold; i++) {
        const rect_t *b = &r->rect_old[i];
        for (int y = b->y0; y <= b->y1; y++) {
            if (drawn[y / BAND_ROWS]) {
                continue;
            }
            uint16_t *o = &px[(size_t)y * stride_px + b->x0];
            const size_t n = (size_t)(b->x1 - b->x0 + 1) * sizeof(uint16_t);
            if (r->glow) {
                memcpy(o, &r->glowbuf[(size_t)y * r->w + b->x0], n);
            } else {
                memset(o, 0, n);
            }
        }
    }
    build_sprites(r, f);
    for (int i = 0; i < r->nspr; i++) {
        st.dot_px += draw_sprite(r, px, stride_px, &r->spr[i], &r->rect_new[i]);
    }
    r->nnew = r->nspr;
    st.dots_us = (uint32_t)(esp_timer_get_time() - t2);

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
        side_t *sides = r->sides;
        for (int b = 0; b < 2 * nb; b++) {
            sides[b] = (side_t){ 1, 0, 0, -1 };
        }
        for (int pass = 0; pass < 2; pass++) {
            const rect_t *list = pass ? r->rect_new : r->rect_old;
            const int cnt = pass ? r->nnew : r->nold;
            for (int i = 0; i < cnt; i++) {
                const rect_t *bx = &list[i];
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
        if (na > max_areas) {
            areas[0] = (lv_area_t){ 0, 0, r->w - 1, r->h - 1 };
            na = 1;
        }
    }
    for (int i = 0; i < na; i++) {
        st.inv_px += (uint32_t)((areas[i].x2 - areas[i].x1 + 1) * (areas[i].y2 - areas[i].y1 + 1));
    }
    st.areas = (uint32_t)na;

    /* This frame's dots are next frame's to erase. */
    rect_t *tmp = r->rect_old;
    r->rect_old = r->rect_new;
    r->rect_new = tmp;
    r->nold = r->nnew;
    r->stats = st;
    return na;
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
    return s_r != NULL ? s_r->glowbuf : NULL;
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
    if (s_r == NULL) {
        return;
    }
    build_sprites(s_r, f);
    rect_t box;
    for (int i = 0; i < s_r->nspr; i++) {
        draw_sprite(s_r, px, stride_px, &s_r->spr[i], &box);
    }
}
#endif
