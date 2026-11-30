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
 *   mesh     the low-res field (obk_field_render), already through
 *            contrast(C) and saturate(1.4) in CSS order and clamped there,
 *            bilinear-upsampled.
 *   dots     ::after -- its backdrop-filter contrast(2C) turns the mesh m into
 *            F = clamp((m - .5) 2C + .5), and its black dot pattern is
 *            overlay-blended onto F: a gap shows F, a dot overlay(F, 0). Faded
 *            by the radial mask from 0.35 R to 1.06 R. (The backdrop-filter's
 *            blur(2 blur) is not modelled.)
 *   sheen    .agent-orb-sheen -- two white radial spots, screen-blended, on a
 *            layer that drifts and grows with the sheen phase.
 *   rim      .agent-orb-rim -- three inset box-shadows: a 1 px white ring, a
 *            lit top and a shaded bottom.
 *   wrapper  the per-state filter saturate(S) hue-rotate(H) over all of the
 *            above, with OPENBOT_ORB_TINT_PERPIXEL (see shade); with
 *            OPENBOT_ORB_TINT_LOWRES obk_field_render applies it to the field.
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
 * nothing else -- and only where they are on the GLASS. The panel's active area
 * is the inscribed circle (radius min(w, h) / 2), so a pixel whose centre lies
 * outside it is never composed or written (a band's invalidated box can take
 * in off-glass corners; see obk_raster_draw): at full scale the disc
 * IS the glass and no bloom pixel is drawn at all. The previous frame's extent
 * is remembered, and a frame covers max(this, previous) so a shrinking disc
 * never leaves a ring behind. Rows outside that are not read or written, and
 * LVGL is handed one area per 16-row band, each no wider than what that band
 * actually changed.
 *
 * The field is scaled to row-buffer units once per frame and each row only
 * interpolates the columns its span reads. Inside the disc, disc_row() walks
 * whole field cells and splits each into two short loops; see there. When the radius, glow and
 * palette are all unchanged since the last frame, the bloom's pixels are
 * checked rather than rewritten (bloom_fix): only those that differ -- because
 * something else painted the shared canvas -- are written and invalidated.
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
    float contrast;      /* C, obk_orb_contrast(D); the dots use 2C */
    float rim;           /* max(0.06 D, 1.5), element px */
    float reach;         /* bloom box past the disc: 0.12 D, screen px */

    uint8_t *mask;       /* dot knock-out, 255 - coverage, mask_w^2: 0 = on a dot */
    uint16_t *mask_a;    /* radial mask alpha, Q8 */
    int mask_a_len;
    uint8_t *ring, *top, *bot; /* rim alphas, Q8, by squared radius */
    int rim_len;
    uint8_t *sheen1, *sheen2;  /* spot alphas by d^2 / radius^2 */
    int16_t *ov;         /* per level m: overlay(F, 0), then the full-gap delta */
    uint16_t *bloom;     /* blurred bloom alpha, Q12, by distance past the disc */
    uint16_t *bloom565;  /* this frame's bloom colour per entry, RGB565 */
    int bloom_len;
    span_t *span;        /* per row offset from the centre, rebuilt per frame */
    int span_cap;
    int16_t *rowbuf;     /* one upsampled-in-y field row, levels 0..255 */
    float *cf;           /* this frame's field, n x n x 3, in row-buffer units */
    int16_t *band_x0, *band_x1;
    int band_cap;

    /* What the last compose did. y_lo .. y_hi are the rows it changed. */
    float prev_ext;
    int y_lo, y_hi, band_first, band_count;
    uint32_t px, bands;

    /* What the bloom on the canvas was last drawn with (bloom_ok = it was). */
    int bloom_ok;
    float prev_rad;
    int32_t prev_g256;
    uint32_t prev_rgb;
    const uint16_t *prev_buf;
    int32_t prev_stride, prev_w, prev_h;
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
 * 3 x 3 neighbourhood is summed. Stored as the knock-out, 255 - coverage,
 * which is what compose wants (see dots_light).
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
            m[(size_t)y * (size_t)w + (size_t)x] =
                (uint8_t)(255 - (int)(fminf(cov, 1.0f) * 255.0f + 0.5f));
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
    const size_t o_cf = align8(o_row + (size_t)lowres * 3 * sizeof(int16_t));
    const size_t o_bx0 = align8(o_cf + (size_t)lowres * (size_t)lowres * 3 * sizeof(float));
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
    r->contrast = obk_orb_contrast(diameter);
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
    r->cf = (float *)(pool + o_cf);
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
     * The dot overlay as a per-channel LUT. ::after's backdrop-filter
     * contrast(2C) filters its backdrop, the (already contrasted) mesh m, in
     * place: F = clamp((m - .5) 2C + .5), a function of m alone. The dots are
     * the overlay SOURCE drawn onto F -- black on a dot, nothing between -- so
     * a gap shows F and a dot overlay(F, 0) = max(2F - 1, 0). With the
     * knock-out k = 1 - coverage the dotted value is
     *   v = overlay(F, 0) + k (F - overlay(F, 0)).
     */
    for (int m = 0; m < 256; m++) {
        float b = (float)m / 255.0f;
        float v1 = clamp_f((b - 0.5f) * 2.0f * r->contrast + 0.5f, 0.0f, 1.0f);
        float v0 = v1 <= 0.5f ? 0.0f : 2.0f * v1 - 1.0f;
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

/* Out of line, with the arguments left whole: the per-pixel loops (see
 * mesh_mask) and the per-run helpers each get a register window of their own
 * instead of sharing compose's, and a call passes a handful of pointers. */
#if defined(__GNUC__) && !defined(__clang__)
#define OUT_OF_LINE __attribute__((noipa))
#else
#define OUT_OF_LINE __attribute__((noinline))
#endif

#if OBK_TINT_PERPIXEL
/* The wrapper filter saturate(S) hue-rotate(H) for one frame (see shade). */
typedef struct {
    int32_t mode;    /* 0 identity, 1 saturate only, 2 hue-rotate only, 3 both */
    int32_t s10;     /* S, Q10 */
    int32_t m[9];    /* hue-rotate(H), Q12, row-major */
} wrap_t;
#endif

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
#if OBK_TINT_PERPIXEL
    wrap_t wrap;
#endif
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
static OUT_OF_LINE light_t light_at(const raster_t *r, const frame_t *fr,
                                    const row_terms_t *rt, int32_t exq)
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

/* Longest light segment, in pixels. A segment is normally one whole field
 * cell (~8 px at D = 466); a longer cell is split. */
#define LIGHT_MAX 10

/* Bytes per pixel in a run's scratch: the mesh m for each of r, g, b, then
 * the dot knock-out (see mesh_mask). */
#define MV_STRIDE 4

/* A level 128 below the mesh's: v - 128 clamped to -128..127 is one CLAMPS on
 * the esp32s3, against a MIN and a MAX that each hold a constant register. */
#define MESH_BIAS (128 << 8)

static inline int32_t clamp_s8(int32_t v)
{
#if defined(__XTENSA__) && defined(__GNUC__)
    int32_t o;
    __asm__("clamps %0, %1, 7" : "=r"(o) : "r"(v));
    return o;
#else
    return v < -128 ? -128 : (v > 127 ? 127 : v);
#endif
}

/* One run: everything its pixel loops read, kept in memory so that a call
 * passes one pointer and the row walk rewrites only what changed. */
typedef struct {
    int32_t r, g, b;         /* the mesh at the run's first pixel, 1/256 level */
    int32_t dr, dg, db;      /* and its step per pixel */
    int32_t mx, dex;         /* mask x there (Q16) and its step */
    const uint8_t *mrow;     /* this row of the knock-out mask */
    const int16_t *ov;       /* the overlay LUT */
    light_t l, st;           /* the light there, and its step */
#if OBK_TINT_PERPIXEL
    const wrap_t *wp;        /* the frame's wrapper filter */
#endif
} run_t;

/*
 * THE PIXEL LOOPS. One loop doing everything for a pixel holds ~16 live values
 * -- three mesh channels and their steps, the mask walk, the overlay LUT, the
 * light and its steps, the pointers -- against the 14 registers an Xtensa
 * window gives it, and spilled ~19 loads and stores per pixel. So a run is two
 * loops, each out of line and reading its inputs from the run_t only when it
 * starts: mesh_mask walks the mesh and the mask (11 live values) into a
 * scratch of 4 bytes a pixel, and dots_light dots, lights and packs it (7, with
 * the light's a and b in one register). At esp32s3 gcc 14 -O2 that is 23 + 50
 * instructions a pixel with one spill, against 90 with 20 for the single loop.
 *
 * They are also compiled without the pre-allocation instruction scheduler
 * where GCC allows it: that pass hoists all three channels' loads to the top of
 * the loop and alone puts 5 spills back into dots_light.
 */
#if defined(__GNUC__) && !defined(__clang__)
#define PIXEL_LOOP __attribute__((noipa, optimize("no-schedule-insns")))
#else
#define PIXEL_LOOP OUT_OF_LINE
#endif

/* The mesh m per channel and the dot knock-out under each of k pixels of one
 * field cell (no mask wrap inside them), into the scratch p. m is the field
 * level, already contrasted and clamped by obk_field_render and stepped
 * linearly across the cell; the clamp here only absorbs the steps' rounding
 * undershoot at 0 and 255. */
static PIXEL_LOOP void mesh_mask(uint8_t *p, int32_t k, const run_t *rc)
{
    const uint8_t *mrow = rc->mrow;
    const int32_t dex = rc->dex;
    const int32_t dr = rc->dr, dg = rc->dg, db = rc->db;
    int32_t ur = rc->r - MESH_BIAS, ug = rc->g - MESH_BIAS, ub = rc->b - MESH_BIAS;
    int32_t mx = rc->mx;
    for (int32_t j = 0; j < k; j++) {
        /* m - 128 is in -128..127 and its low byte is m's. */
        p[0] = (uint8_t)(clamp_s8(ur >> 8) - 128);
        p[1] = (uint8_t)(clamp_s8(ug >> 8) - 128);
        p[2] = (uint8_t)(clamp_s8(ub >> 8) - 128);
        p[3] = mrow[mx >> 16];
        mx += dex;
        ur += dr;
        ug += dg;
        ub += db;
        p += MV_STRIDE;
    }
}

/*
 * Then, for the same k pixels, per channel the dotted overlay
 *   v = overlay(F, 0) + keep * (F - overlay(F, 0)),  F = clamp((m - .5) 2C + .5)
 * read from the ov LUT (see there) -- keep is 1 between dots and 0 on one --
 * and the lit value
 *   out = (m * a + v * b + t) >> 15,
 * where a and b split the light's multiplier by the mask alpha and t is its
 * additive white (see light_at), stepped by st; packed to RGB565.
 *
 * a and b (Q15, 0..32768) ride in one register as 16-bit lanes, and so do
 * their steps: every stepped value lies between a segment's two endpoints, so
 * a lane never leaves 0..65535 and the packed sum decodes exactly. That frees
 * registers this loop would otherwise spill, and the low lane feeds a 16-bit
 * multiply (MUL16U) as it stands.
 */
static PIXEL_LOOP void dots_light(uint16_t *o, const uint8_t *p, int32_t k, const run_t *rc)
{
    const int16_t *ov = rc->ov;
    uint32_t ab = (uint32_t)rc->l.a + ((uint32_t)rc->l.b << 16);
    const uint32_t sab = (uint32_t)rc->st.a + ((uint32_t)rc->st.b << 16);
    int32_t t = rc->l.t;
    const int32_t stt = rc->st.t;
    for (int32_t j = 0; j < k; j++) {
        /* 256 between dots, 0 on one: with the knock-out kn = 255 - coverage,
         * 256 - coverage - (coverage >> 7) is kn + (kn >> 7). */
        const int32_t kn = p[3];
        const int32_t keep = kn + (kn >> 7);
        const uint16_t a = (uint16_t)ab;
        const int32_t b = (int32_t)(ab >> 16);
        const uint16_t mr = p[0], mg = p[1], mb = p[2];
        const int32_t vr = ov[2 * mr] + ((ov[2 * mr + 1] * keep) >> 8);
        const int32_t cr = (int32_t)((uint32_t)mr * a) + vr * b + t;
        const int32_t vg = ov[2 * mg] + ((ov[2 * mg + 1] * keep) >> 8);
        const int32_t cg = (int32_t)((uint32_t)mg * a) + vg * b + t;
        const int32_t vb = ov[2 * mb] + ((ov[2 * mb + 1] * keep) >> 8);
        const int32_t cb = (int32_t)((uint32_t)mb * a) + vb * b + t;
        o[j] = (uint16_t)(((cr >> 18) << 11) | ((cg >> 17) << 5) | (cb >> 18));
        ab += sab;
        t += stt;
        p += MV_STRIDE;
    }
}

#if OBK_TINT_PERPIXEL
/*
 * THE WRAPPER, PER PIXEL. On the web saturate(S) hue-rotate(H) wraps the
 * whole orb, so it acts after the dots, sheen and rim. dots_rgb is dots_light
 * with the lit value kept as 8-bit RGB, in place in the scratch; one of the
 * loops below then filters, clamps and packs it. In every steady preset one of
 * S and H is the identity, so the clamp between them is a no-op and one pass
 * is exact; both run (sat_bytes, then mat565) only while two presets blend.
 */
static PIXEL_LOOP void dots_rgb(uint8_t *p, int32_t k, const run_t *rc)
{
    const int16_t *ov = rc->ov;
    uint32_t ab = (uint32_t)rc->l.a + ((uint32_t)rc->l.b << 16);
    const uint32_t sab = (uint32_t)rc->st.a + ((uint32_t)rc->st.b << 16);
    int32_t t = rc->l.t;
    const int32_t stt = rc->st.t;
    for (int32_t j = 0; j < k; j++) {
        const int32_t kn = p[3];
        const int32_t keep = kn + (kn >> 7);
        const uint16_t a = (uint16_t)ab;
        const int32_t b = (int32_t)(ab >> 16);
        const uint16_t mr = p[0], mg = p[1], mb = p[2];
        const int32_t vr = ov[2 * mr] + ((ov[2 * mr + 1] * keep) >> 8);
        const int32_t cr = (int32_t)((uint32_t)mr * a) + vr * b + t;
        const int32_t vg = ov[2 * mg] + ((ov[2 * mg + 1] * keep) >> 8);
        const int32_t cg = (int32_t)((uint32_t)mg * a) + vg * b + t;
        const int32_t vb = ov[2 * mb] + ((ov[2 * mb + 1] * keep) >> 8);
        const int32_t cb = (int32_t)((uint32_t)mb * a) + vb * b + t;
        p[0] = (uint8_t)(cr >> 15);
        p[1] = (uint8_t)(cg >> 15);
        p[2] = (uint8_t)(cb >> 15);
        ab += sab;
        t += stt;
        p += MV_STRIDE;
    }
}

/* CSS saturate(s) = L + s (v - L) per channel, L the luma (0.213, 0.715,
 * 0.072, Q10), then clamped: in place on the scratch's r, g, b. */
static PIXEL_LOOP void sat_bytes(uint8_t *p, int32_t k, int32_t s10)
{
    for (int32_t j = 0; j < k; j++) {
        const int32_t r = p[0], g = p[1], b = p[2];
        const int32_t l = (218 * r + 732 * g + 74 * b) >> 10;
        p[0] = (uint8_t)(clamp_s8(l - 128 + (((r - l) * s10) >> 10)) - 128);
        p[1] = (uint8_t)(clamp_s8(l - 128 + (((g - l) * s10) >> 10)) - 128);
        p[2] = (uint8_t)(clamp_s8(l - 128 + (((b - l) * s10) >> 10)) - 128);
        p += MV_STRIDE;
    }
}

/* The same saturate -> clamp, packed to RGB565. */
static PIXEL_LOOP void sat565(uint16_t *o, const uint8_t *p, int32_t k, int32_t s10)
{
    for (int32_t j = 0; j < k; j++) {
        const int32_t r = p[0], g = p[1], b = p[2];
        const int32_t l = (218 * r + 732 * g + 74 * b) >> 10;
        const int32_t R = clamp_s8(l - 128 + (((r - l) * s10) >> 10)) + 128;
        const int32_t G = clamp_s8(l - 128 + (((g - l) * s10) >> 10)) + 128;
        const int32_t B = clamp_s8(l - 128 + (((b - l) * s10) >> 10)) + 128;
        o[j] = (uint16_t)(((R >> 3) << 11) | ((G >> 2) << 5) | (B >> 3));
        p += MV_STRIDE;
    }
}

/* A 3 x 3 colour matrix (Q12) -> clamp, packed to RGB565 (hue-rotate). */
static PIXEL_LOOP void mat565(uint16_t *o, const uint8_t *p, int32_t k, const int32_t *m)
{
    for (int32_t j = 0; j < k; j++) {
        const int32_t r = p[0], g = p[1], b = p[2];
        const int32_t R = clamp_s8(((m[0] * r + m[1] * g + m[2] * b) >> 12) - 128) + 128;
        const int32_t G = clamp_s8(((m[3] * r + m[4] * g + m[5] * b) >> 12) - 128) + 128;
        const int32_t B = clamp_s8(((m[6] * r + m[7] * g + m[8] * b) >> 12) - 128) + 128;
        o[j] = (uint16_t)(((R >> 3) << 11) | ((G >> 2) << 5) | (B >> 3));
        p += MV_STRIDE;
    }
}
#endif

/* Dots and light for k pixels of the scratch, then (OPENBOT_ORB_TINT_PERPIXEL,
 * when it is not the identity this frame) the wrapper filter. */
static inline void shade(uint16_t *o, uint8_t *p, int32_t k, const run_t *rc)
{
#if OBK_TINT_PERPIXEL
    const wrap_t *wp = rc->wp;
    if (wp->mode != 0) {
        dots_rgb(p, k, rc);
        if (wp->mode == 1) {
            sat565(o, p, k, wp->s10);
        } else {
            if (wp->mode == 3) {
                sat_bytes(p, k, wp->s10);
            }
            mat565(o, p, k, wp->m);
        }
        return;
    }
#endif
    dots_light(o, p, k, rc);
}

/* A row walk's state between runs. */
typedef struct {
    run_t rc;                    /* what the pixel loops read, at the walk's pixel */
    int32_t exq, fxq, mxq;       /* element x, field x and mask x there, Q16 */
    int32_t cell_left;           /* pixels to the end of the field cell */
    int32_t wrap_left;           /* pixels before the mask x wraps (see steps_until) */
    const int16_t *rb;           /* this row's field, upsampled in y */
    const raster_t *r;
    const frame_t *fr;
    row_terms_t rt;
    uint8_t mv[LIGHT_MAX * MV_STRIDE];   /* the pixel loops' scratch */
} walk_t;

/* Start the field cell at w->fxq. */
static inline void walk_cell(walk_t *w)
{
    const frame_t *fr = w->fr;
    const mesh_t ms = field_cell(w->rb, w->fxq, fr->fmax, fr->dfx, fr->inv_dfx, w->r->n);
    w->rc.r = ms.r;
    w->rc.g = ms.g;
    w->rc.b = ms.b;
    w->rc.dr = ms.dr;
    w->rc.dg = ms.dg;
    w->rc.db = ms.db;
    w->cell_left = ms.left;
}

/* Step the walk past k pixels whose light has been handled (exq is the
 * caller's): field, mask and mesh. */
static inline void walk_step(walk_t *w, int32_t k)
{
    const frame_t *fr = w->fr;
    w->fxq += k * fr->dfx;
    w->mxq += k * fr->dex;
    w->wrap_left -= k;
    if (w->wrap_left <= 0) {
        while (w->mxq >= fr->mwq) {
            w->mxq -= fr->mwq;
        }
        w->wrap_left = steps_until(w->mxq, fr->mwq, fr->inv_dex);
    }
    w->cell_left -= k;
    if (w->cell_left <= 0) {
        walk_cell(w);
    } else {
        w->rc.r += k * w->rc.dr;
        w->rc.g += k * w->rc.dg;
        w->rc.b += k * w->rc.db;
    }
}

/* The longest run from x that stays inside x..x_end, the field cell and the
 * mask period. */
static inline int32_t walk_run(const walk_t *w, int32_t x, int32_t x_end)
{
    int32_t run = x_end - x + 1;
    if (w->cell_left < run) {
        run = w->cell_left;
    }
    if (w->wrap_left < run) {
        run = w->wrap_left;
    }
    return run < LIGHT_MAX ? run : LIGHT_MAX;
}

/* The interior, x..x_end: the light at each run's two ends, stepped between. */
static OUT_OF_LINE void walk_inner(walk_t *w, uint16_t *out, int32_t x, int32_t x_end)
{
    const raster_t *r = w->r;
    const frame_t *fr = w->fr;
    light_t l = light_at(r, fr, &w->rt, w->exq);
    while (x <= x_end) {
        const int32_t run = walk_run(w, x, x_end);
        const int32_t exq_end = w->exq + run * fr->dex;
        const light_t nx = light_at(r, fr, &w->rt, exq_end);
        w->rc.l = l;
        /* Truncating division, so the stepped value never passes `nx`. */
        w->rc.st.a = (nx.a - l.a) / run;
        w->rc.st.b = (nx.b - l.b) / run;
        w->rc.st.t = (nx.t - l.t) / run;
        w->rc.mx = w->mxq;
        mesh_mask(w->mv, run, &w->rc);
        shade(&out[x], w->mv, run, &w->rc);
        l = nx;
        w->exq = exq_end;
        x += run;
        walk_step(w, run);
    }
}

/* The rim's ring zone, x..x_end: the light at every pixel. */
static OUT_OF_LINE void walk_ring(walk_t *w, uint16_t *out, int32_t x, int32_t x_end)
{
    const raster_t *r = w->r;
    const frame_t *fr = w->fr;
    w->rc.st.a = w->rc.st.b = w->rc.st.t = 0;
    while (x <= x_end) {
        const int32_t run = walk_run(w, x, x_end);
        w->rc.mx = w->mxq;
        mesh_mask(w->mv, run, &w->rc);
        for (int32_t j = 0; j < run; j++) {
            w->rc.l = light_at(r, fr, &w->rt, w->exq);
            shade(&out[x + j], &w->mv[j * MV_STRIDE], 1, &w->rc);
            w->exq += fr->dex;
        }
        x += run;
        walk_step(w, run);
    }
}

/*
 * One row of the disc, columns x0..x1.
 *
 * WHY NOT EVERYTHING PER PIXEL. Done naively, per pixel, this is ~250 Xtensa
 * instructions, which over ~170 k pixels is several times the frame. Two
 * things in it are smooth and can be stepped instead of evaluated:
 *   - the mesh is a bilinear upsample, so within one field cell (~8 px) it is
 *     exactly linear in x: one add per channel, re-derived at each cell edge;
 *   - the light (mask alpha, sheen, the rim's two shadows) varies over tens of
 *     pixels, so it is evaluated at each cell edge and stepped between.
 * The one sharp light term is the rim's 1 px ring, so columns outside
 * xm0..xm1 -- where the ring lives -- evaluate light at every pixel.
 *
 * Against evaluating everything per pixel, the result differs by at most one
 * RGB565 step, on ~5-8% of pixels (and so did the 8-px segments before it).
 *
 * The row is walked in RUNS of one field cell each, cut where the interior
 * starts and ends, at LIGHT_MAX and (on the tiled mask) where the mask period
 * ends -- so a light segment and a mesh cell end together, and a run averages
 * ~8 px at D = 466: ring zone, interior, ring zone.
 */
static OUT_OF_LINE void disc_row(const raster_t *r, const frame_t *fr, uint16_t *out,
                                 int32_t x0, int32_t x1, int32_t xm0, int32_t xm1, float dy,
                                 float cx)
{
    const int n = r->n;
    const float half = r->half;
    const float ey = dy * fr->inv_k;       /* element y, relative to centre */
    const float ey_abs = ey + half;
    const float ex0 = ((float)x0 + 0.5f - cx) * fr->inv_k;   /* element x, rel. */

    walk_t w;
    w.r = r;
    w.fr = fr;
    w.fxq = (int32_t)lrintf(((ex0 + half) * fr->nd - 0.5f) * 65536.0f);

    /*
     * The field, interpolated in y for this row -- only over the
     * columns the row reads. field_cell reads column i and i + 1 at a cell's
     * start i, or the edge column off the field; fxq only grows along the row,
     * and the walk's last step starts one more cell at x1 + 1 (never drawn,
     * but read), so the columns run to there.
     *
     * In float, deliberately: on the esp32s3 FPU this is 9 instructions an
     * entry against 16 for an int16 fixed-point lerp, and it does not round
     * twice (an int16 lerp differs on ~1.3% of entries, which the dots' 2C
     * contrast can make a 2-step pixel).
     */
    float fy = clamp_f(ey_abs * fr->nd - 0.5f, 0.0f, (float)(n - 1));
    int j0 = (int)fy;
    if (j0 > n - 2) {
        j0 = n - 2;
    }
    const float wy = fy - (float)j0;
    const int32_t fx_first = w.fxq;
    const int32_t fx_last = fx_first + (x1 - x0 + 1) * fr->dfx;
    const int32_t c_lo = fx_first < 0 ? 0 : ((fx_first >> 16) < n - 1 ? (fx_first >> 16) : n - 1);
    const int32_t c_hi = fx_last < 0 ? 0 : ((fx_last >> 16) + 1 < n - 1 ? (fx_last >> 16) + 1 : n - 1);
    {
        const float *c0 = &r->cf[(size_t)j0 * (size_t)n * 3];
        const float *c1 = c0 + (size_t)n * 3;
        int16_t *rbw = r->rowbuf;
        for (int32_t i = c_lo * 3; i < c_hi * 3 + 3; i++) {
            rbw[i] = (int16_t)(c0[i] + (c1[i] - c0[i]) * wy);
        }
    }
    w.rb = r->rowbuf;

    const float mw = (float)r->mask_w;
    int my = (int)pos_mod(floorf(ey_abs), mw);
    if (my > r->mask_w - 1) {
        my = r->mask_w - 1;
    }

    const int32_t ey4 = (int32_t)lrintf(ey * 16.0f);
    const int32_t et4 = (int32_t)lrintf((ey - fr->top_y) * 16.0f);
    const int32_t eb4 = (int32_t)lrintf((ey - fr->bot_y) * 16.0f);
    const int32_t d1y = (int32_t)lrintf((ey - fr->s1y) * 4.0f);
    const int32_t d2y = (int32_t)lrintf((ey - fr->s2y) * 4.0f);
    w.rt.ey2 = ey4 * ey4;
    w.rt.et2 = et4 * et4;
    w.rt.eb2 = eb4 * eb4;
    w.rt.d1y2 = d1y * d1y;
    w.rt.d2y2 = d2y * d2y;

    w.mxq = (int32_t)lrintf(pos_mod(ex0 + half, mw) * 65536.0f);
    if (w.mxq >= fr->mwq) {
        w.mxq -= fr->mwq;
    }
    w.wrap_left = steps_until(w.mxq, fr->mwq, fr->inv_dex);
    w.exq = (int32_t)lrintf(ex0 * 65536.0f);
    w.rc.dex = fr->dex;
    w.rc.mrow = &r->mask[(size_t)my * (size_t)r->mask_w];
    w.rc.ov = r->ov;
#if OBK_TINT_PERPIXEL
    w.rc.wp = &fr->wrap;
#endif
    walk_cell(&w);

    /* xm0..xm1 lies inside x0..x1 (compose clamps it there), or is empty. */
    if (xm0 > xm1) {
        walk_ring(&w, out, x0, x1);
        return;
    }
    walk_ring(&w, out, x0, xm0 - 1);
    walk_inner(&w, out, xm0, xm1);
    walk_ring(&w, out, xm1 + 1, x1);
}

/* The bloom LUT index of a pixel; see compose for the axis. */
static inline int32_t bloom_index(int32_t x, int32_t dy2, int32_t w, int32_t r4, int32_t binv,
                                  int32_t qcap, int32_t last)
{
    const int32_t dx2 = 2 * x + 1 - w;
    const int32_t q = dx2 * dx2 + dy2 - r4;
    /* Past qcap the entry is the last (zero) one; capping first keeps the
     * multiply inside 32 bits. */
    return q <= 0 ? 0 : (q >= qcap ? last : (q * binv) >> 16);
}

/* Bloom (or black, past its reach) for columns x0..x1 of one row. */
static void bloom_run(const raster_t *r, uint16_t *out, int32_t x0, int32_t x1, int32_t dy2,
                      int32_t w, int32_t r4, int32_t binv, int32_t qcap)
{
    const int32_t last = r->bloom_len - 1;
    for (int32_t x = x0; x <= x1; x++) {
        out[x] = r->bloom565[bloom_index(x, dy2, w, r4, binv, qcap, last)];
    }
}

/*
 * The same bloom, onto pixels that should already hold it: write only those
 * that do not, widening *lo..*hi to cover them. Returns how many it wrote.
 *
 * The canvas is shared -- the panel, the echo and clock screens hand it back
 * black, the arc overlays wipe their boxes and blend anti-aliased dots onto
 * it -- and all of them rely on the orb repainting its extent each frame. A
 * pixel that still holds this frame's value is already on the glass (whoever
 * last wrote it invalidated it), so it needs neither a write nor an
 * invalidation; every other one gets both, which is exactly what a full
 * repaint would have shown.
 */
static uint32_t bloom_fix(const raster_t *r, uint16_t *out, int32_t x0, int32_t x1, int32_t dy2,
                          int32_t w, int32_t r4, int32_t binv, int32_t qcap,
                          int32_t *lo, int32_t *hi)
{
    const int32_t last = r->bloom_len - 1;
    uint32_t fixed = 0;
    for (int32_t x = x0; x <= x1; x++) {
        const uint16_t c = r->bloom565[bloom_index(x, dy2, w, r4, binv, qcap, last)];
        if (out[x] != c) {
            out[x] = c;
            fixed++;
            if (x < *lo) {
                *lo = x;
            }
            if (x > *hi) {
                *hi = x;
            }
        }
    }
    return fixed;
}

void obk_raster_compose(uint16_t *px, int32_t stride_px, int32_t w, int32_t h,
                        const obk_field_t *f, const obk_ai_preset_t *p,
                        float sheen_phase, float amp)
{
    raster_t *r = s_r;
    if (r == NULL) {
        return;
    }
    r->px = 0;
    r->bands = 0;
    r->band_count = 0;
    if (px == NULL || f == NULL || p == NULL || w <= 0 || h <= 0 || f->n != r->n ||
        f->rgb == NULL) {
        return;
    }

    const float d = (float)r->d;
    const float half = r->half;
    const float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    /* The glass: the panel's inscribed circle. */
    const float glass = 0.5f * (float)(w < h ? w : h);
    float rad = fminf(half * (p->scale + amp * p->reactivity * 0.12f), (float)w * 0.5f);
    if (rad < 1.0f) {
        rad = 1.0f;
    }
    const float ext = rad + r->reach + 2.0f;
    const float ext_draw = fminf(fmaxf(ext, r->prev_ext), (float)(r->span_cap - 1));

    /* This frame's bloom colour per LUT entry: c2 * glow * 0.7 * B. */
    const int32_t g256 = clamp_i((int32_t)lrintf(p->glow * 0.7f * 256.0f), 0, 256);
    const uint32_t rgb = s_bloom_rgb;
    /* The bloom already on the canvas is this frame's, unless something else
     * painted over it -- which bloom_fix repairs. */
    const int bloom_same = r->bloom_ok && rad == r->prev_rad && g256 == r->prev_g256 &&
                           rgb == r->prev_rgb && px == r->prev_buf &&
                           stride_px == r->prev_stride && w == r->prev_w && h == r->prev_h;
    if (!bloom_same) {
        const int32_t br = (int32_t)((rgb >> 16) & 0xFF);
        const int32_t bg = (int32_t)((rgb >> 8) & 0xFF);
        const int32_t bb = (int32_t)(rgb & 0xFF);
        for (int i = 0; i < r->bloom_len; i++) {
            int32_t k = (int32_t)r->bloom[i] * g256;   /* Q20 alpha */
            int32_t cr = (br * k) >> 20, cg = (bg * k) >> 20, cb = (bb * k) >> 20;
            r->bloom565[i] = (uint16_t)(((cr >> 3) << 11) | ((cg >> 2) << 5) | (cb >> 3));
        }
    }

    /* The field, already contrasted and clamped to 0..1 (obk_field_render),
     * in levels 0..255, rounded once here so disc_row's lerp truncates. */
    {
        const int nv = r->n * r->n * 3;
        for (int i = 0; i < nv; i++) {
            r->cf[i] = f->rgb[i] * 255.0f + 0.5f;
        }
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
#if OBK_TINT_PERPIXEL
    /* The wrapper filter, skipped outright when it is the identity. */
    {
        const int has_s = fabsf(p->sat - 1.0f) > 1e-4f;
        const int has_h = fabsf(p->hue_deg) > 1e-3f;
        fr.wrap.mode = (has_s ? 1 : 0) + (has_h ? 2 : 0);
        fr.wrap.s10 = (int32_t)lrintf(p->sat * 1024.0f);
        const float th = p->hue_deg * 3.14159265f / 180.0f;
        const float c = cosf(th), sn = sinf(th);
        const float hm[9] = {
            0.213f + 0.787f * c - 0.213f * sn, 0.715f - 0.715f * c - 0.715f * sn, 0.072f - 0.072f * c + 0.928f * sn,
            0.213f - 0.213f * c + 0.143f * sn, 0.715f + 0.285f * c + 0.140f * sn, 0.072f - 0.072f * c - 0.283f * sn,
            0.213f - 0.213f * c - 0.787f * sn, 0.715f - 0.715f * c + 0.715f * sn, 0.072f + 0.928f * c + 0.072f * sn,
        };
        for (int i = 0; i < 9; i++) {
            fr.wrap.m[i] = (int32_t)lrintf(hm[i] * 4096.0f);
        }
    }
#endif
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

    /* Rows, and the span of every row offset; rows mirror about the centre.
     * Every span is cut to the glass. */
    const float reach_y = fminf(ext_draw, glass);
    const int32_t y_lo = clamp_i((int32_t)ceilf(cy - 0.5f - reach_y), 0, h - 1);
    const int32_t y_hi = clamp_i((int32_t)floorf(cy - 0.5f + reach_y), 0, h - 1);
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
        if (dy > ext_draw || dy > glass) {
            continue;
        }
        const float hg = sqrtf(glass * glass - dy * dy);
        const int32_t g0 = clamp_i((int32_t)ceilf(cx - 0.5f - hg), 0, w - 1);
        const int32_t g1 = clamp_i((int32_t)floorf(cx - 0.5f + hg), 0, w - 1);
        float hw = sqrtf(ext_draw * ext_draw - dy * dy);
        s->xe0 = (int16_t)clamp_i((int32_t)ceilf(cx - 0.5f - hw), g0, w - 1);
        s->xe1 = (int16_t)clamp_i((int32_t)floorf(cx - 0.5f + hw), 0, g1);
        if (dy <= rad) {
            float hd = sqrtf(rad * rad - dy * dy);
            s->xd0 = (int16_t)clamp_i((int32_t)ceilf(cx - 0.5f - hd), g0, w - 1);
            s->xd1 = (int16_t)clamp_i((int32_t)floorf(cx - 0.5f + hd), 0, g1);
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
    int32_t y_first = -1, y_last = -1;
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
        /* Columns this row changed. */
        int32_t lo = INT32_MAX, hi = -1;
        if (s->xd0 <= s->xd1) {
            disc_row(r, &fr, row, s->xd0, s->xd1, s->xm0, s->xm1, dy, cx);
            lo = s->xd0;
            hi = s->xd1;
            count += (uint32_t)(s->xd1 - s->xd0 + 1);
            if (bloom_same) {
                count += bloom_fix(r, row, s->xe0, s->xd0 - 1, dy2, w, r4, binv, qcap, &lo, &hi);
                count += bloom_fix(r, row, s->xd1 + 1, s->xe1, dy2, w, r4, binv, qcap, &lo, &hi);
            } else {
                bloom_run(r, row, s->xe0, s->xd0 - 1, dy2, w, r4, binv, qcap);
                bloom_run(r, row, s->xd1 + 1, s->xe1, dy2, w, r4, binv, qcap);
                count += (uint32_t)((s->xe1 - s->xe0) - (s->xd1 - s->xd0));
                lo = s->xe0;
                hi = s->xe1;
            }
        } else if (bloom_same) {
            count += bloom_fix(r, row, s->xe0, s->xe1, dy2, w, r4, binv, qcap, &lo, &hi);
        } else {
            bloom_run(r, row, s->xe0, s->xe1, dy2, w, r4, binv, qcap);
            count += (uint32_t)(s->xe1 - s->xe0 + 1);
            lo = s->xe0;
            hi = s->xe1;
        }
        if (lo > hi) {
            continue;
        }
        if (y_first < 0) {
            y_first = y;
        }
        y_last = y;
        int b = y / OBK_RASTER_BAND_ROWS - band_first;
        if (lo < r->band_x0[b]) {
            r->band_x0[b] = (int16_t)lo;
        }
        if (hi > r->band_x1[b]) {
            r->band_x1[b] = (int16_t)hi;
        }
    }

    uint32_t bands = 0;
    for (int b = 0; b < band_count; b++) {
        if (r->band_x0[b] <= r->band_x1[b]) {
            bands++;
        }
    }
    r->prev_ext = ext;
    r->y_lo = y_first;
    r->y_hi = y_last;
    r->band_first = band_first;
    r->band_count = band_count;
    r->px = count;
    r->bands = bands;
    r->bloom_ok = 1;
    r->prev_rad = rad;
    r->prev_g256 = g256;
    r->prev_rgb = rgb;
    r->prev_buf = px;
    r->prev_stride = stride_px;
    r->prev_w = w;
    r->prev_h = h;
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
     * coordinates coincide (as in orb_raster.c). Each band's area is the
     * bounding box of what its rows changed: every pixel written is in it,
     * but where the glass narrows across the band's rows the box also takes in
     * off-glass corners. Those are only redrawn, never changed. */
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
        s_r->bloom_ok = 0;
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

#ifdef OBK_HOST_TEST
const int16_t *obk_raster_test_ov(float *contrast)
{
    if (s_r == NULL) {
        return NULL;
    }
    if (contrast != NULL) {
        *contrast = s_r->contrast;
    }
    return s_r->ov;
}
#endif
