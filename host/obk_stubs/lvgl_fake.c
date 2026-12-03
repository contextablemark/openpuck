/* Host fake of the LVGL canvas: an RGB565 buffer that records invalidations. */
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

struct lv_obj_t {
    lv_draw_buf_t buf;
    uint32_t flags;
};

static int s_invalidations;
static int s_have_union;
static lv_area_t s_union;
#define FAKE_AREAS 64
static lv_area_t s_areas[FAKE_AREAS];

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
    if (s_invalidations < FAKE_AREAS) {
        s_areas[s_invalidations] = *a;
    }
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

int lvgl_fake_areas(const lv_area_t **areas)
{
    if (areas != NULL) {
        *areas = s_areas;
    }
    return s_invalidations < FAKE_AREAS ? s_invalidations : FAKE_AREAS;
}

bool lv_obj_has_flag(const lv_obj_t *obj, uint32_t f)
{
    return (obj->flags & f) != 0;
}

void lv_obj_add_flag(lv_obj_t *obj, uint32_t f)
{
    obj->flags |= f;
}

void lv_obj_remove_flag(lv_obj_t *obj, uint32_t f)
{
    obj->flags &= ~f;
}

/* LVGL 9.5's lv_font_fmt_txt.c, for the cmap and kern formats the
 * firmware's converted fonts use (format 0 and sparse, both tiny; kern
 * classes): the same glyph ids, kerning and rounding. */
static uint32_t fmt_txt_gid(const lv_font_fmt_txt_dsc_t *fd, uint32_t letter)
{
    for (uint16_t i = 0; i < fd->cmap_num; i++) {
        const lv_font_fmt_txt_cmap_t *c = &fd->cmaps[i];
        if (letter < c->range_start || letter - c->range_start >= c->range_length) {
            continue;
        }
        const uint32_t rcp = letter - c->range_start;
        if (c->type == LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY) {
            return c->glyph_id_start + rcp;
        }
        if (c->type == LV_FONT_FMT_TXT_CMAP_SPARSE_TINY && c->unicode_list != NULL) {
            for (uint16_t k = 0; k < c->list_length; k++) {
                if (c->unicode_list[k] == rcp) {
                    return c->glyph_id_start + k;
                }
            }
        }
    }
    return 0;
}

bool lv_font_get_glyph_dsc_fmt_txt(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next)
{
    const lv_font_fmt_txt_dsc_t *fd = font->dsc;
    const uint32_t gid = fmt_txt_gid(fd, letter == '\t' ? ' ' : letter);
    if (!gid) {
        return false;
    }
    int8_t kv = 0;
    const uint32_t gn = fd->kern_dsc != NULL ? fmt_txt_gid(fd, next) : 0;
    if (gn && fd->kern_classes == 1) {
        const lv_font_fmt_txt_kern_classes_t *k = fd->kern_dsc;
        const uint8_t l = k->left_class_mapping[gid], r = k->right_class_mapping[gn];
        if (l > 0 && r > 0) {
            kv = k->class_pair_values[(l - 1) * k->right_class_cnt + (r - 1)];
        }
    }
    const lv_font_fmt_txt_glyph_dsc_t *g = &fd->glyph_dsc[gid];
    uint32_t adv = g->adv_w + (uint32_t)(((int32_t)kv * fd->kern_scale) >> 4);
    dsc->adv_w = (uint16_t)((adv + 8) >> 4);
    dsc->box_w = g->box_w;
    dsc->box_h = g->box_h;
    dsc->ofs_x = g->ofs_x;
    dsc->ofs_y = g->ofs_y;
    dsc->stride = 0;
    dsc->format = (uint8_t)fd->bpp;
    dsc->is_placeholder = 0;
    dsc->gid.index = gid;
    return true;
}

const void *lv_font_get_bitmap_fmt_txt(lv_font_glyph_dsc_t *dsc, lv_draw_buf_t *buf)
{
    (void)dsc;
    (void)buf;
    return NULL;
}

bool lv_font_get_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next)
{
    memset(dsc, 0, sizeof *dsc);
    for (const lv_font_t *f = font; f != NULL; f = f->fallback) {
        if (f->get_glyph_dsc(f, dsc, letter, next)) {
            dsc->resolved_font = f;
            return true;
        }
    }
    return false;
}
