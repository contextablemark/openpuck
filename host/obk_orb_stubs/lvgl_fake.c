/* Host fake of the LVGL canvas: an RGB565 buffer that records invalidations. */
#include <stdlib.h>

#include "lvgl.h"

struct lv_obj_t {
    lv_draw_buf_t buf;
};

static int s_invalidations;
static int s_have_union;
static lv_area_t s_union;

lv_obj_t *lvgl_fake_canvas(int w, int h)
{
    lv_obj_t *obj = calloc(1, sizeof(*obj));
    if (obj == NULL) {
        return NULL;
    }
    obj->buf.header.w = (uint32_t)w;
    obj->buf.header.h = (uint32_t)h;
    obj->buf.header.stride = (uint32_t)w * 2;
    obj->buf.data_size = obj->buf.header.stride * (uint32_t)h;
    obj->buf.data = calloc(1, obj->buf.data_size ? obj->buf.data_size : 1);
    if (obj->buf.data == NULL) {
        free(obj);
        return NULL;
    }
    return obj;
}

lv_draw_buf_t *lv_canvas_get_draw_buf(lv_obj_t *obj)
{
    return &obj->buf;
}

void lv_obj_invalidate_area(lv_obj_t *obj, const lv_area_t *a)
{
    (void)obj;
    s_invalidations++;
    if (!s_have_union) {
        s_union = *a;
        s_have_union = 1;
        return;
    }
    if (a->x1 < s_union.x1) s_union.x1 = a->x1;
    if (a->y1 < s_union.y1) s_union.y1 = a->y1;
    if (a->x2 > s_union.x2) s_union.x2 = a->x2;
    if (a->y2 > s_union.y2) s_union.y2 = a->y2;
}

void lv_obj_invalidate(lv_obj_t *obj)
{
    lv_area_t all = { 0, 0, (int32_t)obj->buf.header.w - 1, (int32_t)obj->buf.header.h - 1 };
    lv_obj_invalidate_area(obj, &all);
}

int lvgl_fake_invalidations(void)
{
    return s_invalidations;
}

void lvgl_fake_reset_invalidations(void)
{
    s_invalidations = 0;
    s_have_union = 0;
    s_union = (lv_area_t){ 0, 0, 0, 0 };
}

lv_area_t lvgl_fake_union(void)
{
    return s_union;
}
