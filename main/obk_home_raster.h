/*
 * OpenBot's home field on the puck: the gradient and the three rings of dots
 * that OpenBot's web app draws behind an empty chat (HOME_FIELD_FRAGMENT in
 * OpenBot's app/src/lib/home-field.ts), centred on the panel.
 *
 * The gradient is evaluated on an 8 px grid and stretched; each band keeps the
 * grid it was last drawn from, so a dot can be erased by stretching the grid
 * again under it. It is refreshed a stripe at a time. The dots are drawn as
 * antialiased sprites over it, from tables, and only the boxes they touched
 * are invalidated. See obk_home_raster.c.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#define OBK_HOME_RINGS 3

typedef struct {
    int r_px;          /* R at rest: the shader's 0.3 * box width, panel pixels */
    int dot_scale_pct; /* dot size and soft edge, percent of the web's proportion */
    int glow_gain_pct; /* gradient alpha, percent of the web's */
    int ring_gain_pct; /* dot alpha, percent of the web's */
    bool glow;         /* false draws the rings alone, on black */
    int stripes;       /* the gradient is refreshed over this many frames */
} obk_home_cfg_t;

/* A ring's rotation, (cells + frac) * 2 pi / n radians. The whole cells are the
 * dots' identities (the shader's idx), so they are counted, never wrapped. */
typedef struct {
    int32_t cells;
    float frac; /* [0, 1) */
} obk_home_rot_t;

typedef struct {
    double t;      /* the shader's uTime, seconds (blob drift and twinkle) */
    float e_glow;  /* energy the gradient is drawn at */
    float e_ring;  /* energy the rings' radius and alpha are drawn at */
    float intro;   /* uIntro, 0..1 */
    obk_home_rot_t rot[OBK_HOME_RINGS];
} obk_home_frame_t;

typedef struct {
    uint32_t field_us, glow_us, dots_us; /* low-res grid, stretch, sprites */
    uint32_t glow_px, dot_px;            /* pixels written by each */
    uint32_t inv_px, areas;              /* invalidated */
    /* dots_us split: the sprite list, erasing last frame's dots, drawing */
    uint32_t build_us, erase_us, blend_us;
    uint32_t erase_px; /* pixels restored to the gradient (or black) */
} obk_home_stats_t;

/* The shader's rotation at time t and a constant energy e: dir t speed (1 + 1.2 e). */
void obk_home_rot_set(obk_home_rot_t rot[OBK_HOME_RINGS], double t, float e);

/* Turn each ring by dt seconds at energy e: the speed the shader gives e, integrated. */
void obk_home_rot_advance(obk_home_rot_t rot[OBK_HOME_RINGS], float e, float dt);

/* Allocate (PSRAM, once) and build the tables for a w x h panel. */
esp_err_t obk_home_init(int w, int h, const obk_home_cfg_t *cfg);

/*
 * Compose one frame into px (RGB565, stride in pixels) and list the boxes it
 * changed in areas[], returning how many (at most max_areas; a frame that
 * would need more lists the whole panel once). The first frame after
 * obk_home_restart() redraws and lists everything.
 */
int obk_home_compose(uint16_t *px, int32_t stride_px, const obk_home_frame_t *f,
                     lv_area_t *areas, int max_areas);

/* obk_home_compose into the canvas, and invalidate what changed. */
void obk_home_draw(lv_obj_t *canvas, const obk_home_frame_t *f);

/* Forget what is on screen: the next frame is drawn whole. */
void obk_home_restart(void);

/* Black the canvas, invalidate it, and restart. */
void obk_home_clear(lv_obj_t *canvas);

void obk_home_last_stats(obk_home_stats_t *s);

#ifdef OBK_HOST_TEST
/* The gradient alone as it stands on the canvas, each band from the grid it was
 * last drawn from, black off the glass (NULL with the glow off). */
const uint16_t *obk_home_test_glow(void);
/* The frame obk_home_draw last drew, and how many it has drawn. */
const obk_home_frame_t *obk_home_test_last(uint32_t *draws);
/* Draw the last frame's dots again, over whatever px holds, and nothing else. */
void obk_home_test_redots(uint16_t *px, int32_t stride_px, const obk_home_frame_t *f);
#endif
