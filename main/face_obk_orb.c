/*
 * The OpenBot orb as a face: a low-res colour field (obk_orb_model.c) upsampled
 * to dots by obk_orb_raster.c.
 *
 * This file is only the glue -- which preset is showing, the crossfade between
 * two of them, and the motion that turns ctx->amp and the band levels into
 * angle, swell and sheen phase.
 */

#include <math.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "obk_orb_model.h"
#include "obk_orb_raster.h"
#include "obk_palette.h"
#include "ui_face.h"

#define TWO_PI_F 6.2831853f
#define PI_F 3.1415927f

/* Hold-time of the breathing and sheen cycles, seconds. */
#define BREATHE_PERIOD_S 5.5f

/* Statics are budgeted at 256 B; the field's buffers live in PSRAM. */
static obk_field_t s_field;
static lv_obj_t *s_canvas;

/* The blend: from -> to over OBK_BLEND_MS; cur is what the frame draws. */
static obk_ai_preset_t s_from, s_to, s_cur;
static int s_key = -1; /* behaviour/stopped/frozen the target was built from */
static int64_t s_blend_start_us;

/* Clock origin, reset on activation; see face_orb.c for why it is not absolute. */
static int64_t s_t0_us;
static int64_t s_hold_us;
static float s_last_t;
static float s_angle_deg;
static unsigned s_frames_since_field;

#if CONFIG_OPENBOT_ORB_PHASE_TIMING
static uint32_t s_acc_field_us, s_acc_compose_us, s_acc_px, s_acc_bands, s_acc_n;
#endif

static esp_err_t init(lv_obj_t *canvas)
{
    esp_err_t err = obk_field_init(&s_field, CONFIG_OPENBOT_ORB_LOWRES);
    if (err != ESP_OK) {
        return err;
    }
    err = obk_raster_init(CONFIG_OPENBOT_ORB_DIAMETER, CONFIG_OPENBOT_ORB_LOWRES,
                          CONFIG_OPENBOT_ORB_DOT_PITCH_Q8);
    if (err != ESP_OK) {
        return err;
    }
    obk_raster_set_palette(obk_palette_for_seed(CONFIG_OPENBOT_ORB_SEED));
    s_canvas = canvas;
    return ESP_OK;
}

static void activate(void)
{
    obk_raster_clear(s_canvas);
    s_t0_us = 0; /* stamped on the next frame, which is the first one drawn */
    s_hold_us = 0;
    s_last_t = 0.0f;
    s_key = -1;
    s_blend_start_us = 0;
    s_frames_since_field = CONFIG_OPENBOT_ORB_FIELD_EVERY_N; /* render at once */
}

static void render(const ui_render_ctx_t *ctx)
{
    if (s_t0_us == 0) {
        s_t0_us = ctx->now_us;
    }

    /* A frozen session holds the clock, not the drawing: resuming picks up
     * mid-gesture. */
    if (ctx->frozen) {
        if (s_hold_us == 0) {
            s_hold_us = ctx->now_us;
        }
    } else if (s_hold_us != 0) {
        s_t0_us += ctx->now_us - s_hold_us;
        s_hold_us = 0;
    }
    const int64_t at_us = (s_hold_us != 0) ? s_hold_us : ctx->now_us;
    const float t = (float)((double)(at_us - s_t0_us) / 1000000.0);
    float dt = t - s_last_t;
    s_last_t = t;
    if (dt < 0.0f) {
        dt = 0.0f;
    }

    /* Target preset; a change blends from what is showing now. */
    const int key = ((int)ctx->behaviour << 2) | (ctx->stopped ? 2 : 0) | (ctx->frozen ? 1 : 0);
    if (key != s_key) {
        obk_ai_preset_t target;
        obk_preset_for(ctx->behaviour, ctx->stopped, ctx->frozen, &target);
        if (s_key < 0) {
            s_cur = s_from = s_to = target; /* first frame: no blend */
            s_blend_start_us = ctx->now_us - (int64_t)OBK_BLEND_MS * 1000;
        } else {
            s_from = s_cur;
            s_to = target;
            s_blend_start_us = ctx->now_us;
        }
        s_key = key;
    }
    float mix = (float)(ctx->now_us - s_blend_start_us) / 1000.0f / (float)OBK_BLEND_MS;
    if (mix >= 1.0f) {
        s_cur = s_to;
    } else {
        obk_preset_blend(&s_from, &s_to, mix < 0.0f ? 0.0f : mix, &s_cur);
    }

    /* Motion. Amplitude scales depth, never tempo: speed comes from the preset. */
    const float amp = ctx->amp;
    const float speed = s_cur.speed;
    s_angle_deg += 360.0f * dt / (20.0f / speed);
    s_angle_deg = fmodf(s_angle_deg, 360.0f);
    const float draw_angle = s_angle_deg + ctx->band_mid * 12.0f;

    obk_ai_preset_t draw = s_cur;
    draw.scale = s_cur.scale + ctx->band_low * 0.05f;
    if (s_cur.breathe) {
        draw.scale *= 1.0f + 0.035f * (0.5f - 0.5f * cosf(TWO_PI_F * t / BREATHE_PERIOD_S));
    }

    const float drift_s = 12.0f / (1.0f + speed) * 2.0f;
    float u = fmodf(t / drift_s, 2.0f);
    u = u > 1.0f ? 2.0f - u : u;
    const float phase = 0.5f - 0.5f * cosf(PI_F * u);

#if CONFIG_OPENBOT_ORB_PHASE_TIMING
    const int64_t t_field = esp_timer_get_time();
#endif
    if (++s_frames_since_field >= CONFIG_OPENBOT_ORB_FIELD_EVERY_N) {
        s_frames_since_field = 0;
        obk_field_render(&s_field, obk_palette_for_seed(CONFIG_OPENBOT_ORB_SEED), draw_angle,
                         &s_cur, amp);
    }
#if CONFIG_OPENBOT_ORB_PHASE_TIMING
    const int64_t t_compose = esp_timer_get_time();
#endif
    obk_raster_draw(ctx->canvas, &s_field, &draw, phase, amp);
#if CONFIG_OPENBOT_ORB_PHASE_TIMING
    const int64_t t_end = esp_timer_get_time();
    uint32_t px, bands;
    obk_raster_last_stats(&px, &bands);
    s_acc_field_us += (uint32_t)(t_compose - t_field);
    s_acc_compose_us += (uint32_t)(t_end - t_compose);
    s_acc_px += px;
    s_acc_bands += bands;
    if (++s_acc_n >= 60) {
        ESP_LOGI("face_obk_orb", "EVT obkorb phase field=%u compose=%u px=%u bands=%u",
                 (unsigned)(s_acc_field_us / s_acc_n), (unsigned)(s_acc_compose_us / s_acc_n),
                 (unsigned)(s_acc_px / s_acc_n), (unsigned)(s_acc_bands / s_acc_n));
        s_acc_field_us = s_acc_compose_us = s_acc_px = s_acc_bands = s_acc_n = 0;
    }
#endif
}

const ui_face_t ui_face_obk_orb = {
    .name = "openbot",
    .init = init,
    .activate = activate,
    .feed_pcm = NULL,
    .render = render,
};
