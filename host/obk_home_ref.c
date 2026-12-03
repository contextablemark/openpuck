/*
 * Float reference for OpenBot's home field, ported line by line from
 * HOME_FIELD_FRAGMENT in OpenBot's app/src/lib/home-field.ts. Host only.
 *
 * It evaluates the shader per pixel, as the GPU does, with the dark theme's
 * constants (uDark = 1). Where the shader works in float it works in float;
 * the per-frame angles (blob drift, ring rotation, the dot's angle and
 * twinkle phase) are taken in double, which is what the shader means and what
 * a GPU's float only approximates once uTime grows.
 *
 * Three things are parameters here and fixed in the shader:
 *   - dot_s stands for uDpr in the dot size, so the puck can tie it to R;
 *   - e_glow and e_ring split uEnergy between the gradient and the rings, as
 *     the device does (the web passes one value for both);
 *   - rot[] can replace the shader's rotation, dir t speed (1 + 1.2 uEnergy),
 *     with an integrated one, as the device's is.
 * With dot_s = dpr, e_glow = e_ring and rot_given = 0 it is the shader.
 */
#include <math.h>
#include <stddef.h>

#include "obk_home_ref.h"

/* HOME_FIELD_COLORS: periwinkle c2, c1, c3, AgentOrb's pink, mint c1. */
static const float C[5][3] = {
    { 0x74 / 255.0f, 0x80 / 255.0f, 0xf1 / 255.0f },
    { 0x8d / 255.0f, 0xc1 / 255.0f, 0xf1 / 255.0f },
    { 0x68 / 255.0f, 0x6f / 255.0f, 0xdf / 255.0f },
    { 0xf1 / 255.0f, 0x53 / 255.0f, 0xaa / 255.0f },
    { 0x23 / 255.0f, 0xd5 / 255.0f, 0xa2 / 255.0f },
};

static const float DARK = 1.0f;

