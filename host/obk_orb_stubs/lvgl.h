/* Host stub: the few LVGL canvas types and calls a raster may use. A raster
 * may touch only these fields and functions. Stride is in BYTES. */
#pragma once
#include <stdint.h>

typedef struct lv_obj_t lv_obj_t;
typedef struct { int32_t x1, y1, x2, y2; } lv_area_t;
typedef struct {
    struct { uint32_t w, h, stride; } header;
    uint8_t *data;
    uint32_t data_size;
} lv_draw_buf_t;

lv_draw_buf_t *lv_canvas_get_draw_buf(lv_obj_t *obj);
void lv_obj_invalidate_area(lv_obj_t *obj, const lv_area_t *a);
void lv_obj_invalidate(lv_obj_t *obj);

/* Test hooks, defined in lvgl_fake.c. */
lv_obj_t *lvgl_fake_canvas(int w, int h);
int lvgl_fake_invalidations(void);
void lvgl_fake_reset_invalidations(void);
lv_area_t lvgl_fake_union(void);
