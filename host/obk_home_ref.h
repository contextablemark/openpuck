/*
 * Float reference for OpenBot's home field: a per-pixel C port of
 * HOME_FIELD_FRAGMENT (OpenBot app/src/lib/home-field.ts). Host only; it is
 * what main/obk_home_raster.c is checked against, and what is compared by eye
 * with the web.
 */
#pragma once

typedef struct {
    int w, h;          /* canvas, device pixels */
    float cx, cy;      /* the box's centre, GL pixels (y from the bottom) */
    float r0;          /* 0.3 * box width, device pixels (R before energy and intro) */
    float dot_s;       /* the shader's uDpr in the dot size; the puck uses r0 / 200 * scale */
    double t;          /* uTime, seconds (the web starts it at 7) */
    float e_glow;      /* uEnergy as the gradient sees it */
    float e_ring;      /* uEnergy as the rings' radius and alpha see it */
    float intro;       /* uIntro, 0..1 */
    int rot_given;     /* 0: rot from the shader, dir t speed (1 + 1.2 e_ring); 1: rot[] */
    double rot[3];     /* ring rotation, radians, when rot_given */
    float glow_gain;   /* multiplies the gradient's alpha (1 is the web) */
    float ring_gain;   /* multiplies each dot's alpha (1 is the web) */
    int glow;          /* 0 draws the rings alone */
    int grain;         /* add the shader's grain */
    float ring_dx, ring_dy; /* the rings' (and spectrum ring's) centre, device pixels right of and
                             * below cx, cy: the idle clock's drift (obk_home_frame_t's ox, oy) */
} ref_params_t;

/* The shader's hash, fract(sin(n * 12.9898) * 43758.5453), as a GPU with an
 * accurate sin evaluates it: the argument and the product rounded to float. */
float ref_hash(float n);

/* The ring k rotation the shader uses at time t and energy e, radians. */
double ref_rot(int k, double t, float e);

/* One pixel at GL pixel centre (gx, gy): premultiplied RGB and alpha, 0..1. */
void ref_shade(const ref_params_t *p, float gx, float gy, float out[4]);

/* Every pixel, top row first, 4 floats each (premultiplied RGBA). */
void ref_render(const ref_params_t *p, float *rgba);

/* The puck's spectrum ring (main/obk_home_raster.h's obk_home_spec_t), not
 * the web's: 48 spokes round 0.6 R of up to three dots pointing in, with the
 * rings' dot profile and palette. */
typedef struct {
    float gain;           /* multiplies every dot's alpha; 0 = none */
    float low, mid, high; /* band levels, 0..1 */
    float v;              /* voice level, 0..1 */
    float t;              /* the flicker's clock, seconds */
    float rot;            /* the ring's turn, radians */
} ref_spec_t;

/* Its dots, in order, each laid over rgba (as ref_render writes it) with the
 * rings' R (p->r0, e_ring, intro) and dot size (p->dot_s), at the centre
 * p->cx, p->cy. Returns how many dots it drew. */
int ref_spectrum(const ref_params_t *p, const ref_spec_t *sp, float *rgba);
