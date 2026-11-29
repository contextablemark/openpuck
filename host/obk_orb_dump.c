/*
 * Dump the pre-blur mesh field from the C port in the same TSV as
 * obk_orb_ref.mjs, so the two can be diffed numerically. Host-only; not part
 * of the firmware build.
 */
#include <stdio.h>
#include <stdlib.h>

#include "obk_orb_model.h"

/* Must match PALETTES and ANGLES in obk_orb_ref.mjs exactly, in order. */
static const int PALETTES[] = { 0, 6 };
static const int ANGLES[] = { 0, 37, 180, 311 };

int main(void)
{
    const char *env = getenv("OBK_LOWRES");
    int n = env ? atoi(env) : 58;
    if (n <= 0) {
        n = 58;
    }

    obk_field_t f;
    if (obk_field_init(&f, n) != ESP_OK) {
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