static float mixf(float a, float b, float t)
{
    return a + (b - a) * t;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static float smoothstepf(float e0, float e1, float x)
{
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static float fractf(float x)
{
    return x - floorf(x);
}

float ref_hash(float n)
{
    volatile float arg = n * 12.9898f;
    volatile float s = (float)sin((double)arg);
    volatile float x = s * 43758.5453f;
    return fractf(x);
}

double ref_rot(int k, double t, float e)
{
    const double dir = k == 1 ? -1.0 : 1.0;
    return dir * t * (0.045 + 0.015 * k) * (1.0 + 1.2 * (double)e);
}

static float blob(float qx, float qy, float ax, float ay, float r)
{
    float dx = qx - ax, dy = qy - ay;
    return expf(-(dx * dx + dy * dy) / (r * r));
}

static float r_at(const ref_params_t *p, float e)
{
    return p->r0 * (1.0f + 0.03f * e) * (0.86f + 0.14f * smoothstepf(0.0f, 0.8f, p->intro));
}

void ref_shade(const ref_params_t *p, float gx, float gy, float out[4])
{
    const double t = p->t;
    float oc[3] = { 0, 0, 0 };
    float oa = 0.0f;
    const float dx = gx - p->cx, dy = gy - p->cy;

    if (p->glow) {
        const float R = r_at(p, p->e_glow);
        const float rn = sqrtf(dx * dx + dy * dy) / R;
        const float qsx = dx / R * 0.7f, qsy = dy / R * 0.7f;
        const float a0x = (float)(-0.35 + 0.15 * sin(t * 0.30)), a0y = (float)(0.25 + 0.12 * cos(t * 0.25));
        const float a1x = (float)(0.35 + 0.12 * cos(t * 0.22)), a1y = (float)(0.05 + 0.15 * sin(t * 0.33));
        const float a2x = (float)(0.06 * sin(t * 0.20)), a2y = (float)(-0.25 + 0.12 * cos(t * 0.27));
        const float a3x = (float)(-0.10 + 0.20 * cos(t * 0.18 + 2.0)), a3y = (float)(0.50 + 0.10 * sin(t * 0.31));
        const float w0 = blob(qsx, qsy, a0x, a0y, 0.75f), w1 = blob(qsx, qsy, a1x, a1y, 0.75f);
        const float w2 = blob(qsx, qsy, a2x, a2y, 0.68f), w3 = blob(qsx, qsy, a3x, a3y, 0.5f);
        const float s = w0 + w1 + w2 + w3 * 0.5f + 1e-4f;
        const float fall = expf(-rn * rn);
        const float a = fall * mixf(0.5f, 0.18f, DARK) * (1.0f + 0.35f * p->e_glow) *
                        smoothstepf(0.0f, 0.7f, p->intro) * p->glow_gain;
        for (int c = 0; c < 3; c++) {
            float col = (C[0][c] * w0 + C[1][c] * w1 + C[3][c] * w2 + C[4][c] * w3 * 0.5f) / s;
            col = mixf(col, 1.0f, mixf(0.30f, 0.10f, DARK));
            oc[c] = col * a;
        }
        oa = a;
    }

    const float R = r_at(p, p->e_ring);
    /* The rings' centre, GL (y up). */
    const float rcx = p->cx + p->ring_dx, rcy = p->cy - p->ring_dy;
    const double ang = atan2((double)(gy - rcy), (double)(gx - rcx));
    for (int k = 0; k < 3; k++) {
        const float fk = (float)k;
        const int n = 84 - 10 * k;
        const float rk = R * (1.08f + 0.085f * fk) * (1.0f - 0.04f * p->e_ring);
        const double rot = p->rot_given ? p->rot[k] : ref_rot(k, t, p->e_ring);
        const double cell = 6.2831853 / n;
        const double idx = floor((ang - rot) / cell + 0.5);
        const double ca = idx * cell + rot;
        const float fi = (float)idx;
        volatile float n2 = fi * 1.7f, n3 = fi * 3.3f;
        const float h1 = ref_hash(fi + fk * 97.0f), h2 = ref_hash(n2 + fk * 13.0f), h3 = ref_hash(n3 + fk * 5.0f);
        const float rr = rk + (h1 - 0.5f) * R * 0.012f;
        const float dcx = rcx + (float)cos(ca) * rr, dcy = rcy + (float)sin(ca) * rr;
        const float size = (1.1f + 1.3f * h2 * (1.0f - 0.3f * fk)) * p->dot_s;
        const float ex = gx - dcx, ey = gy - dcy;
        const float dotv = 1.0f - smoothstepf(size - 1.0f * p->dot_s, size + 1.1f * p->dot_s, sqrtf(ex * ex + ey * ey));
        if (dotv <= 0.0f) {
            continue;
        }
        const float tw = 0.6f + 0.4f * (float)sin(t * 0.9 + (double)h3 * 6.2831);
        const float op = (0.55f + 0.45f * h3) * tw * (1.0f - 0.3f * fk);
        const float mixc = 0.5f + 0.5f * (float)sin(ca);
        const float pk = clampf((p->intro - 0.15f - 0.12f * fk) / 0.6f, 0.0f, 1.0f);
        /* GLSL mod(x, y) = x - y floor(x / y), with the shader's constants. */
        const float m = (float)(ca - 1.5708 + 3.14159);
        const float fromTop = fabsf(m - 6.28318f * floorf(m / 6.28318f) - 3.14159f);
        const float shown = 1.0f - smoothstepf(pk * 3.4f - 0.35f, pk * 3.4f, fromTop);
        float da = dotv * op * mixf(0.55f, 0.28f, DARK) * (1.0f + 0.4f * p->e_ring) * shown * p->ring_gain;
        da = da > 1.0f ? 1.0f : da;
        for (int c = 0; c < 3; c++) {
            float dcol = mixf(C[3][c], C[0][c], mixc);
            dcol = mixf(dcol, 1.0f, 0.3f * DARK);
            oc[c] = dcol * da + oc[c] * (1.0f - da);
        }
        oa = da + oa * (1.0f - da);
    }

    float grain = 0.0f;
    if (p->grain) {
        grain = (fractf(sinf(gx * 12.9898f + gy * 78.233f) * 43758.5453f) - 0.5f) / 255.0f;
    }
    for (int c = 0; c < 3; c++) {
        out[c] = fmaxf(oc[c] + grain, 0.0f);
    }
    out[3] = clampf(oa + grain, 0.0f, 1.0f);
}

void ref_render(const ref_params_t *p, float *rgba)
{
    for (int y = 0; y < p->h; y++) {
        const float gy = (float)(p->h - y) - 0.5f;
        for (int x = 0; x < p->w; x++) {
            ref_shade(p, (float)x + 0.5f, gy, &rgba[((size_t)y * p->w + x) * 4]);
        }
    }
}

/*
 * The spectrum ring, as the concept preview drew it (concept D): each spoke m
 * at angle m 2 pi / 48 + rot reads the low band toward the bottom, the mid at
 * the sides and the high toward the top, adds some of the whole voice, and
 * flickers at its own constant tempo; its value fills up to three dots
 * stacked inward from 0.6 R. Splatted pixel by pixel with the rings' profile,
 * 1 - smoothstep(size - dot_s, size + 1.1 dot_s, d).
 */
int ref_spectrum(const ref_params_t *p, const ref_spec_t *sp, float *rgba)
{
    if (!(sp->gain > 0.0f)) {
        return 0;
    }
    const float R = r_at(p, p->e_ring);
    const float ig = smoothstepf(0.55f, 1.0f, p->intro) * fminf(sp->gain, 1.0f);
    const float cx = p->cx + p->ring_dx, cy = (float)p->h - p->cy + p->ring_dy; /* screen y, down */
    int n = 0;
    for (int m = 0; m < 48; m++) {
        const float th = (float)(m * (6.2831853 / 48) + (double)sp->rot);
        const float c = cosf(th), sn = sinf(th);
        const float wl = clampf(-sn, 0.0f, 1.0f), wh = clampf(sn, 0.0f, 1.0f), wm = 1.0f - fabsf(sn);
        const float band = wl * sp->low + wm * sp->mid + wh * sp->high;
        volatile float n1 = (float)m * 1.7f, n2 = (float)m * 3.3f;
        const float h1 = ref_hash(n1 + 61.0f), h2 = ref_hash(n2 + 67.0f);
        const float jit = 0.6f + 0.4f * sinf(sp->t * (5.0f + 4.0f * h1) + h2 * 6.2831f);
        const float val = clampf((0.75f * band + 0.35f * sp->v) * jit * 1.3f, 0.0f, 1.0f);
        float col[3];
        for (int i = 0; i < 3; i++) {
            col[i] = mixf(mixf(C[3][i], C[0][i], 0.5f + 0.5f * sn), 1.0f, 0.3f * DARK);
        }
        for (int q = 0; q < 3; q++) {
            const float fq = clampf(val * 3.0f - (float)q, 0.0f, 1.0f);
            const float a = ig * (q == 0 ? 0.06f + 0.9f * fq : 0.9f * fq);
            if (a < 0.02f) {
                continue;
            }
            const float rr = 0.6f * R - ((float)q * (0.095f * R) + (0.02f * R) * val);
            const float x = cx + c * rr, y = cy - sn * rr;
            const float size = (1.0f + 0.9f * fq) * p->dot_s;
            const float lo = size - p->dot_s, hi = size + 1.1f * p->dot_s;
            n++;
            for (int py = (int)floorf(y - hi); py <= (int)floorf(y + hi); py++) {
                for (int px = (int)floorf(x - hi); px <= (int)floorf(x + hi); px++) {
                    if (px < 0 || py < 0 || px >= p->w || py >= p->h) {
                        continue;
                    }
                    const float ex = (float)px + 0.5f - x, ey = (float)py + 0.5f - y;
                    const float d = sqrtf(ex * ex + ey * ey);
                    if (d >= hi) {
                        continue;
                    }
                    float da = (1.0f - smoothstepf(lo, hi, d)) * a;
                    da = da > 1.0f ? 1.0f : da;
                    float *o = &rgba[((size_t)py * p->w + px) * 4];
                    for (int i = 0; i < 3; i++) {
                        o[i] = col[i] * da + o[i] * (1.0f - da);
                    }
                    o[3] = da + o[3] * (1.0f - da);
                }
            }
        }
    }
    return n;
}
