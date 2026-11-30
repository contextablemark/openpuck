/*
 * The OpenBot orb model: the six AI states, their presets, and the low-res
 * colour field the raster draws from.
 *
 * Pure C apart from esp_err_t and ui.h's behaviour enum, so it compiles on the
 * host against stubs. Presets are the web's, ai-core.tsx:87-177.
 *
 * MAPPING from the puck's behaviour to an AI state (obk_state_for):
 *   LISTENING                          -> listening
 *   SPEAKING                           -> streaming
 *   THINKING                           -> thinking
 *   CONNECTING / BUFFERING / INITIALIZING
 *                                      -> thinking, with speed x0.6 / x0.8 / x1.0
 *   IDLE                               -> idle
 *   DISCONNECTED, or stopped           -> idle at glow 0.08
 *   frozen                             -> error, and it wins over everything
 * "done" is never derived here: M2's callback and the display test set it.
 * obk_preset_for applies the connect-rung speed scale and the stopped glow on
 * top of the preset of obk_state_for.
 *
 * DELIBERATE DEVIATION from the web: the web snaps most preset fields when the
 * state changes. The puck blends them over OBK_BLEND_MS (280 ms), because a snap
 * on a 466 px panel reads as a glitch (obk_preset_blend).
 *
 * COLOUR follows the web's filter chain in CSS order, clamping after every
 * step as CSS does, at low res (obk_field_render):
 *   mesh -> blur -> contrast(C) -> clamp -> saturate(1.4) -> clamp
 * and then the per-state wrapper filter saturate(S) hue-rotate(H), which on the
 * web wraps the whole orb (dots, sheen and rim included). Where the wrapper is
 * applied is the Kconfig choice OPENBOT_ORB_TINT_*:
 *   LOWRES    here, on the field, each step clamped. Free, but the dots' 2C
 *             contrast (obk_orb_raster.c) then re-saturates the tint: thinking
 *             reads deep blue and error saturated cyan.
 *   PERPIXEL  in the raster, per pixel after dots, sheen and rim -- the web's
 *             order. Only in frames where the wrapper is not the identity.
 * C = max(0.008 D, 1.5) is obk_orb_contrast(D), shared with the raster.
 */
#pragma once

#include <stdbool.h>

#include "sdkconfig.h"

#include "esp_err.h"
#include "ui.h"
#include "obk_palette.h"

/* 1 when the raster applies the wrapper filter per pixel (OPENBOT_ORB_TINT_PERPIXEL),
 * 0 when obk_field_render applies it at low res (OPENBOT_ORB_TINT_LOWRES). */
#if defined(CONFIG_OPENBOT_ORB_TINT_PERPIXEL) && CONFIG_OPENBOT_ORB_TINT_PERPIXEL
#define OBK_TINT_PERPIXEL 1
#else
#define OBK_TINT_PERPIXEL 0
#endif

typedef enum {
    OBK_AI_IDLE,
    OBK_AI_LISTENING,
    OBK_AI_THINKING,
    OBK_AI_STREAMING,
    OBK_AI_DONE,
    OBK_AI_ERROR,
} obk_ai_state_t;

typedef struct {
    float glow, hue_deg, sat, scale, speed, reactivity;
    bool breathe;
} obk_ai_preset_t; /* ai-core.tsx:87-177 */

const obk_ai_preset_t *obk_ai_preset(obk_ai_state_t s);

obk_ai_state_t obk_state_for(ui_behaviour_t b, bool stopped, bool frozen);

/* Preset of obk_state_for + connect-rung speed scale + stopped glow. */
void obk_preset_for(ui_behaviour_t b, bool stopped, bool frozen, obk_ai_preset_t *out);

/* The web's contrast for an orb of `diameter` px: max(0.008 D, 1.5). */
float obk_orb_contrast(int diameter);

/* n x n x 3 floats; base_t = 7 x n x n baked angles; one PSRAM pool. */
typedef struct {
    int n;
    float contrast; /* obk_orb_contrast(diameter) */
    float *rgb;
    float *scratch;
    float *base_t;
} obk_field_t;

/* An n x n field for an orb `diameter` px across (which sets its contrast). */
esp_err_t obk_field_init(obk_field_t *f, int n, int diameter);

/* Pre-blur composite into f->rgb (the parity entry point). */
void obk_field_mesh(obk_field_t *f, const obk_palette_t *pal, float angle_deg);

/* mesh -> blur -> contrast -> saturate(1.4), and with OPENBOT_ORB_TINT_LOWRES the
 * wrapper saturate(S) -> hue-rotate(H); each step clamped to 0..1, low res. */
void obk_field_render(obk_field_t *f, const obk_palette_t *pal, float angle_deg,
                      const obk_ai_preset_t *p, float amp);

void obk_preset_blend(const obk_ai_preset_t *a, const obk_ai_preset_t *b, float t,
                      obk_ai_preset_t *out);

#define OBK_BLEND_MS 280
