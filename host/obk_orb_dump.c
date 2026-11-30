/*
 * Dump the pre-blur mesh field from the C port in the same TSV as
 * obk_orb_ref.mjs, so the two can be diffed numerically. Host-only; not part
 * of the firmware build.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_orb_model.h"
#include "obk_orb_raster.h"

#define SIZE 466

/* One composed frame as DIR/NAME.rgb (RGB888, each RGB565 channel widened by
 * v * 255 / max, so it narrows back exactly). */
static int write_frame(const char *dir, const char *name, const obk_field_t *f,
                       const obk_ai_preset_t *p)
{
    static uint16_t px[SIZE * SIZE];
    static uint8_t rgb[SIZE * SIZE * 3];

    memset(px, 0, sizeof px);
    obk_raster_compose(px, SIZE, SIZE, SIZE, f, p, 0, 0);
    for (int i = 0; i < SIZE * SIZE; i++) {
        uint16_t v = px[i];
        rgb[i * 3 + 0] = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
        rgb[i * 3 + 1] = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
        rgb[i * 3 + 2] = (uint8_t)((v & 0x1F) * 255 / 31);
    }
    char path[512];
    snprintf(path, sizeof path, "%s/%s.rgb", dir, name);
    FILE *out = fopen(path, "wb");
    if (!out || fwrite(rgb, 1, sizeof rgb, out) != sizeof rgb) {
        fprintf(stderr, "cannot write %s\n", path);
        if (out) {
            fclose(out);
        }
        return 1;
    }
    fclose(out);
    return 0;
}

/*
 * --states DIR: one composed 466x466 frame per orb state, as DIR/<state>.rgb,
 * and DIR/blend.rgb, thinking -> error half way (a crossfade between a hue
 * state and a saturate state, the only kind of frame on which
 * OPENBOT_ORB_TINT_PERPIXEL runs both of its passes). With PERPIXEL each is
 * also composed with the wrapper forced to the identity (S = 1, H = 0) into
 * DIR/untinted/<name>.rgb, and DIR/frames.tsv lists name, S and H, for
 * obk_orb.sh's tint check. (With LOWRES the field itself is tinted, so there
 * is no untinted frame to take.)
 */
static int dump_states(const char *dir)
{
    static const char *const NAMES[] = { "idle", "listening", "thinking", "streaming", "done", "error", "blend" };

    if (obk_raster_init(SIZE, 58, 1910) != ESP_OK) {
        fprintf(stderr, "obk_raster_init failed\n");
        return 1;
    }
    obk_raster_set_palette(&OBK_PALETTES[6]);

    obk_field_t f;
    if (obk_field_init(&f, 58, SIZE) != ESP_OK) {
        fprintf(stderr, "obk_field_init failed\n");
        return 1;
    }

    char path[512];
    snprintf(path, sizeof path, "%s/frames.tsv", dir);
    FILE *tsv = fopen(path, "w");
    if (!tsv) {
        fprintf(stderr, "cannot write %s\n", path);
        return 1;
    }
    char untinted[512];
    snprintf(untinted, sizeof untinted, "%s/untinted", dir);

    int rc = 0;
    for (int s = 0; s < 7 && rc == 0; s++) {
        obk_ai_preset_t p;
        if (s < 6) {
            p = *obk_ai_preset((obk_ai_state_t)s);
        } else {
            obk_preset_blend(obk_ai_preset(OBK_AI_THINKING), obk_ai_preset(OBK_AI_ERROR), 0.5f, &p);
        }
        obk_field_render(&f, &OBK_PALETTES[6], 37, &p, 0);
        rc = write_frame(dir, NAMES[s], &f, &p);
#if OBK_TINT_PERPIXEL
        if (rc == 0) {
            obk_ai_preset_t id = p;
            id.sat = 1.0f;
            id.hue_deg = 0.0f;
            rc = write_frame(untinted, NAMES[s], &f, &id);
            fprintf(tsv, "%s\t%.9g\t%.9g\n", NAMES[s], (double)p.sat, (double)p.hue_deg);
        }
#endif
    }
    fclose(tsv);
    return rc;
}

