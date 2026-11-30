/*
 * OpenBot's home field as a face: the drifting gradient and three rings of
 * dots from behind OpenBot's empty chat, centred on the panel. Drawn by
 * obk_home_raster.c; this file is the glue the web's home-field.tsx is there:
 * the clock, the intro, the energy and the rings' turning.
 *
 * THE CLOCK starts at 7, as the web's does, on every activation, and holds
 * while the session is frozen. Its step is capped at 0.1 s, not the web's
 * 0.05: the web draws at 60 Hz, so its cap never binds in steady state, but
 * at the puck's 15-25 fps 0.05 would slow every motion by up to a quarter.
 *
 * THE INTRO (uIntro, 0 to 1 over 1.3 s): the field fades and grows in, then
 * each ring draws itself from the top round both sides, inner ring first. It
 * plays when the face appears (boot or a face switch) and, with
 * CONFIG_OPENBOT_HOME_INTRO_ON_SESSION, again when a voice session starts, so
 * connecting looks like the web's first view.
 *
 * ENERGY. The web lights the field while someone types (1), a little while
 * the box is focused (0.3), not at all otherwise (0), eased at
 * energy += (wanted - energy)(1 - e^(-5 dt)). Here:
 *   no session (stopped, or the session failed) ........ 0
 *   connecting (CONNECTING, BUFFERING) ................. 0
 *   a session up and between turns ..................... 0.3
 *   LISTENING or SPEAKING .............................. 0.3 + 0.7 v
 * where v is the live voice level, ctx->amp over what a full voice reaches on
 * that path (VOICE_FULL_*), capped at 1.
 *
 * Two eased copies of it. The rings' (their radius and the dots' alpha, which
 * is what reads as following the voice) rises at CONFIG_OPENBOT_HOME_ATTACK_HZ
 * (default 20/s: 1 - e^(-20/15) = 74 % of a step in one 15 fps frame, on top
 * of ui.c's own 45 ms attack on amp) and falls at the web's 5/s. The
 * gradient's, and the rings' rotation speed, take the web's 5/s both ways: the
 * gradient is redrawn a stripe at a time and a slower glow keeps that cheap,
 * and ui_face.h's rule is that amplitude drives depth, never tempo.
 *
 * THE ROTATION is integrated, dir speed (1 + 1.2 energy) dt, from the shader's
 * own angle at t = 7. The shader writes it as dir t speed (1 + 1.2 energy),
 * which at a constant energy is the same thing; when energy moves, the
 * shader's version swings every ring by t * 1.2 * speed * delta-energy at once
 * -- tens of radians after a few minutes -- which a voice moving energy
 * several times a second would turn into a spin.
 */

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "obk_home_raster.h"
#include "ui_face.h"

#define CLOCK_START_S 7.0
#define DT_CAP_S 0.1f
#define INTRO_S 1.3f
#define EASE_HZ 5.0f

/* What ctx->amp reaches for a full voice on each path: the high-water marks
 * ui.c's telemetry recorded on this board (pk=mic/agent 0.43/0.68 and
 * 0.52/0.77 over the T0b and O1 soaks), rounded down so a normal voice gets
 * to 1. */
#define VOICE_FULL_MIC 0.45f
#define VOICE_FULL_AGENT 0.7f

#define ENERGY_READY 0.3f

/* Statics are a few dozen bytes; the field's buffers live in PSRAM. */
static lv_obj_t *s_canvas;
static int64_t s_t0_us;      /* clock origin; 0 = stamp on the next frame */
static int64_t s_hold_us;    /* frozen since */
static int64_t s_last_us;    /* clock at the last frame */
static float s_intro;
static float s_e_ring, s_e_glow;
static bool s_was_stopped;
static bool s_drawn;         /* a frame is on the canvas since activation */
static obk_home_rot_t s_rot[OBK_HOME_RINGS];

#if CONFIG_OPENBOT_HOME_PHASE_TIMING
static uint32_t s_acc_field, s_acc_glow, s_acc_dots, s_acc_total;
static uint32_t s_acc_glow_px, s_acc_dot_px, s_acc_inv_px, s_acc_areas, s_acc_n;
static uint32_t s_acc_build, s_acc_erase, s_acc_blend, s_acc_erase_px;
#endif

