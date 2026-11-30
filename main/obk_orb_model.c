/*
 * The OpenBot orb model. See obk_orb_model.h for the contract.
 *
 * Transcribed from OpenBot's ai-core.tsx (presets) and agent-orb.ts (the seven
 * conic-gradient layers); host/obk_orb_ref.mjs is the ground truth the mesh is
 * diffed against by host/obk_orb.sh.
 */

#include "obk_orb_model.h"

#include <math.h>
#include <stddef.h>

#include "esp_heap_caps.h"

/* ---------------- presets ---------------- */

static const obk_ai_preset_t PRESETS[] = {
    /*             glow  hue_deg  sat   scale  speed  react  breathe */
    [OBK_AI_IDLE]      = { 0.15f,   0.0f, 0.75f, 0.94f, 0.6f, 0.0f,  true  },
    [OBK_AI_LISTENING] = { 0.60f,   0.0f, 1.05f, 1.06f, 1.0f, 1.0f,  false },
    [OBK_AI_THINKING]  = { 0.35f,  18.0f, 1.00f, 1.00f, 2.4f, 0.15f, false },
    [OBK_AI_STREAMING] = { 0.45f, -10.0f, 1.00f, 1.02f, 1.4f, 0.6f,  false },
    [OBK_AI_DONE]      = { 0.70f,   0.0f, 1.00f, 1.10f, 0.8f, 0.0f,  false },
    [OBK_AI_ERROR]     = { 0.25f,   0.0f, 0.30f, 0.96f, 1.0f, 0.0f,  false },
};

#define OBK_STOPPED_GLOW 0.08f

const obk_ai_preset_t *obk_ai_preset(obk_ai_state_t s)
{
    if ((unsigned)s >= sizeof PRESETS / sizeof PRESETS[0]) {
        s = OBK_AI_IDLE;
    }
    return &PRESETS[s];
}

obk_ai_state_t obk_state_for(ui_behaviour_t b, bool stopped, bool frozen)
{
    if (frozen) {
        return OBK_AI_ERROR;
    }
    if (stopped) {
        return OBK_AI_IDLE;
    }
    switch (b) {
    case UI_BEHAVIOUR_LISTENING:
        return OBK_AI_LISTENING;
    case UI_BEHAVIOUR_SPEAKING:
        return OBK_AI_STREAMING;
    case UI_BEHAVIOUR_THINKING:
    case UI_BEHAVIOUR_CONNECTING:
    case UI_BEHAVIOUR_BUFFERING:
    case UI_BEHAVIOUR_INITIALIZING:
        return OBK_AI_THINKING;
    case UI_BEHAVIOUR_IDLE:
    case UI_BEHAVIOUR_DISCONNECTED:
    default:
        return OBK_AI_IDLE;
    }
}

void obk_preset_for(ui_behaviour_t b, bool stopped, bool frozen, obk_ai_preset_t *out)
{
    *out = *obk_ai_preset(obk_state_for(b, stopped, frozen));
    if (frozen) {
        return;
    }
    if (stopped) {
        out->glow = OBK_STOPPED_GLOW;
        return;
    }
    switch (b) {
    case UI_BEHAVIOUR_CONNECTING:
        out->speed *= 0.6f;
        break;
    case UI_BEHAVIOUR_BUFFERING:
        out->speed *= 0.8f;
        break;
    case UI_BEHAVIOUR_INITIALIZING:
        out->speed *= 1.0f;
        break;
    case UI_BEHAVIOUR_DISCONNECTED:
        out->glow = OBK_STOPPED_GLOW;
        break;
    default:
        break;
    }
}

void obk_preset_blend(const obk_ai_preset_t *a, const obk_ai_preset_t *b, float t,
                      obk_ai_preset_t *out)
{
    out->glow = a->glow + (b->glow - a->glow) * t;
    out->hue_deg = a->hue_deg + (b->hue_deg - a->hue_deg) * t;
    out->sat = a->sat + (b->sat - a->sat) * t;
    out->scale = a->scale + (b->scale - a->scale) * t;
    out->speed = a->speed + (b->speed - a->speed) * t;
    out->reactivity = a->reactivity + (b->reactivity - a->reactivity) * t;
    out->breathe = (t < 0.5f) ? a->breathe : b->breathe;
}

/* ---------------- the field ---------------- */

#define LAYERS 7