/*
 * --check-ov: the dot overlay LUT against its definition (see the ov LUT in
 * obk_orb_raster.c). Per level m, F = clamp((m - .5) 2C + .5), a gap shows F
 * and a dot overlay(F, 0) = max(2F - 1, 0); the LUT holds round(255 dot) and
 * round(255 F) - round(255 dot). Then the knock-out blend exactly as
 * dots_light computes it, keep = kn + (kn >> 7) and
 * v = ov[2m] + ((ov[2m + 1] keep) >> 8), against the exact
 * dot + (kn / 255) (F - dot): exact at kn = 0 and 255, within OV_BLEND_TOL
 * between. That bound is the code's own error: the LUT's two roundings
 * (0.5 / 255 at most between them), keep / 256 against kn / 255 (under
 * 0.5 / 255) and the >> 8's floor (under 1 / 255).
 */
#define OV_BLEND_TOL 2.0
static int check_ov(void)
{
    if (obk_raster_init(SIZE, 58, 1910) != ESP_OK) {
        fprintf(stderr, "obk_raster_init failed\n");
        return 1;
    }
    float c = 0.0f;
    const int16_t *ov = obk_raster_test_ov(&c);
    if (ov == NULL) {
        printf("ov_lut FAILED (no LUT)\n");
        return 1;
    }
    double worst = 0.0;
    for (int m = 0; m < 256; m++) {
        double F = ((double)m / 255.0 - 0.5) * 2.0 * (double)c + 0.5;
        F = F < 0.0 ? 0.0 : F > 1.0 ? 1.0 : F;
        const double dot = F > 0.5 ? 2.0 * F - 1.0 : 0.0;
        const int v0 = ov[2 * m], v1 = ov[2 * m] + ov[2 * m + 1];
        if (fabs(v0 - 255.0 * dot) > 0.5 + 1e-3) {
            printf("ov_lut FAILED (m=%d: dot %d, want %.3f = 255 max(2F - 1, 0), F=%.4f)\n",
                   m, v0, 255.0 * dot, F);
            return 1;
        }
        if (fabs(v1 - 255.0 * F) > 0.5 + 1e-3) {
            printf("ov_lut FAILED (m=%d: gap %d, want %.3f = 255 F)\n", m, v1, 255.0 * F);
            return 1;
        }
        for (int kn = 0; kn < 256; kn++) {
            const int keep = kn + (kn >> 7);
            const int v = ov[2 * m] + ((ov[2 * m + 1] * keep) >> 8);
            const int end = kn == 0 ? v0 : kn == 255 ? v1 : -1;
            if (end >= 0 && v != end) {
                printf("ov_lut FAILED (m=%d kn=%d: blend %d, want %d)\n", m, kn, v, end);
                return 1;
            }
            const double want = 255.0 * (dot + (double)kn / 255.0 * (F - dot));
            const double e = fabs(v - want);
            if (e > OV_BLEND_TOL) {
                printf("ov_lut FAILED (m=%d kn=%d: blend %d, want %.3f)\n", m, kn, v, want);
                return 1;
            }
            worst = e > worst ? e : worst;
        }
    }
    printf("ov_lut ok (C = %.4f, 256 levels x 256 knock-outs, max blend error %.3f/255)\n",
           (double)c, worst);
    return 0;
}

/* Must match PALETTES and ANGLES in obk_orb_ref.mjs exactly, in order. */
static const int PALETTES[] = { 0, 6 };
static const int ANGLES[] = { 0, 37, 180, 311 };

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--states") == 0) {
        return dump_states(argv[2]);
    }
    if (argc == 2 && strcmp(argv[1], "--check-ov") == 0) {
        return check_ov();
    }

    const char *env = getenv("OBK_LOWRES");
    int n = env ? atoi(env) : 58;
    if (n <= 0) {
        n = 58;
    }

    obk_field_t f;
    if (obk_field_init(&f, n, SIZE) != ESP_OK) {
        fprintf(stderr, "obk_field_init(%d) failed\n", n);
        return 1;
    }

    for (size_t pi = 0; pi < sizeof PALETTES / sizeof PALETTES[0]; pi++) {
        for (size_t ai = 0; ai < sizeof ANGLES / sizeof ANGLES[0]; ai++) {
            obk_field_mesh(&f, &OBK_PALETTES[PALETTES[pi]], (float)ANGLES[ai]);
            for (int y = 0; y < n; y++) {
                for (int x = 0; x < n; x++) {
                    const float *px = &f.rgb[((size_t)y * n + x) * 3];
                    printf("%d\t%d\t%d\t%d\t%.4f\t%.4f\t%.4f\n", PALETTES[pi], ANGLES[ai], x, y,
                           px[0] * 255.0, px[1] * 255.0, px[2] * 255.0);
                }
            }
        }
    }
    return 0;
}
