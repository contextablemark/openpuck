/*
 * Dump the pre-blur mesh field from the C port in the same TSV as
 * obk_orb_ref.mjs, so the two can be diffed numerically. Host-only; not part
 * of the firmware build.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_orb_model.h"
#include "obk_orb_raster.h"

#define SIZE 466

/* --states DIR: one composed 466x466 frame per orb state, as DIR/<state>.rgb (RGB888). */
static int dump_states(const char *dir)
{
    static const char *const NAMES[] = { "idle", "listening", "thinking", "streaming", "done", "error" };
    static uint16_t px[SIZE * SIZE];
    static uint8_t rgb[SIZE * SIZE * 3];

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

    for (int s = 0; s < 6; s++) {
        obk_field_render(&f, &OBK_PALETTES[6], 37, obk_ai_preset((obk_ai_state_t)s), 0);
        memset(px, 0, sizeof px);
        obk_raster_compose(px, SIZE, SIZE, SIZE, &f, obk_ai_preset((obk_ai_state_t)s), 0, 0);
        for (int i = 0; i < SIZE * SIZE; i++) {
            uint16_t v = px[i];
            rgb[i * 3 + 0] = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
            rgb[i * 3 + 1] = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
            rgb[i * 3 + 2] = (uint8_t)((v & 0x1F) * 255 / 31);
        }
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rgb", dir, NAMES[s]);
        FILE *out = fopen(path, "wb");
        if (!out || fwrite(rgb, 1, sizeof rgb, out) != sizeof rgb) {
            fprintf(stderr, "cannot write %s\n", path);
            return 1;
        }
        fclose(out);
    }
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