/* Top layer first, as in AGENT_ORB_CSS. cx, cy are fractions of the field. */
static const struct {
    float k, cx, cy;
    int c; /* palette slot, 1..4 */
    float a, b;
} L[LAYERS] = {
    {  2.0f, 0.25f, 0.70f, 3, 0.20f, 0.80f },
    {  2.0f, 0.45f, 0.75f, 2, 0.30f, 0.60f },
    { -3.0f, 0.80f, 0.20f, 1, 0.40f, 0.60f },
    {  1.5f, 0.60f, 0.35f, 4, 0.25f, 0.75f },
    {  2.0f, 0.15f, 0.05f, 2, 0.10f, 0.90f },
    {  1.0f, 0.20f, 0.80f, 1, 0.10f, 0.90f },
    { -2.0f, 0.85f, 0.10f, 3, 0.20f, 0.80f },
};

float obk_orb_contrast(int diameter)
{
    return fmaxf((float)diameter * 0.008f, 1.5f);
}

esp_err_t obk_field_init(obk_field_t *f, int n, int diameter)
{
    if (f == NULL || n <= 0 || diameter <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t nn = (size_t)n * (size_t)n;
    /* One pool: rgb (3nn) + scratch (3nn) + base_t (7nn). Large enough to clear
     * the internal-RAM malloc threshold, so it lands in PSRAM. */
    float *pool = heap_caps_malloc(13 * nn * sizeof(float), MALLOC_CAP_SPIRAM);
    if (pool == NULL) {
        return ESP_ERR_NO_MEM;
    }
    f->n = n;
    f->contrast = obk_orb_contrast(diameter);
    f->rgb = pool;
    f->scratch = pool + 3 * nn;
    f->base_t = pool + 6 * nn;

    /* Baked in double to match the reference. (The per-frame loop is float:
     * alpha is continuous across the 0/1 wrap, both ends being 1, so float
     * rounding there cannot change the image.) */
    for (int i = 0; i < LAYERS; i++) {
        float *bt = f->base_t + (size_t)i * nn;
        for (int y = 0; y < n; y++) {
            double v = ((double)y + 0.5) / (double)n;
            for (int x = 0; x < n; x++) {
                double u = ((double)x + 0.5) / (double)n;
                double a = atan2(u - (double)L[i].cx, -(v - (double)L[i].cy)) /
                           (2.0 * M_PI);
                bt[(size_t)y * n + x] = (float)(a - floor(a));
            }
        }
    }
    return ESP_OK;
}

void obk_field_mesh(obk_field_t *f, const obk_palette_t *pal, float angle_deg)
{
    const int n = f->n;
    const size_t nn = (size_t)n * (size_t)n;

    float col[4][3];
    for (int i = 0; i < 4; i++) {
        col[i][0] = (float)((pal->c[i] >> 16) & 0xff) / 255.0f;
        col[i][1] = (float)((pal->c[i] >> 8) & 0xff) / 255.0f;
        col[i][2] = (float)(pal->c[i] & 0xff) / 255.0f;
    }

    float sf[LAYERS], inv_a[LAYERS], inv_1b[LAYERS];
    for (int i = 0; i < LAYERS; i++) {
        double s = (double)L[i].k * (double)angle_deg / 360.0;
        s -= floor(s);
        sf[i] = (float)s;
        inv_a[i] = 1.0f / L[i].a;
        inv_1b[i] = 1.0f / (1.0f - L[i].b);
    }

    for (size_t px = 0; px < nn; px++) {
        float rgb[3] = { 0.0f, 0.0f, 0.0f };
        for (int i = LAYERS - 1; i >= 0; i--) { /* bottom layer first */
            float t = f->base_t[(size_t)i * nn + px] - sf[i];
            if (t < 0.0f) {
                t += 1.0f;
            }
            float alpha = t < L[i].a ? 1.0f - t * inv_a[i]
                                     : (t <= L[i].b ? 0.0f : (t - L[i].b) * inv_1b[i]);
            const float *c = col[L[i].c - 1];
            for (int j = 0; j < 3; j++) {
                rgb[j] = c[j] * alpha + rgb[j] * (1.0f - alpha);
            }
        }
        f->rgb[px * 3 + 0] = rgb[0];
        f->rgb[px * 3 + 1] = rgb[1];
        f->rgb[px * 3 + 2] = rgb[2];
    }
}

/* ---------------- blur and colour filters ---------------- */

#define KERNEL_MAX 64

/* One separable pass, src -> dst, edge-clamped. horizontal selects the axis. */
static void blur_pass(const float *src, float *dst, int n, const float *k, int r,
                      bool horizontal)
{
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            float acc[3] = { 0.0f, 0.0f, 0.0f };
            for (int d = -r; d <= r; d++) {
                int sx = horizontal ? x + d : x;
                int sy = horizontal ? y : y + d;
                sx = sx < 0 ? 0 : (sx >= n ? n - 1 : sx);
                sy = sy < 0 ? 0 : (sy >= n ? n - 1 : sy);
                const float *s = &src[((size_t)sy * n + sx) * 3];
                float w = k[d + r];
                acc[0] += s[0] * w;
                acc[1] += s[1] * w;
                acc[2] += s[2] * w;
            }
            float *o = &dst[((size_t)y * n + x) * 3];
            o[0] = acc[0];
            o[1] = acc[1];
            o[2] = acc[2];
        }
    }
}

