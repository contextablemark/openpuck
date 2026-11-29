/*
 * The OpenBot orb at full resolution. See obk_orb_raster.h.
 *
 * WHAT ONE FRAME IS
 *
 * The web orb (OpenBot shared/agent-orb.ts and agent-orb.tsx) is a stack of
 * CSS layers over a disc. This file draws the same stack, bottom to top, into
 * the canvas pixels it owns outright -- the same direct-to-canvas design as
 * orb_raster.c, and for the same reason: LVGL's draw pipeline has nothing to
 * offer a frame in which every pixel of the disc changes.
 *
 *   mesh     the low-res field (obk_field_render), bilinear-upsampled, then
 *            contrast C = max(D * 0.008, 1.5) and clamped. Upsampling FIRST is
 *            what keeps the contrast edges crisp at 466 px.
 *   dots     ::after -- a high-contrast copy of the mesh (contrast 2C) knocked
 *            out by the dot pattern, overlay-blended onto the mesh, faded by
 *            the radial mask from 0.35 R to 1.06 R.
 *   sheen    .agent-orb-sheen -- two white radial spots, screen-blended, on a
 *            layer that drifts and grows with the sheen phase.
 *   rim      .agent-orb-rim -- three inset box-shadows: a 1 px white ring, a
 *            lit top and a shaded bottom.
 *   bloom    outside the disc only, the c2 glow behind it, over black, out to
 *            its box 0.12 D past the disc's edge and black beyond. On the
 *            round panel that edge is always off the glass.
 *
 * Everything inside the disc lives in ELEMENT space: the web's disc is one
 * element scaled by `scale`, so its dots, mask, sheen and rim all scale with
 * it. A screen pixel maps to element coordinates by 1/k (k = R / (D/2)) and
 * every table below is built once, in element pixels, at init. The bloom is a
 * sibling of the disc on the web, so it is indexed in screen pixels instead,
 * by distance past the disc's edge.
 *
 * FIXED POINT
 *
 * Per pixel there is no float: channels are Q8 (0..255), alphas Q8 (256 = 1),
 * the folded light terms Q15, coordinates Q16 stepping by a per-row increment,
 * and every curve -- the mask alpha, the rim shadows, the sheen falloff, the
 * dot overlay, the bloom -- is a LUT. Radial LUTs are indexed by squared radius
 * (r^2 / 16 element px^2), so no pixel ever takes a square root. Floats appear
 * once per frame and once per row.
 *
 * WHERE THE TIME GOES
 *
 * A frame touches the disc (~170 k px at D = 466) plus the bloom annulus, and
 * nothing else. The previous frame's extent is remembered, and a frame covers
 * max(this, previous) so a shrinking disc never leaves a ring behind. Rows
 * outside that are not read or written, and LVGL is handed one area per
 * 16-row band rather than the panel. Inside the disc, disc_row() keeps the
 * per-pixel loop to about 90 Xtensa instructions (esp32s3 gcc -O2); see there.
 */

#include "obk_orb_raster.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "obk_raster";

/* Radial LUT index = r^2 in Q8 element px^2, shifted down: r^2 / 16. At the
 * disc's edge (r = 233) one step is 0.034 px, fine enough for the 1 px ring. */
#define R2_SHIFT 12
#define R2_STEP 16.0f

/* Sheen falloff entries, over the normalised squared distance d^2 / radius^2. */
#define SHEEN_N 1024

/* Bloom LUT entries per pixel of distance past the disc. */
#define BLOOM_PER_PX 4

/* Simpson steps for the bloom's radial blur integral, at init. Even. */
#define BLOOM_STEPS 128

/* One row of the frame, as inclusive pixel columns: the extent (disc +
 * bloom), the disc, and the disc's interior clear of the rim's ring (see
 * disc_row). An empty range has x0 > x1. */
typedef struct {
    int16_t xe0, xe1, xd0, xd1, xm0, xm1;
} span_t;

/* Everything, in one PSRAM pool; .bss holds only the pointer. */
typedef struct {
    int d, n;
    int mask_w;          /* mask side: D, or the tile pitch on ladder rung 2 */
    float half;          /* D / 2, the disc radius in element px */
    float contrast;      /* C */
    float rim;           /* max(0.06 D, 1.5), element px */
    float reach;         /* bloom box past the disc: 0.12 D, screen px */

    uint8_t *mask;       /* dot coverage, mask_w^2, 255 = on a dot */
    uint16_t *mask_a;    /* radial mask alpha, Q8 */
    int mask_a_len;
    uint8_t *ring, *top, *bot; /* rim alphas, Q8, by squared radius */
    int rim_len;
    uint8_t *sheen1, *sheen2;  /* spot alphas by d^2 / radius^2 */
    int16_t *ov;         /* per level m: overlay(m, 0), then the full-gap delta */
    uint16_t *bloom;     /* blurred bloom alpha, Q12, by distance past the disc */
    uint16_t *bloom565;  /* this frame's bloom colour per entry, RGB565 */
    int bloom_len;
    span_t *span;        /* per row offset from the centre, rebuilt per frame */
    int span_cap;
    int16_t *rowbuf;     /* one upsampled-in-y field row, Q8 after contrast */
    int16_t *band_x0, *band_x1;
    int band_cap;

    /* What the last compose did. */
    float prev_ext;
    int y_lo, y_hi, band_first, band_count;
    uint32_t px, bands;
} raster_t;

static raster_t *s_r;
static uint32_t s_bloom_rgb;

