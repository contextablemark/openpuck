/*
 * Rasterise the OpenBot orb field into an RGB565 LVGL canvas.
 *
 * MEMORY RULES
 *   - Dot-coverage mask: diameter^2 bytes (about 217 kB), the span table, the
 *     mask-alpha, sheen and rim LUTs, and the 1-D bloom LUT. All of them are
 *     allocated with heap_caps_malloc(..., MALLOC_CAP_SPIRAM), never internal RAM.
 *   - Static .bss stays at or below 256 B.
 *
 * PIXELS
 *   RGB565 packed (r<<11)|(g<<5)|b, the same layout orb_raster.c writes. Per
 *   frame only each row's span is touched; pixels outside the disc are never
 *   read or written.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"
#include "obk_orb_model.h"
#include "obk_palette.h"

/* Rows per invalidated band. */
#define OBK_RASTER_BAND_ROWS 16

/* Build every table in PSRAM. Idempotent: a second call is a no-op. */
esp_err_t obk_raster_init(int diameter, int lowres, int dot_pitch_q8);

/* Select the palette; the bloom colour is c2. */
void obk_raster_set_palette(const obk_palette_t *pal);

/*
 * Pure, no LVGL: draw the centred disc into a w x h RGB565 buffer (stride_px
 * pixels per row) and record the band extents that changed.
 */
void obk_raster_compose(uint16_t *px, int32_t stride_px, int32_t w, int32_t h,
                        const obk_field_t *f, const obk_ai_preset_t *p,
                        float sheen_phase, float amp);

/* Compose into the canvas draw buffer, then invalidate one area per band. */
void obk_raster_draw(lv_obj_t *canvas, const obk_field_t *f,
                     const obk_ai_preset_t *p, float sheen_phase, float amp);

/* Blank the canvas and forget the recorded bands. */
void obk_raster_clear(lv_obj_t *canvas);

/* Pixels written and bands touched by the last compose. */
void obk_raster_last_stats(uint32_t *px, uint32_t *bands);