typedef float mat3_t[3][3];

/* CSS saturate(s). */
static void mat_saturate(float s, mat3_t m)
{
    m[0][0] = 0.213f + 0.787f * s; m[0][1] = 0.715f - 0.715f * s; m[0][2] = 0.072f - 0.072f * s;
    m[1][0] = 0.213f - 0.213f * s; m[1][1] = 0.715f + 0.285f * s; m[1][2] = 0.072f - 0.072f * s;
    m[2][0] = 0.213f - 0.213f * s; m[2][1] = 0.715f - 0.715f * s; m[2][2] = 0.072f + 0.928f * s;
}

#if !OBK_TINT_PERPIXEL
/* CSS hue-rotate(deg). */
static void mat_hue_rotate(float deg, mat3_t m)
{
    float th = deg * (float)M_PI / 180.0f;
    float c = cosf(th), s = sinf(th);
    m[0][0] = 0.213f + 0.787f * c - 0.213f * s;
    m[0][1] = 0.715f - 0.715f * c - 0.715f * s;
    m[0][2] = 0.072f - 0.072f * c + 0.928f * s;
    m[1][0] = 0.213f - 0.213f * c + 0.143f * s;
    m[1][1] = 0.715f + 0.285f * c + 0.140f * s;
    m[1][2] = 0.072f - 0.072f * c - 0.283f * s;
    m[2][0] = 0.213f - 0.213f * c - 0.787f * s;
    m[2][1] = 0.715f - 0.715f * c + 0.715f * s;
    m[2][2] = 0.072f + 0.928f * c + 0.072f * s;
}
#endif

void obk_field_render(obk_field_t *f, const obk_palette_t *pal, float angle_deg,
                      const obk_ai_preset_t *p, float amp)
{
    const int n = f->n;
    const size_t nn = (size_t)n * (size_t)n;

    obk_field_mesh(f, pal, angle_deg);

    float sigma = 0.9f * (1.0f - amp * p->reactivity * 0.45f);
    if (sigma > 0.0f) {
        int r = (int)ceilf(3.0f * sigma);
        if (r > KERNEL_MAX) {
            r = KERNEL_MAX;
        }
        float k[2 * KERNEL_MAX + 1];
        float sum = 0.0f;
        for (int d = -r; d <= r; d++) {
            k[d + r] = expf(-(float)(d * d) / (2.0f * sigma * sigma));
            sum += k[d + r];
        }
        for (int i = 0; i < 2 * r + 1; i++) {
            k[i] /= sum;
        }
        blur_pass(f->rgb, f->scratch, n, k, r, true);
        blur_pass(f->scratch, f->rgb, n, k, r, false);
    }

    /*
     * The colour filters, in CSS order, each clamped to 0..1 as CSS clamps
     * after every filter step:
     *   contrast(C) -> saturate(1.4)                      (the mesh's filter)
     *   -> saturate(S) -> hue-rotate(H)   (the wrapper, OPENBOT_ORB_TINT_LOWRES)
     * The clamps are why this is four steps and not one folded matrix.
     */
    const float C = f->contrast;
    mat3_t s14;
    mat_saturate(1.4f, s14);
#if !OBK_TINT_PERPIXEL
    mat3_t ws, wh;
    mat_saturate(p->sat, ws);
    mat_hue_rotate(p->hue_deg, wh);
#endif
    for (size_t px = 0; px < nn; px++) {
        float *o = &f->rgb[px * 3];
        float v[3], t[3];
        for (int j = 0; j < 3; j++) {
            v[j] = fminf(fmaxf((o[j] - 0.5f) * C + 0.5f, 0.0f), 1.0f);
        }
        for (int j = 0; j < 3; j++) {
            t[j] = fminf(fmaxf(s14[j][0] * v[0] + s14[j][1] * v[1] + s14[j][2] * v[2], 0.0f), 1.0f);
        }
#if !OBK_TINT_PERPIXEL
        for (int j = 0; j < 3; j++) {
            v[j] = fminf(fmaxf(ws[j][0] * t[0] + ws[j][1] * t[1] + ws[j][2] * t[2], 0.0f), 1.0f);
        }
        for (int j = 0; j < 3; j++) {
            t[j] = fminf(fmaxf(wh[j][0] * v[0] + wh[j][1] * v[1] + wh[j][2] * v[2], 0.0f), 1.0f);
        }
#endif
        o[0] = t[0];
        o[1] = t[1];
        o[2] = t[2];
    }
}