static inline int32_t clamp_i(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float clamp_f(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Non-negative remainder. */
static inline float pos_mod(float v, float m)
{
    float r = fmodf(v, m);
    if (r < 0.0f) {
        r += m;
    }
    return r >= m ? 0.0f : r;
}

/* Standard normal CDF. */
static float phi(float z)
{
    return 0.5f * erfcf(-z * 0.70710678f);
}

/* exp(-x) * I0(x), Abramowitz & Stegun 9.8.1-9.8.2. */
static float i0e(float x)
{
    if (x < 3.75f) {
        float t = x / 3.75f;
        t *= t;
        float i0 = 1.0f + t * (3.5156229f + t * (3.0899424f + t * (1.2067492f +
                   t * (0.2659732f + t * (0.0360768f + t * 0.0045813f)))));
        return i0 * expf(-x);
    }
    float t = 3.75f / x;
    float p = 0.39894228f + t * (0.01328592f + t * (0.00225319f + t * (-0.00157565f +
              t * (0.00916281f + t * (-0.02057706f + t * (0.02635537f +
              t * (-0.01647633f + t * 0.00392377f)))))));
    return p / sqrtf(x);
}

/*
 * The bloom's alpha at distance rho from the centre, before glow.
 *
 * agent-orb.tsx: a box 0.12 D past the orb on every side (so 1.24 D across)
 * holding radial-gradient(circle, c2 0%, transparent 64%), blurred by 0.28 D.
 * The gradient runs to 64% of the box's farthest-corner distance, a cone of
 * radius a = 0.64 * 0.62 D * sqrt 2. Blurring a radial function is a 1-D
 * integral against the Gaussian's radial kernel:
 *   B(rho) = int_0^a cone(s) (s / sigma^2) exp(-(rho - s)^2 / 2 sigma^2) i0e(rho s / sigma^2) ds
 * with i0e keeping the Bessel term finite.
 */
static float bloom_profile(float rho, float d)
{
    const float a = 0.64f * 0.62f * 1.41421356f * d;
    const float sigma = 0.28f * d;
    const float inv_s2 = 1.0f / (sigma * sigma);
    const float h = a / BLOOM_STEPS;
    float sum = 0.0f;
    /* Both ends of the integrand are zero (s = 0, cone(a) = 0). */
    for (int i = 1; i < BLOOM_STEPS; i++) {
        float s = h * (float)i;
        float g = (1.0f - s / a) * s * inv_s2 *
                  expf(-(rho - s) * (rho - s) * 0.5f * inv_s2) * i0e(rho * s * inv_s2);
        sum += g * ((i & 1) ? 4.0f : 2.0f);
    }
    return sum * h / 3.0f;
}

/*
 * The ::after dot pattern: dots of radius `rad` centred in each `pitch` cell
 * from the element's origin (background-position 0 0), anti-aliased over one
 * pixel. A pixel near a cell edge can be reached by a neighbour's dot, so the
 * 3 x 3 neighbourhood is summed.
 */
static void build_mask(uint8_t *m, int w, float pitch, float rad)
{
    const float reach = rad + 0.5f;
    for (int y = 0; y < w; y++) {
        float py = (float)y + 0.5f;
        float ty = floorf(py / pitch);
        for (int x = 0; x < w; x++) {
            float px = (float)x + 0.5f;
            float tx = floorf(px / pitch);
            float cov = 0.0f;
            for (int j = -1; j <= 1; j++) {
                float dy = py - (ty + (float)j + 0.5f) * pitch;
                if (fabsf(dy) >= reach) {
                    continue;
                }
                for (int i = -1; i <= 1; i++) {
                    float dx = px - (tx + (float)i + 0.5f) * pitch;
                    float d2 = dx * dx + dy * dy;
                    if (d2 < reach * reach) {
                        cov += fminf(reach - sqrtf(d2), 1.0f);
                    }
                }
            }
            m[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)(fminf(cov, 1.0f) * 255.0f + 0.5f);
        }
    }
}

static size_t align8(size_t v)
{
    return (v + 7u) & ~(size_t)7u;
}

esp_err_t obk_raster_init(int diameter, int lowres, int dot_pitch_q8)
{
    if (s_r != NULL) {
        return ESP_OK;
    }
    if (diameter < 8 || lowres < 2 || dot_pitch_q8 < 256) {
        ESP_LOGE(TAG, "bad geometry: diameter %d, lowres %d, pitch_q8 %d",
                 diameter, lowres, dot_pitch_q8);
        return ESP_ERR_INVALID_ARG;
    }

    const float d = (float)diameter;
    const float half = d * 0.5f;
    const float rim = fmaxf(0.06f * d, 1.5f);
    const float reach = 0.12f * d;
    /* Ladder rung 2: a whole-pixel pitch repeats exactly, so one tile will do. */
    const int mask_w = (dot_pitch_q8 % 256 == 0) ? dot_pitch_q8 / 256 : diameter;
    const int mask_a_len = (int)(half * half / R2_STEP) + 2;
    const float rim_r = half + 1.2f * rim + 2.0f;
    const int rim_len = (int)(rim_r * rim_r / R2_STEP) + 2;
    /* The bloom LUT's distance axis is t = d + d^2 / D (see compose). */
    const float t_max = reach + reach * reach / d;
    const int bloom_len = (int)ceilf(t_max * BLOOM_PER_PX) + 2;
    const int span_cap = diameter + 1;
    const int band_cap = (2 * span_cap + 1) / OBK_RASTER_BAND_ROWS + 2;

    const size_t o_mask = align8(sizeof(raster_t));
    const size_t o_ma = align8(o_mask + (size_t)mask_w * (size_t)mask_w);
    const size_t o_ring = align8(o_ma + (size_t)mask_a_len * sizeof(uint16_t));
    const size_t o_top = align8(o_ring + (size_t)rim_len);
    const size_t o_bot = align8(o_top + (size_t)rim_len);
    const size_t o_sh1 = align8(o_bot + (size_t)rim_len);
    const size_t o_sh2 = align8(o_sh1 + SHEEN_N);
    const size_t o_ov = align8(o_sh2 + SHEEN_N);
    const size_t o_bl = align8(o_ov + 512 * sizeof(int16_t));
    const size_t o_bl565 = align8(o_bl + (size_t)bloom_len * sizeof(uint16_t));
    const size_t o_span = align8(o_bl565 + (size_t)bloom_len * sizeof(uint16_t));
    const size_t o_row = align8(o_span + (size_t)span_cap * sizeof(span_t));
    const size_t o_bx0 = align8(o_row + (size_t)lowres * 3 * sizeof(int16_t));
    const size_t o_bx1 = align8(o_bx0 + (size_t)band_cap * sizeof(int16_t));
    const size_t total = o_bx1 + (size_t)band_cap * sizeof(int16_t);

    uint8_t *pool = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (pool == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the raster tables (%u B)", (unsigned)total);
        return ESP_ERR_NO_MEM;
    }

    raster_t *r = (raster_t *)pool;
    memset(r, 0, sizeof(*r));
    r->d = diameter;
    r->n = lowres;
    r->mask_w = mask_w;
    r->half = half;
    r->contrast = fmaxf(d * 0.008f, 1.5f);
    r->rim = rim;
    r->reach = reach;
    r->mask = pool + o_mask;
    r->mask_a = (uint16_t *)(pool + o_ma);
    r->mask_a_len = mask_a_len;
    r->ring = pool + o_ring;
    r->top = pool + o_top;
    r->bot = pool + o_bot;
    r->rim_len = rim_len;
    r->sheen1 = pool + o_sh1;
    r->sheen2 = pool + o_sh2;
    r->ov = (int16_t *)(pool + o_ov);
    r->bloom = (uint16_t *)(pool + o_bl);
    r->bloom565 = (uint16_t *)(pool + o_bl565);
    r->bloom_len = bloom_len;
    r->span = (span_t *)(pool + o_span);
    r->span_cap = span_cap;
    r->rowbuf = (int16_t *)(pool + o_row);
    r->band_x0 = (int16_t *)(pool + o_bx0);
    r->band_x1 = (int16_t *)(pool + o_bx1);
    r->band_cap = band_cap;

    build_mask(r->mask, mask_w, (float)dot_pitch_q8 / 256.0f, fmaxf(d * 0.008f, 0.1f));

    /* mask-image: radial-gradient(black 25%, transparent 75%) of the
     * farthest-corner distance, i.e. 1 at 0.35 R falling to 0 at 1.06 R. */
    for (int i = 0; i < mask_a_len; i++) {
        float rr = sqrtf(R2_STEP * ((float)i + 0.5f)) / half;
        float a = clamp_f((1.06f - rr) / (1.06f - 0.35f), 0.0f, 1.0f);
        r->mask_a[i] = (uint16_t)(a * 256.0f + 0.5f);
    }

    /*
     * The rim's inset shadows. An inset shadow offset by (0, o) and blurred by
     * b paints everything inside the disc NOT covered by the disc moved by o,
     * blurred with sigma b / 2. Its alpha is therefore a function of the
     * distance to the moved disc's centre alone, and compose looks it up by
     * that squared distance -- the move is vertical, so it is a per-row offset.
     */
    for (int i = 0; i < rim_len; i++) {
        float rr = sqrtf(R2_STEP * ((float)i + 0.5f));
        float in = half - rr;
        float ring = 0.16f * clamp_f(rr - (half - 1.5f), 0.0f, 1.0f);
        float top = 0.22f * (1.0f - phi(in / rim));
        float bot = 0.40f * (1.0f - phi(in / (1.2f * rim)));
        r->ring[i] = (uint8_t)(ring * 256.0f + 0.5f);
        r->top[i] = (uint8_t)(top * 256.0f + 0.5f);
        r->bot[i] = (uint8_t)(bot * 256.0f + 0.5f);
    }

    /* Each spot fades linearly in distance: 1 - sqrt(d^2 / radius^2). */
    for (int i = 0; i < SHEEN_N; i++) {
        float f = 1.0f - sqrtf(((float)i + 0.5f) / SHEEN_N);
        r->sheen1[i] = (uint8_t)(0.32f * 256.0f * f + 0.5f);
        r->sheen2[i] = (uint8_t)(0.07f * 256.0f * f + 0.5f);
    }

    /*
     * The dot overlay as a per-channel LUT. With the mesh m = clamp(u) and the
     * 2C copy s = clamp(2u - .5), s is a function of m alone, so overlay(m, s)
     * is too. And overlay(b, s k) is linear in the knock-out k = 1 - coverage
     * on both of its branches, so the dotted value is exactly
     *   v = overlay(m, 0) + k (overlay(m, s) - overlay(m, 0)).
     */
    for (int m = 0; m < 256; m++) {
        float b = (float)m / 255.0f;
        float sm = clamp_f(2.0f * b - 0.5f, 0.0f, 1.0f);
        float v0 = b <= 0.5f ? 0.0f : 2.0f * b - 1.0f;
        float v1 = b <= 0.5f ? 2.0f * b * sm : 1.0f - 2.0f * (1.0f - b) * (1.0f - sm);
        r->ov[2 * m] = (int16_t)lrintf(v0 * 255.0f);
        r->ov[2 * m + 1] = (int16_t)(lrintf(v1 * 255.0f) - lrintf(v0 * 255.0f));
    }

    /* Entry i is t = i / BLOOM_PER_PX past the disc, on the D / 2 disc. */
    for (int i = 0; i < bloom_len; i++) {
        float t = (float)i / BLOOM_PER_PX;
        float past = sqrtf(half * half + d * t) - half;
        float b = past <= reach ? bloom_profile(half + past, d) : 0.0f;
        r->bloom[i] = (uint16_t)(clamp_f(b, 0.0f, 1.0f) * 4096.0f + 0.5f);
    }

    s_r = r;
    ESP_LOGI(TAG, "raster D %d, lowres %d, mask %dx%d, %u B PSRAM",
             diameter, lowres, mask_w, mask_w, (unsigned)total);
    return ESP_OK;
}

void obk_raster_set_palette(const obk_palette_t *pal)
{
    if (pal != NULL) {
        s_bloom_rgb = pal->c[1];
    }
}

/* Per-frame values the disc loop reads, in element space. */
typedef struct {
    int32_t dex;            /* element px per screen px, Q16 */
    int32_t dfx;            /* field px per screen px, Q16 */
    int32_t fmax;           /* last valid field x, Q16 */
    int32_t mwq;            /* mask side, Q16 */
    int32_t s1x, s2x;       /* sheen spot centres' x, Q16, relative to centre */
    int32_t s1r2, s2r2;     /* spot radii squared, Q4 */
    int32_t s1inv, s2inv;   /* SHEEN_N << 20 / radius^2 */
    uint32_t inv_dfx, inv_dex; /* floor((2^32 - 1) / step), for steps_until */
    float inv_k, nd, s1y, s2y, top_y, bot_y;
} frame_t;

/* One row's squared-distance terms: to the centre and the rim's two moved
 * discs (Q8, for the radial LUTs), and to the sheen spots (Q4). */
typedef struct {
    int32_t ey2, et2, eb2, d1y2, d2y2;
} row_terms_t;

/* A pixel's light as the three terms of out = (m * a + v * b + t) >> 15, where
 * m is the mesh and v the dotted overlay: a and b split the light's multiplier
 * by the mask alpha, t is its additive white. */
typedef struct {
    int32_t a, b, t;
} light_t;

/* The light at element x (Q16, relative to the centre) on one row. */
static inline light_t light_at(const raster_t *r, const frame_t *fr, const row_terms_t *rt,
                               int32_t exq)
{
    const int32_t ex4 = exq >> 12;
    const int32_t ex2 = ex4 * ex4;
    const int32_t rim_last = r->rim_len - 1;
    const int32_t i = clamp_i((ex2 + rt->ey2) >> R2_SHIFT, 0, rim_last);
    const int32_t ma = r->mask_a[i < r->mask_a_len ? i : r->mask_a_len - 1];

    /* Sheen: two spots, screen-combined: 1 - (1 - a1)(1 - a2). */
    int32_t as = 0;
    int32_t dx = (exq - fr->s1x) >> 14;
    int32_t dd = dx * dx + rt->d1y2;
    if (dd < fr->s1r2) {
        as = r->sheen1[(dd * fr->s1inv) >> 20];
    }
    dx = (exq - fr->s2x) >> 14;
    dd = dx * dx + rt->d2y2;
    if (dd < fr->s2r2) {
        int32_t a2 = r->sheen2[(dd * fr->s2inv) >> 20];
        as = as + a2 - ((as * a2) >> 8);
    }

    /*
     * Screen with white, then the rim's shadows in paint order (the last
     * listed is painted first): black bottom, white top, white ring. All of it
     * is one multiply-add per channel:
     *   o' = o (1-as) M + 255 as M + 255 (at (1-ar) + ar),  M = (1-ab)(1-at)(1-ar)
     */
    const int32_t ar = r->ring[i];
    const int32_t at = r->top[clamp_i((ex2 + rt->et2) >> R2_SHIFT, 0, rim_last)];
    const int32_t ab = r->bot[clamp_i((ex2 + rt->eb2) >> R2_SHIFT, 0, rim_last)];
    const int32_t m = (((256 - ab) * (256 - at)) >> 8) * (256 - ar) >> 8;
    const int32_t add = (255 * (at * (256 - ar) + (ar << 8))) >> 8;
    const int32_t mt = ((256 - as) * m) >> 8;
    light_t l = {
        .a = ((256 - ma) * mt) >> 1,
        .b = (ma * mt) >> 1,
        .t = (((255 * as * m) >> 8) + add) << 7,
    };
    return l;
}

/* One channel: mesh m, dotted overlay v (see the ov LUT), then mask alpha and
 * light. u is the contrasted mesh, unclamped, in 1/256ths of a level; keep is
 * the dot knock-out, 256 between dots and 0 on one. */
static inline int32_t channel(int32_t u, int32_t keep, light_t l, const int16_t *ov)
{
    const int32_t m = clamp_i(u >> 8, 0, 255);
    const int32_t v = ov[2 * m] + ((ov[2 * m + 1] * keep) >> 8);
    return (m * l.a + v * l.b + l.t) >> 15;
}

/* One pixel, packed RGB565. */
static inline uint16_t shade(int32_t ur, int32_t ug, int32_t ub, int32_t cov, light_t l,
                             const int16_t *ov)
{
    const int32_t keep = 256 - cov - (cov >> 7);
    const int32_t cr = channel(ur, keep, l, ov);
    const int32_t cg = channel(ug, keep, l, ov);
    const int32_t cb = channel(ub, keep, l, ov);
    return (uint16_t)(((cr >> 3) << 11) | ((cg >> 2) << 5) | (cb >> 3));
}

/* The mesh across one field cell: value and per-pixel step in 1/256ths of a
 * level, and how many pixels are left before the next cell. */
typedef struct {
    int32_t r, g, b, dr, dg, db, left;
} mesh_t;

/* Pixels until q (Q16) reaches `lim`, stepping by `step`, given
 * inv = floor((2^32 - 1) / step). Never more than the true count -- at worst
 * one fewer, which only ends a run a pixel early. */
static inline int32_t steps_until(int32_t q, int32_t lim, uint32_t inv)
{
    return (int32_t)(((uint64_t)(uint32_t)(lim - q - 1) * inv) >> 32) + 1;
}

/* The mesh at field x (Q16). Outside the field it holds the edge value. */
static inline mesh_t field_cell(const int16_t *rb, int32_t fxq, int32_t fmax, int32_t dfx,
                                uint32_t inv_dfx, int n)
{
    mesh_t ms;
    if (fxq < 0 || fxq > fmax) {
        const int16_t *a = &rb[fxq < 0 ? 0 : (n - 1) * 3];
        ms.r = a[0] * 256;
        ms.g = a[1] * 256;
        ms.b = a[2] * 256;
        ms.dr = ms.dg = ms.db = 0;
        ms.left = fxq < 0 ? steps_until(fxq, 0, inv_dfx) : INT32_MAX;
        return ms;
    }
    const int32_t i = fxq >> 16;
    const int32_t w = (fxq >> 8) & 0xFF;
    const int16_t *a = &rb[i * 3];
    const int32_t er = a[3] - a[0], eg = a[4] - a[1], eb = a[5] - a[2];
    ms.r = a[0] * 256 + er * w;
    ms.g = a[1] * 256 + eg * w;
    ms.b = a[2] * 256 + eb * w;
    ms.dr = (er * dfx) >> 8;
    ms.dg = (eg * dfx) >> 8;
    ms.db = (eb * dfx) >> 8;
    ms.left = steps_until(fxq, (i + 1) << 16, inv_dfx);
    return ms;
}

/* Pixels between exact light evaluations in a row's interior. */
#define LIGHT_STEP 8

/*
 * One row of the disc, columns x0..x1.
 *
 * WHY NOT EVERYTHING PER PIXEL. Done naively, per pixel, this is ~250 Xtensa
 * instructions, which over ~170 k pixels is several times the frame. Two
 * things in it are smooth and can be stepped instead of evaluated:
 *   - the mesh is a bilinear upsample, so within one field cell (~8 px) it is
 *     exactly linear in x: one add per channel, re-derived at each cell edge;
 *   - the light (mask alpha, sheen, the rim's two shadows) varies over tens of
 *     pixels, so it is evaluated every LIGHT_STEP pixels and stepped between.
 * The one sharp light term is the rim's 1 px ring, so columns outside
 * xm0..xm1 -- where the ring lives -- evaluate light at every pixel.
 *
 * Against evaluating everything per pixel, the result differs by at most one
 * RGB565 step, on ~4% of pixels.
 *
 * The row is walked in RUNS that end wherever a field cell, a light segment
 * or (on the tiled mask) a mask period ends, so the per-pixel loop has no
 * branches of its own.
 */
static void disc_row(const raster_t *r, const frame_t *fr, uint16_t *out, int32_t x0, int32_t x1,
                     int32_t xm0, int32_t xm1, float dy, float cx, const obk_field_t *f)
{
    const int n = r->n;
    const float half = r->half;
    const float ey = dy * fr->inv_k;       /* element y, relative to centre */
    const float ey_abs = ey + half;

    /* The field, interpolated in y and put through contrast for this row. */
    float fy = clamp_f(ey_abs * fr->nd - 0.5f, 0.0f, (float)(n - 1));
    int j0 = (int)fy;
    if (j0 > n - 2) {
        j0 = n - 2;
    }
    const float wy = fy - (float)j0;
    const float *r0 = &f->rgb[(size_t)j0 * (size_t)n * 3];
    const float *r1 = r0 + (size_t)n * 3;
    const float cq = r->contrast * 256.0f;
    for (int i = 0; i < n * 3; i++) {
        float v = r0[i] + (r1[i] - r0[i]) * wy;
        r->rowbuf[i] = (int16_t)clamp_f((v - 0.5f) * cq + 128.0f, -32000.0f, 32000.0f);
    }
    const int16_t *rb = r->rowbuf;
    const int16_t *ov = r->ov;

    const float mw = (float)r->mask_w;
    int my = (int)pos_mod(floorf(ey_abs), mw);
    if (my > r->mask_w - 1) {
        my = r->mask_w - 1;
    }
    const uint8_t *mrow = &r->mask[(size_t)my * (size_t)r->mask_w];

    row_terms_t rt;
    const int32_t ey4 = (int32_t)lrintf(ey * 16.0f);
    const int32_t et4 = (int32_t)lrintf((ey - fr->top_y) * 16.0f);
    const int32_t eb4 = (int32_t)lrintf((ey - fr->bot_y) * 16.0f);
    const int32_t d1y = (int32_t)lrintf((ey - fr->s1y) * 4.0f);
    const int32_t d2y = (int32_t)lrintf((ey - fr->s2y) * 4.0f);
    rt.ey2 = ey4 * ey4;
    rt.et2 = et4 * et4;
    rt.eb2 = eb4 * eb4;
    rt.d1y2 = d1y * d1y;
    rt.d2y2 = d2y * d2y;

    const float ex0 = ((float)x0 + 0.5f - cx) * fr->inv_k;   /* element x, rel. */
    const int32_t ex_start = (int32_t)lrintf(ex0 * 65536.0f);
    const int32_t dex = fr->dex, dfx = fr->dfx, fmax = fr->fmax, mwq = fr->mwq;
    int32_t fxq = (int32_t)lrintf(((ex0 + half) * fr->nd - 0.5f) * 65536.0f);
    int32_t mxq = (int32_t)lrintf(pos_mod(ex0 + half, mw) * 65536.0f);
    if (mxq >= mwq) {
        mxq -= mwq;
    }

    mesh_t ms = field_cell(rb, fxq, fmax, dfx, fr->inv_dfx, n);
    light_t l = { 0, 0, 0 }, st = { 0, 0, 0 }, next = { 0, 0, 0 };
    int32_t light_left = 0;
    int have_next = 0;

    int32_t x = x0;
    while (x <= x1) {
        if (light_left == 0) {
            const int32_t exq = ex_start + (x - x0) * dex;
            if (x >= xm0 && x <= xm1) {
                l = have_next ? next : light_at(r, fr, &rt, exq);
                light_left = xm1 - x + 1 < LIGHT_STEP ? xm1 - x + 1 : LIGHT_STEP;
                next = light_at(r, fr, &rt, exq + light_left * dex);
                /* Truncating division, so the stepped value never passes
                 * `next`. Only a row's last segment is short. */
                if (light_left == LIGHT_STEP) {
                    st.a = (next.a - l.a) / LIGHT_STEP;
                    st.b = (next.b - l.b) / LIGHT_STEP;
                    st.t = (next.t - l.t) / LIGHT_STEP;
                } else {
                    st.a = (next.a - l.a) / light_left;
                    st.b = (next.b - l.b) / light_left;
                    st.t = (next.t - l.t) / light_left;
                }
                have_next = 1;
            } else {
                l = light_at(r, fr, &rt, exq);
                st.a = st.b = st.t = 0;
                light_left = 1;
                have_next = 0;
            }
        }

        int32_t run = x1 - x + 1;
        if (light_left < run) {
            run = light_left;
        }
        if (ms.left < run) {
            run = ms.left;
        }
        const int32_t wrap_left = steps_until(mxq, mwq, fr->inv_dex);
        if (wrap_left < run) {
            run = wrap_left;
        }

        int32_t ur = ms.r, ug = ms.g, ub = ms.b;
        /* a and b are Q15, so both ride in one register as 16-bit lanes; the
         * stepped lanes stay within their endpoints, so no carry crosses. */
        uint32_t lab = (uint32_t)l.a + ((uint32_t)l.b << 16);
        const uint32_t sab = (uint32_t)st.a + ((uint32_t)st.b << 16);
        int32_t lt = l.t;
        int32_t mx = mxq;
        uint16_t *o = &out[x];
        for (int32_t j = 0; j < run; j++) {
            o[j] = shade(ur, ug, ub, mrow[mx >> 16],
                         (light_t){ (int32_t)(lab & 0xFFFF), (int32_t)(lab >> 16), lt }, ov);
            mx += dex;
            ur += ms.dr;
            ug += ms.dg;
            ub += ms.db;
            lab += sab;
            lt += st.t;
        }

        x += run;
        light_left -= run;
        l.a = (int32_t)(lab & 0xFFFF);
        l.b = (int32_t)(lab >> 16);
        l.t = lt;
        mxq = mx;
        while (mxq >= mwq) {
            mxq -= mwq;
        }
        fxq += run * dfx;
        ms.left -= run;
        if (ms.left <= 0) {
            ms = field_cell(rb, fxq, fmax, dfx, fr->inv_dfx, n);
        } else {
            ms.r = ur;
            ms.g = ug;
            ms.b = ub;
        }
    }
}

/* Bloom (or black, past its reach) for columns x0..x1 of one row. */
static void bloom_run(const raster_t *r, uint16_t *out, int32_t x0, int32_t x1, int32_t dy2,
                      int32_t w, int32_t r4, int32_t binv, int32_t qcap)
{
    const int32_t last = r->bloom_len - 1;
    for (int32_t x = x0; x <= x1; x++) {
        int32_t dx2 = 2 * x + 1 - w;
        int32_t q = dx2 * dx2 + dy2 - r4;
        /* Past qcap the entry is the last (zero) one; capping first keeps the
         * multiply inside 32 bits. */
        int32_t i = q <= 0 ? 0 : (q >= qcap ? last : (q * binv) >> 16);
        out[x] = r->bloom565[i];
    }
}

void obk_raster_compose(uint16_t *px, int32_t stride_px, int32_t w, int32_t h,
                        const obk_field_t *f, const obk_ai_preset_t *p,
                        float sheen_phase, float amp)
{
    raster_t *r = s_r;
    if (r == NULL || px == NULL || f == NULL || p == NULL || w <= 0 || h <= 0) {
        return;
    }
    r->px = 0;
    r->bands = 0;
    r->band_count = 0;
    if (f->n != r->n || f->rgb == NULL) {
        return;
    }

    const float d = (float)r->d;
    const float half = r->half;
    const float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float rad = fminf(half * (p->scale + amp * p->reactivity * 0.12f), (float)w * 0.5f);
    if (rad < 1.0f) {
        rad = 1.0f;
    }
    const float ext = rad + r->reach + 2.0f;
    const float ext_draw = fminf(fmaxf(ext, r->prev_ext), (float)(r->span_cap - 1));

    /* This frame's bloom colour per LUT entry: c2 * glow * 0.7 * B. */
    const int32_t g256 = clamp_i((int32_t)lrintf(p->glow * 0.7f * 256.0f), 0, 256);
    const int32_t br = (int32_t)((s_bloom_rgb >> 16) & 0xFF);
    const int32_t bg = (int32_t)((s_bloom_rgb >> 8) & 0xFF);
    const int32_t bb = (int32_t)(s_bloom_rgb & 0xFF);
    for (int i = 0; i < r->bloom_len; i++) {
        int32_t k = (int32_t)r->bloom[i] * g256;   /* Q20 alpha */
        int32_t cr = (br * k) >> 20, cg = (bg * k) >> 20, cb = (bb * k) >> 20;
        r->bloom565[i] = (uint16_t)(((cr >> 3) << 11) | ((cg >> 2) << 5) | (cb >> 3));
    }

    /*
     * Bloom index without a square root: with q = r^2 - R^2,
     *   t = q / 2R = past + past^2 / 2R,
     * which is the LUT's axis exactly at R = D/2 and within a pixel of it
     * over the whole scale range. In the 2x screen units bloom_run works in,
     * q4 = 4q, so index = t * BLOOM_PER_PX = q4 * BLOOM_PER_PX / 8R.
     */
    const int32_t r4 = (int32_t)lrintf(4.0f * rad * rad);
    const int32_t binv = (int32_t)lrintf(65536.0f * BLOOM_PER_PX / (8.0f * rad));
    const int32_t qcap = (int32_t)((float)(r->bloom_len - 1) * 65536.0f / (float)binv);

    frame_t fr;
    fr.inv_k = half / rad;
    fr.nd = (float)r->n / d;
    fr.dex = (int32_t)lrintf(fr.inv_k * 65536.0f);
    fr.dfx = (int32_t)lrintf(fr.inv_k * fr.nd * 65536.0f);
    fr.fmax = ((r->n - 1) << 16) - 1;
    fr.mwq = r->mask_w << 16;
    fr.inv_dfx = UINT32_MAX / (uint32_t)(fr.dfx > 0 ? fr.dfx : 1);
    fr.inv_dex = UINT32_MAX / (uint32_t)(fr.dex > 0 ? fr.dex : 1);
    fr.top_y = r->rim;           /* inset 0  rim       -> moved down */
    fr.bot_y = -1.2f * r->rim;   /* inset 0 -1.2 rim   -> moved up   */

    /* The sheen layer: translate(-6%,-4%) scale(1.05) -> translate(7%,6%)
     * scale(1.12), about the centre. A spot at layer point s lands at
     * t + sc * (s - centre), and its radius scales by sc. */
    const float ph = clamp_f(sheen_phase, 0.0f, 1.0f);
    const float tx = (-0.06f + 0.13f * ph) * d, ty = (-0.04f + 0.10f * ph) * d;
    const float sc = 1.05f + 0.07f * ph;
    const float s1x = tx + sc * (0.30f - 0.5f) * d, s2x = tx + sc * (0.72f - 0.5f) * d;
    fr.s1y = ty + sc * (0.24f - 0.5f) * d;
    fr.s2y = ty + sc * (0.80f - 0.5f) * d;
    fr.s1x = (int32_t)lrintf(s1x * 65536.0f);
    fr.s2x = (int32_t)lrintf(s2x * 65536.0f);
    const float rad1 = 0.34f * d * sc * 4.0f, rad2 = 0.48f * d * sc * 4.0f;  /* Q2 */
    fr.s1r2 = (int32_t)(rad1 * rad1);
    fr.s2r2 = (int32_t)(rad2 * rad2);
    fr.s1inv = (int32_t)((float)(SHEEN_N << 20) / (rad1 * rad1));
    fr.s2inv = (int32_t)((float)(SHEEN_N << 20) / (rad2 * rad2));

    /* Rows, and the span of every row offset; rows mirror about the centre. */
    const int32_t y_lo = clamp_i((int32_t)ceilf(cy - 0.5f - ext_draw), 0, h - 1);
    const int32_t y_hi = clamp_i((int32_t)floorf(cy - 0.5f + ext_draw), 0, h - 1);
    const float frac = (h & 1) ? 0.0f : 0.5f;
    const int imax = clamp_i((int32_t)ext_draw + 1, 0, r->span_cap - 1);
    /* The ring's LUT is nonzero from half - 1.5 element px; a pixel of margin. */
    const float ring_in = (half - 2.5f) * rad / half;
    for (int i = 0; i <= imax; i++) {
        span_t *s = &r->span[i];
        float dy = (float)i + frac;
        s->xe0 = 1;
        s->xe1 = 0;
        s->xd0 = 1;
        s->xd1 = 0;
        s->xm0 = 1;
        s->xm1 = 0;
        if (dy > ext_draw) {
            continue;
        }
        float hw = sqrtf(ext_draw * ext_draw - dy * dy);
        s->xe0 = (int16_t)clamp_i((int32_t)ceilf(cx - 0.5f - hw), 0, w - 1);
        s->xe1 = (int16_t)clamp_i((int32_t)floorf(cx - 0.5f + hw), 0, w - 1);
        if (dy <= rad) {
            float hd = sqrtf(rad * rad - dy * dy);
            s->xd0 = (int16_t)clamp_i((int32_t)ceilf(cx - 0.5f - hd), 0, w - 1);
            s->xd1 = (int16_t)clamp_i((int32_t)floorf(cx - 0.5f + hd), 0, w - 1);
        }
        if (dy < ring_in) {
            float hm = sqrtf(ring_in * ring_in - dy * dy);
            s->xm0 = (int16_t)clamp_i((int32_t)ceilf(cx - 0.5f - hm), s->xd0, s->xd1 + 1);
            s->xm1 = (int16_t)clamp_i((int32_t)floorf(cx - 0.5f + hm), s->xd0 - 1, s->xd1);
        }
    }

    const int band_first = y_lo / OBK_RASTER_BAND_ROWS;
    const int band_count = y_hi / OBK_RASTER_BAND_ROWS - band_first + 1;
    for (int b = 0; b < band_count; b++) {
        r->band_x0[b] = INT16_MAX;
        r->band_x1[b] = -1;
    }

    uint32_t count = 0;
    for (int32_t y = y_lo; y <= y_hi; y++) {
        const float dy = (float)y + 0.5f - cy;
        int i = (int)fabsf(dy);
        if (i > imax) {
            continue;
        }
        const span_t *s = &r->span[i];
        if (s->xe0 > s->xe1) {
            continue;
        }
        uint16_t *row = &px[(size_t)y * (size_t)stride_px];
        const int32_t dy2 = (2 * y + 1 - h) * (2 * y + 1 - h);
        if (s->xd0 <= s->xd1) {
            bloom_run(r, row, s->xe0, s->xd0 - 1, dy2, w, r4, binv, qcap);
            disc_row(r, &fr, row, s->xd0, s->xd1, s->xm0, s->xm1, dy, cx, f);
            bloom_run(r, row, s->xd1 + 1, s->xe1, dy2, w, r4, binv, qcap);
        } else {
            bloom_run(r, row, s->xe0, s->xe1, dy2, w, r4, binv, qcap);
        }
        count += (uint32_t)(s->xe1 - s->xe0 + 1);
        int b = y / OBK_RASTER_BAND_ROWS - band_first;
        if (s->xe0 < r->band_x0[b]) {
            r->band_x0[b] = s->xe0;
        }
        if (s->xe1 > r->band_x1[b]) {
            r->band_x1[b] = s->xe1;
        }
    }

    uint32_t bands = 0;
    for (int b = 0; b < band_count; b++) {
        if (r->band_x0[b] <= r->band_x1[b]) {
            bands++;
        }
    }
    r->prev_ext = ext;
    r->y_lo = y_lo;
    r->y_hi = y_hi;
    r->band_first = band_first;
    r->band_count = band_count;
    r->px = count;
    r->bands = bands;
}

void obk_raster_draw(lv_obj_t *canvas, const obk_field_t *f,
                     const obk_ai_preset_t *p, float sheen_phase, float amp)
{
    raster_t *r = s_r;
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (r == NULL || buf == NULL || buf->data == NULL) {
        return;
    }
    /* stride is in BYTES; the raster indexes in pixels. */
    const int32_t stride_px = (int32_t)(buf->header.stride / sizeof(uint16_t));
    obk_raster_compose((uint16_t *)buf->data, stride_px, (int32_t)buf->header.w,
                       (int32_t)buf->header.h, f, p, sheen_phase, amp);

    /* The canvas sits at 0,0 and covers the panel, so canvas and widget
     * coordinates coincide (as in orb_raster.c). */
    for (int b = 0; b < r->band_count; b++) {
        if (r->band_x0[b] > r->band_x1[b]) {
            continue;
        }
        int32_t band_y = (int32_t)(r->band_first + b) * OBK_RASTER_BAND_ROWS;
        lv_area_t area = {
            .x1 = r->band_x0[b],
            .y1 = band_y > r->y_lo ? band_y : r->y_lo,
            .x2 = r->band_x1[b],
            .y2 = band_y + OBK_RASTER_BAND_ROWS - 1 < r->y_hi
                      ? band_y + OBK_RASTER_BAND_ROWS - 1 : r->y_hi,
        };
        lv_obj_invalidate_area(canvas, &area);
    }
}

void obk_raster_clear(lv_obj_t *canvas)
{
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (buf != NULL && buf->data != NULL) {
        memset(buf->data, 0, buf->data_size);
    }
    if (s_r != NULL) {
        s_r->prev_ext = 0.0f;
        s_r->band_count = 0;
        s_r->px = 0;
        s_r->bands = 0;
    }
    lv_obj_invalidate(canvas);
}

void obk_raster_last_stats(uint32_t *px, uint32_t *bands)
{
    if (px != NULL) {
        *px = s_r != NULL ? s_r->px : 0;
    }
    if (bands != NULL) {
        *bands = s_r != NULL ? s_r->bands : 0;
    }
}