static esp_err_t init(lv_obj_t *canvas)
{
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (buf == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const obk_home_cfg_t cfg = {
        .r_px = CONFIG_OPENBOT_HOME_R_PX,
        .dot_scale_pct = CONFIG_OPENBOT_HOME_DOT_SCALE_PCT,
        .glow_gain_pct = CONFIG_OPENBOT_HOME_GLOW_GAIN_PCT,
        .ring_gain_pct = CONFIG_OPENBOT_HOME_RING_GAIN_PCT,
#if CONFIG_OPENBOT_HOME_GLOW
        .glow = true,
        .stripes = CONFIG_OPENBOT_HOME_GLOW_STRIPES,
#else
        .glow = false,
        .stripes = 1,
#endif
    };
    esp_err_t err = obk_home_init((int)buf->header.w, (int)buf->header.h, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    s_canvas = canvas;
    return ESP_OK;
}

static void restart_intro(void)
{
    s_intro = 0.0f;
}

static void activate(void)
{
    obk_home_clear(s_canvas);
    s_t0_us = 0; /* stamped on the next frame, which is the first one drawn */
    s_hold_us = 0;
    s_last_us = 0;
    s_e_ring = s_e_glow = 0.0f;
    s_was_stopped = true;
    s_drawn = false;
    restart_intro();
    obk_home_rot_set(s_rot, CLOCK_START_S, 0.0f);
}

static float voice_level(const ui_render_ctx_t *ctx)
{
    const float full = ctx->source == UI_SRC_AGENT ? VOICE_FULL_AGENT : VOICE_FULL_MIC;
    const float v = ctx->amp / full;
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

static float wanted_energy(const ui_render_ctx_t *ctx)
{
    if (ctx->stopped || ctx->frozen) {
        return 0.0f;
    }
    switch (ctx->behaviour) {
    case UI_BEHAVIOUR_DISCONNECTED:
    case UI_BEHAVIOUR_CONNECTING:
    case UI_BEHAVIOUR_BUFFERING:
        return 0.0f;
    case UI_BEHAVIOUR_LISTENING:
    case UI_BEHAVIOUR_SPEAKING:
        return ENERGY_READY + (1.0f - ENERGY_READY) * voice_level(ctx);
    default:
        return ENERGY_READY;
    }
}

static inline float ease(float cur, float want, float hz, float dt)
{
    return cur + (want - cur) * (1.0f - expf(-hz * dt));
}

static void render(const ui_render_ctx_t *ctx)
{
    if (s_t0_us == 0) {
        s_t0_us = ctx->now_us;
    }
    /* A frozen session holds the clock and, once a frame is up, draws nothing
     * new; resuming picks up where it stopped. */
    if (ctx->frozen) {
        if (s_hold_us == 0) {
            s_hold_us = ctx->now_us;
        }
        if (s_drawn) {
            return;
        }
    } else if (s_hold_us != 0) {
        s_t0_us += ctx->now_us - s_hold_us;
        s_hold_us = 0;
    }
    const int64_t clock_us = (s_hold_us != 0 ? s_hold_us : ctx->now_us) - s_t0_us;
    int64_t d_us = clock_us - s_last_us;
    s_last_us = clock_us;
    d_us = d_us < 0 ? 0 : d_us;
    float dt = (float)d_us * 1e-6f;
    dt = dt > DT_CAP_S ? DT_CAP_S : dt;

#if CONFIG_OPENBOT_HOME_INTRO_ON_SESSION
    if (s_was_stopped && !ctx->stopped) {
        restart_intro();
    }
#endif
    s_was_stopped = ctx->stopped;
    s_intro += dt / INTRO_S;
    s_intro = s_intro > 1.0f ? 1.0f : s_intro;

    const float want = wanted_energy(ctx);
    s_e_ring = ease(s_e_ring, want, want > s_e_ring ? (float)CONFIG_OPENBOT_HOME_ATTACK_HZ : EASE_HZ, dt);
    s_e_glow = ease(s_e_glow, want, EASE_HZ, dt);
    obk_home_rot_advance(s_rot, s_e_glow, dt);

    obk_home_frame_t f = {
        .t = CLOCK_START_S + (double)clock_us * 1e-6,
        .e_glow = s_e_glow,
        .e_ring = s_e_ring,
        .intro = s_intro,
    };
    memcpy(f.rot, s_rot, sizeof s_rot);

#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    const int64_t t_start = esp_timer_get_time();
#endif
    obk_home_draw(ctx->canvas, &f);
    s_drawn = true;
#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    obk_home_stats_t st;
    obk_home_last_stats(&st);
    s_acc_total += (uint32_t)(esp_timer_get_time() - t_start);
    s_acc_field += st.field_us;
    s_acc_glow += st.glow_us;
    s_acc_dots += st.dots_us;
    s_acc_glow_px += st.glow_px;
    s_acc_dot_px += st.dot_px;
    s_acc_inv_px += st.inv_px;
    s_acc_areas += st.areas;
    s_acc_build += st.build_us;
    s_acc_erase += st.erase_us;
    s_acc_blend += st.blend_us;
    s_acc_erase_px += st.erase_px;
    if (++s_acc_n >= 60) {
        /* New fields go on the end: what parses the older line still does.
         * build, erase and blend split dots. */
        ESP_LOGI("face_obk_home",
                 "EVT obkhome phase field=%u glow=%u dots=%u total=%u glow_px=%u dot_px=%u inv_px=%u areas=%u "
                 "e=%.2f/%.2f build=%u erase=%u blend=%u erase_px=%u",
                 (unsigned)(s_acc_field / s_acc_n), (unsigned)(s_acc_glow / s_acc_n),
                 (unsigned)(s_acc_dots / s_acc_n), (unsigned)(s_acc_total / s_acc_n),
                 (unsigned)(s_acc_glow_px / s_acc_n), (unsigned)(s_acc_dot_px / s_acc_n),
                 (unsigned)(s_acc_inv_px / s_acc_n), (unsigned)(s_acc_areas / s_acc_n), (double)s_e_ring,
                 (double)s_e_glow, (unsigned)(s_acc_build / s_acc_n), (unsigned)(s_acc_erase / s_acc_n),
                 (unsigned)(s_acc_blend / s_acc_n), (unsigned)(s_acc_erase_px / s_acc_n));
        s_acc_field = s_acc_glow = s_acc_dots = s_acc_total = 0;
        s_acc_glow_px = s_acc_dot_px = s_acc_inv_px = s_acc_areas = s_acc_n = 0;
        s_acc_build = s_acc_erase = s_acc_blend = s_acc_erase_px = 0;
    }
#endif
}

const ui_face_t ui_face_obk_home = {
    .name = "openbot_home",
    .init = init,
    .activate = activate,
    .feed_pcm = NULL, /* levels are enough */
    .render = render,
};
