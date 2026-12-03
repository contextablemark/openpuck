/* Host stub: the few LVGL canvas types and calls a raster may use. A raster
 * may touch only these fields and functions. Stride is in BYTES. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct lv_obj_t lv_obj_t;
typedef struct lv_layer_t lv_layer_t; /* only named, by ui_panel.h */
typedef struct { int32_t x1, y1, x2, y2; } lv_area_t;
typedef struct {
    struct { uint32_t w, h, stride; } header;
    uint8_t *data;
    uint32_t data_size;
} lv_draw_buf_t;

lv_draw_buf_t *lv_canvas_get_draw_buf(lv_obj_t *obj);
void lv_obj_invalidate_area(lv_obj_t *obj, const lv_area_t *a);
void lv_obj_invalidate(lv_obj_t *obj);

/* Object flags, for the status label the caption hides. */
#define LV_OBJ_FLAG_HIDDEN 1u
bool lv_obj_has_flag(const lv_obj_t *obj, uint32_t f);
void lv_obj_add_flag(lv_obj_t *obj, uint32_t f);
void lv_obj_remove_flag(lv_obj_t *obj, uint32_t f);

/* Fonts: just enough of LVGL 9's lv_font.h and lv_font_fmt_txt.h for an
 * lv_font_conv font (main/font_panel_*.c: plain bitmaps, a format-0-tiny
 * cmap, kern classes) to compile and be read glyph by glyph. */
#define LV_ATTRIBUTE_LARGE_CONST
#define LVGL_VERSION_MAJOR 9
#define LVGL_VERSION_MINOR 5
#define LV_VERSION_CHECK(x, y, z) (1)
#define LV_FONT_DECLARE(name) extern const lv_font_t name
#define LV_FONT_SUBPX_NONE 0
#define LV_FONT_FMT_TXT_PLAIN 0
enum { LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY, LV_FONT_FMT_TXT_CMAP_SPARSE_TINY, LV_FONT_FMT_TXT_CMAP_FORMAT0_FULL,
       LV_FONT_FMT_TXT_CMAP_SPARSE_FULL };
typedef struct lv_font_t lv_font_t;
typedef struct {
    const lv_font_t *resolved_font;
    uint16_t adv_w, box_w, box_h;
    int16_t ofs_x, ofs_y;
    uint16_t stride;
    uint8_t format;
    uint8_t is_placeholder;
    union {
        uint32_t index;
        const void *src;
    } gid;
} lv_font_glyph_dsc_t;
struct lv_font_t {
    bool (*get_glyph_dsc)(const lv_font_t *, lv_font_glyph_dsc_t *, uint32_t, uint32_t);
    const void *(*get_glyph_bitmap)(lv_font_glyph_dsc_t *, lv_draw_buf_t *);
    int32_t line_height, base_line;
    uint8_t subpx;
    int8_t underline_position, underline_thickness;
    const void *dsc;
    const lv_font_t *fallback;
};
typedef struct {
    uint32_t bitmap_index : 20;
    uint32_t adv_w : 12;
    uint8_t box_w, box_h;
    int8_t ofs_x, ofs_y;
} lv_font_fmt_txt_glyph_dsc_t;
typedef struct {
    uint32_t range_start;
    uint16_t range_length, glyph_id_start;
    const uint16_t *unicode_list;
    const void *glyph_id_ofs_list;
    uint16_t list_length;
    int type;
} lv_font_fmt_txt_cmap_t;
typedef struct {
    const int8_t *class_pair_values;
    const uint8_t *left_class_mapping, *right_class_mapping;
    uint8_t left_class_cnt, right_class_cnt;
} lv_font_fmt_txt_kern_classes_t;
typedef struct {
    uint32_t last_letter, last_glyph_id;
} lv_font_fmt_txt_glyph_cache_t;
typedef struct {
    const uint8_t *glyph_bitmap;
    const lv_font_fmt_txt_glyph_dsc_t *glyph_dsc;
    const lv_font_fmt_txt_cmap_t *cmaps;
    const void *kern_dsc;
    uint16_t kern_scale;
    uint16_t cmap_num : 9;
    uint16_t bpp : 4;
    uint16_t kern_classes : 1;
    uint16_t bitmap_format : 2;
    uint8_t stride;
    lv_font_fmt_txt_glyph_cache_t *cache;
} lv_font_fmt_txt_dsc_t;
bool lv_font_get_glyph_dsc_fmt_txt(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next);
const void *lv_font_get_bitmap_fmt_txt(lv_font_glyph_dsc_t *dsc, lv_draw_buf_t *buf);
bool lv_font_get_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next);

/* Test hooks, defined in lvgl_fake.c. */
lv_obj_t *lvgl_fake_canvas(int w, int h);
int lvgl_fake_invalidations(void);
void lvgl_fake_reset_invalidations(void);
lv_area_t lvgl_fake_union(void);
/* The areas invalidated since the last reset, in order (at most the first 64:
 * check lvgl_fake_invalidations() for more). */
int lvgl_fake_areas(const lv_area_t **areas);
