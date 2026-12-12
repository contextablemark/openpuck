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
 * The idle clock's step is capped at twice its frame period instead
 * (IDLE_DT_CAP_S), so at any CONFIG_OPENBOT_HOME_IDLE_FRAME_MS, and through
 * a frame's jitter, the rings turn and the fade runs in real time; only a
 * stall is slowed.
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
 *
 * WHILE THE USER SPEAKS (LISTENING; CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM) a
 * spectrum ring rises inside the rings: 48 spokes of up to three dots round
 * 0.6 R pointing in, low band at the bottom, high at the top, each flickering
 * at its own constant tempo (obk_home_raster.h's obk_home_spec_t). It fades
 * in over SPEC_IN_S and out over SPEC_OUT_S -- quick, never a pop -- and at
 * 0 it is not drawn at all, so every other state costs what it did.
 *
 * WHILE THE PUCK SPEAKS (CONFIG_OPENBOT_HOME_SPEAK_CAPTION) one line of its
 * reply sits in the centre, in step with the speaker (obk_home_caption.c).
 * The two never share the centre: the spectrum ring waits for the caption to
 * be gone, the caption for the spectrum ring to have faded, and listening
 * takes the caption off at once.
 *
 * ASLEEP (CONFIG_OPENBOT_HOME_IDLE_CLOCK) ui.c's clock screen calls
 * obk_home_idle_frame() in place of the stock orb clock's painter, and this
 * draws the idle clock (obk_home_idle.h): the same rings, carrying on with
 * the same clock, rotation and energy (which eases to 0: the idle clock
 * follows no voice, even swiped up over a live session), at
 * CONFIG_OPENBOT_HOME_IDLE_GAIN_PCT of their alpha, their centre
 * drifting round the stock clock's 3 px Lissajous against burn-in, and the
 * time in the middle, in the caption's colour; of the stock status row only
 * a low-battery mark, while the battery is low and not charging. No spectrum
 * ring, no caption.
 * Coming straight from the face it fades over IDLE_FADE_S, the rings dimming
 * as the time comes up; from anything else (the stopwatch, a ring) it starts
 * dim (from CONFIG_OPENBOT_HOME_STOPWATCH's stopwatch, see below, without a
 * clear). The canvas is cleared once on the way in (whatever ui.c's overlays
 * left on it goes) and once on the way out, and the first frame each way is
 * drawn whole. The idle clock shows while the puck sleeps, the session
 * stopped, and whenever the clock is swiped up, over a live session too.
 * Waking into a session plays the intro as it always has, the face's own
 * stopped-to-live edge restarting it; back from a clock swiped up over a live
 * session there is no such edge and no intro, the face's first frame simply
 * drawn whole.
 *
 * THE STOPWATCH (CONFIG_OPENBOT_HOME_STOPWATCH): ui.c's stopwatch screen
 * calls obk_home_sw_frame() in place of the stock painter, and this draws the
 * same rings with the stopwatch's centre and buttons (obk_home_idle.c's text
 * layer). Running, the rings turn at a session's speed, at full brightness,
 * and the rings' energy beats each second: 0.3 + 0.7 e^(-a / SW_BEAT_TAU_S),
 * a the wall time since the frame on which the second turned over (so every
 * beat is as strong wherever it falls between frames), eased at the attack
 * rate both ways so a beat settles in about 0.25 s. Paused or ready, the turning and the dim ease
 * (SW_EASE_HZ) to a stop at the idle clock's dim, and the face's clock is
 * held as the rings stop, so a stopwatch left paused for hours hands the face
 * back where it was. No voice drives it, and of the status row only the idle
 * clock's low-battery mark is kept. Between the idle clock and the stopwatch
 * the rings carry on, no clear either way; from anything else it is drawn
 * whole, and so is the face after it. With rings too small to leave the
 * buttons clear (obk_home_sw_fits()) it declines and the stock stopwatch
 * draws.
 */

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "obk_home_raster.h"
#include "ui_face.h"
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
#include "obk_home_caption.h"
#endif
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
#include "obk_home_idle.h"
#endif
#if CONFIG_OPENBOT_HOME_STOPWATCH
#include "ui_panel.h"
#endif
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION || CONFIG_OPENBOT_HOME_IDLE_CLOCK
#include "ui_tone.h"

/* The caption, and the idle clock's time, take the status word's ink (the
 * user's colour, lifted to stay readable, as "ready" is drawn), then
 * CAPTION_WHITE_PCT of the way to white. */
static uint32_t caption_ink(uint32_t tint)
{
    static uint32_t s_tint = 0xFFFFFFFFu, s_ink;
    if (tint != s_tint) {
        const uint32_t ink = ui_tone_ink(tint & 0xFFFFFFu);
        const uint32_t w = CONFIG_OPENBOT_HOME_CAPTION_WHITE_PCT;
        uint32_t out = 0;
        for (int s = 16; s >= 0; s -= 8) {
            const uint32_t c = (ink >> s) & 0xFF;
            out |= (c + ((255 - c) * w + 50) / 100) << s;
        }
        s_tint = tint;
        s_ink = out;
    }
    return s_ink;
}
#endif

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

/* The spectrum ring's fades, and its slow turn (radians a second). */
#define SPEC_IN_S 0.2f
#define SPEC_OUT_S 0.25f
#define SPEC_TURN 0.04f

#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
/* Falling asleep: the rings dim and the time comes up over this long. */
#define IDLE_FADE_S 1.5f
/* The idle clock's step at most: twice its frame period, so a late frame
 * keeps the rings and the fade in real time (DT_CAP_S would slow them once the
 * period passes 100 ms, and through jitter at 100 ms itself). Over a live
 * session ui.c keeps the stock 200 ms (SLEEP_FRAME_MS), so never below
 * twice that. */
#define IDLE_PERIOD_MS (CONFIG_OPENBOT_HOME_IDLE_FRAME_MS > 200 ? CONFIG_OPENBOT_HOME_IDLE_FRAME_MS : 200)
#define IDLE_DT_CAP_S (2.0f * (float)IDLE_PERIOD_MS / 1000.0f)
/* How much of the rings' alpha the idle clock takes away, once faded. */
#define IDLE_DIM (1.0f - CONFIG_OPENBOT_HOME_IDLE_GAIN_PCT / 100.0f)
/* The stock clock's burn-in drift (ui_clock.c): a 3 px Lissajous, 17 minutes
 * across and 23 down. The rings take the fraction, the time whole pixels. */
#define DRIFT_PX (3.0f * (float)PANEL_SIZE / 466.0f)
#define DRIFT_X_MS (17u * 60u * 1000u)
#define DRIFT_Y_MS (23u * 60u * 1000u)
#endif

#if CONFIG_OPENBOT_HOME_STOPWATCH
/* The stopwatch's rings: how fast they come to rest or start, and dim or
 * brighten (about half a second either way), and the beat: energy wanted
 * 0.3 + 0.7 e^(-p / BEAT_TAU_S), p the seconds since the stopwatch's last
 * whole second. */
#define SW_EASE_HZ 6.0f
#define SW_BEAT_TAU_S 0.08f
#endif

/* Statics are a few dozen bytes; the field's buffers live in PSRAM. */
static lv_obj_t *s_canvas;
static int64_t s_t0_us;      /* clock origin; 0 = stamp on the next frame */
static int64_t s_hold_us;    /* frozen since */
static int64_t s_last_us;    /* clock at the last frame */
static float s_intro;
static float s_e_ring, s_e_glow;
static bool s_was_stopped;
static bool s_drawn;         /* a frame is on the canvas since activation */
static bool s_canvas_back;   /* the canvas was blacked and handed back: draw it whole */
static obk_home_rot_t s_rot[OBK_HOME_RINGS];
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
static float s_spec;         /* the spectrum ring's fade, 0..1 */
static float s_spec_t;       /* its flicker clock, from when it last rose from 0 */
static float s_spec_rot;
static obk_home_spec_t s_spec_lv; /* the levels it shows: held from listening while it fades out */
#endif

#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
static bool s_idle;          /* the idle clock owns the canvas */
static bool s_idle_enter;    /* its next frame starts afresh (ui.c's owner hook, a face switch) */
static bool s_idle_fade;     /* and fades in, coming straight from the face */
static float s_idle_k;       /* the fade, 0..1 */
static int64_t s_wall_us;    /* the frame clock the face last saw, for the idle clock's 32-bit ms */
static uint32_t s_idle_log_mm = UINT32_MAX;
#endif

#if CONFIG_OPENBOT_HOME_STOPWATCH
static bool s_sw;            /* the stopwatch owns the canvas */
static bool s_sw_enter;      /* its next frame starts afresh (ui.c's owner hook) */
static float s_sw_run;       /* the rings' motion: 0 at rest, 1 running */
static float s_sw_dim;       /* the dim it last drew at */
static bool s_idle_after_sw; /* the idle clock took over from it: its rings ease from s_sw_dim */
static uint32_t s_sw_beat_s = UINT32_MAX; /* the stopwatch's second last beaten (UINT32_MAX: none) */
static float s_sw_beat_age;               /* wall seconds since that beat */
static float s_idle_dim;     /* the dim the idle clock last drew at */
#endif

#if CONFIG_OPENBOT_HOME_PHASE_TIMING
static uint32_t s_acc_field, s_acc_glow, s_acc_dots, s_acc_total;
static uint32_t s_acc_glow_px, s_acc_dot_px, s_acc_inv_px, s_acc_areas, s_acc_n;
static uint32_t s_acc_build, s_acc_erase, s_acc_blend, s_acc_erase_px;
static uint32_t s_acc_spec_n, s_acc_spec_build, s_acc_spec_us, s_acc_spec_px, s_acc_spec_erase_px;
static uint32_t s_acc_spec_inv, s_acc_spec_areas;
static uint32_t s_acc_cap_us, s_acc_cap_px, s_acc_cap_inv, s_acc_cap_areas;
static uint32_t s_acc_idle_n, s_acc_idle_us, s_acc_idle_px, s_acc_idle_inv;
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
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
        .spectrum = true,
#endif
    };
    esp_err_t err = obk_home_init((int)buf->header.w, (int)buf->header.h, &cfg);
    if (err != ESP_OK) {
        return err;
    }
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    err = obk_home_caption_init((int)buf->header.w, (int)buf->header.h);
    if (err != ESP_OK) {
        return err;
    }
#endif
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
    err = obk_home_idle_text_init((int)buf->header.w, (int)buf->header.h);
    if (err != ESP_OK) {
        return err;
    }
#endif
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
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
    s_spec = s_spec_t = 0.0f;
    s_spec_lv = (obk_home_spec_t){ 0 };
#endif
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    obk_home_caption_activate();
#endif
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
    obk_home_idle_text_reset();
    s_idle = false;
    s_idle_enter = true; /* should the clock be up, its next frame starts afresh, dim */
    s_idle_fade = false;
#if CONFIG_OPENBOT_HOME_STOPWATCH
    s_sw = false;
    s_sw_enter = true;
    s_idle_after_sw = false;
#endif
#endif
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

#if CONFIG_OPENBOT_HOME_PHASE_TIMING
/* One frame's phases into the 60-frame averages, logged as one line. idle:
 * the frame was the idle clock's (no caption; the time's own share instead). */
static void account(int64_t total_us, bool idle)
{
    obk_home_stats_t st;
    obk_home_last_stats(&st);
    s_acc_total += (uint32_t)total_us;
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
    s_acc_spec_n += st.spec_n;
    s_acc_spec_build += st.spec_build_us;
    s_acc_spec_us += st.spec_us;
    s_acc_spec_px += st.spec_px;
    s_acc_spec_erase_px += st.spec_erase_px;
    s_acc_spec_inv += st.spec_inv_px;
    s_acc_spec_areas += st.spec_areas;
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    if (!idle) {
        obk_home_caption_stats_t cs;
        obk_home_caption_last_stats(&cs);
        s_acc_cap_us += cs.us;
        s_acc_cap_px += cs.px;
        s_acc_cap_inv += cs.inv_px;
        s_acc_cap_areas += cs.areas;
    }
#endif
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
    if (idle) {
        obk_home_idle_stats_t is;
        obk_home_idle_text_last_stats(&is);
        s_acc_idle_n++;
        s_acc_idle_us += is.us;
        s_acc_idle_px += is.px;
        s_acc_idle_inv += is.inv_px;
    }
#else
    (void)idle;
#endif
    if (++s_acc_n >= 60) {
        /* New fields go on the end: what parses the older line still does.
         * build, erase and blend split dots. The spectrum ring's share of
         * dots (spec: sprites, list us, erase + draw us, px drawn, px put
         * back, px and areas it added to the invalidation) and the caption's
         * (cap: us outside total, px blended and put back, px and areas
         * invalidated) follow, averaged like the rest; areas to 2 places.
         * Then the idle clock's: how many of the 60 frames were its
         * (idle_n), and its time's share averaged over those (us outside
         * total, px blended and put back, px invalidated). */
        const uint32_t in = s_acc_idle_n ? s_acc_idle_n : 1;
        ESP_LOGI("face_obk_home",
                 "EVT obkhome phase field=%u glow=%u dots=%u total=%u glow_px=%u dot_px=%u inv_px=%u areas=%u "
                 "e=%.2f/%.2f build=%u erase=%u blend=%u erase_px=%u "
                 "spec_n=%u spec_build=%u spec_us=%u spec_px=%u spec_erase_px=%u spec_inv_px=%u spec_areas=%.2f "
                 "cap_us=%u cap_px=%u cap_inv_px=%u cap_areas=%.2f "
                 "idle_n=%u idle_us=%u idle_px=%u idle_inv_px=%u",
                 (unsigned)(s_acc_field / s_acc_n), (unsigned)(s_acc_glow / s_acc_n),
                 (unsigned)(s_acc_dots / s_acc_n), (unsigned)(s_acc_total / s_acc_n),
                 (unsigned)(s_acc_glow_px / s_acc_n), (unsigned)(s_acc_dot_px / s_acc_n),
                 (unsigned)(s_acc_inv_px / s_acc_n), (unsigned)(s_acc_areas / s_acc_n), (double)s_e_ring,
                 (double)s_e_glow, (unsigned)(s_acc_build / s_acc_n), (unsigned)(s_acc_erase / s_acc_n),
                 (unsigned)(s_acc_blend / s_acc_n), (unsigned)(s_acc_erase_px / s_acc_n),
                 (unsigned)(s_acc_spec_n / s_acc_n), (unsigned)(s_acc_spec_build / s_acc_n),
                 (unsigned)(s_acc_spec_us / s_acc_n), (unsigned)(s_acc_spec_px / s_acc_n),
                 (unsigned)(s_acc_spec_erase_px / s_acc_n), (unsigned)(s_acc_spec_inv / s_acc_n),
                 (double)s_acc_spec_areas / s_acc_n, (unsigned)(s_acc_cap_us / s_acc_n),
                 (unsigned)(s_acc_cap_px / s_acc_n), (unsigned)(s_acc_cap_inv / s_acc_n),
                 (double)s_acc_cap_areas / s_acc_n, (unsigned)s_acc_idle_n, (unsigned)(s_acc_idle_us / in),
                 (unsigned)(s_acc_idle_px / in), (unsigned)(s_acc_idle_inv / in));
        s_acc_field = s_acc_glow = s_acc_dots = s_acc_total = 0;
        s_acc_glow_px = s_acc_dot_px = s_acc_inv_px = s_acc_areas = s_acc_n = 0;
        s_acc_build = s_acc_erase = s_acc_blend = s_acc_erase_px = 0;
        s_acc_spec_n = s_acc_spec_build = s_acc_spec_us = s_acc_spec_px = s_acc_spec_erase_px = 0;
        s_acc_spec_inv = s_acc_spec_areas = 0;
        s_acc_cap_us = s_acc_cap_px = s_acc_cap_inv = s_acc_cap_areas = 0;
        s_acc_idle_n = s_acc_idle_us = s_acc_idle_px = s_acc_idle_inv = 0;
    }
}
#endif

static void render(const ui_render_ctx_t *ctx)
{
    /* Back from the idle clock, or from anything else that blacked the canvas
     * (obk_home_canvas_back): what was drawn goes with it, and this frame is
     * drawn whole (even frozen). */
    bool whole = s_canvas_back;
    s_canvas_back = false;
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
    s_wall_us = ctx->now_us;
    whole = whole || s_idle;
    s_idle = false;
#endif
#if CONFIG_OPENBOT_HOME_STOPWATCH
    whole = whole || s_sw;
    s_sw = false;
#endif
    if (whole) {
        obk_home_clear(ctx->canvas);
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
        obk_home_idle_text_reset();
#endif
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
        obk_home_caption_activate();
#endif
        s_drawn = false;
    }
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
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
            obk_home_caption_hide(ctx->canvas);
#endif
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

    const bool live = !ctx->stopped && !ctx->frozen;
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    const bool caption_up = obk_home_caption_up();
#else
    const bool caption_up = false;
#endif
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
    const bool listening = live && ctx->behaviour == UI_BEHAVIOUR_LISTENING && !caption_up;
    s_spec += listening ? dt / SPEC_IN_S : -dt / SPEC_OUT_S;
    s_spec = s_spec < 0.0f ? 0.0f : s_spec > 1.0f ? 1.0f : s_spec;
    if (listening) {
        /* The microphone's levels. Once listening ends ctx carries the other
         * channel's (the agent's, still silent as it starts), so the last
         * ones are held: the ring fades out as it was, not collapsing. */
        s_spec_lv.low = ctx->band_low;
        s_spec_lv.mid = ctx->band_mid;
        s_spec_lv.high = ctx->band_high;
        s_spec_lv.v = voice_level(ctx);
    }
    if (s_spec > 0.0f) {
        s_spec_t += dt;
        s_spec_rot += SPEC_TURN * dt;
        s_spec_rot = s_spec_rot >= 6.2831853f ? s_spec_rot - 6.2831853f : s_spec_rot;
        f.spec = s_spec_lv;
        f.spec.gain = s_spec * s_spec * (3.0f - 2.0f * s_spec);
        f.spec.t = s_spec_t;
        f.spec.rot = s_spec_rot;
    } else {
        s_spec_t = 0.0f;
    }
    const bool spec_up = s_spec > 0.0f;
#else
    const bool spec_up = false;
#endif
    (void)caption_up;
    (void)spec_up;
    (void)live;

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    obk_home_caption_set_ink(caption_ink(ctx->tint_rgb));
    obk_home_caption_before(ctx->canvas, ctx->now_us, dt,
                            live && ctx->behaviour != UI_BEHAVIOUR_LISTENING && !spec_up);
#endif
#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    const int64_t t_start = esp_timer_get_time();
#endif
    obk_home_draw(ctx->canvas, &f);
#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    const int64_t t_drawn = esp_timer_get_time();
#endif
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    obk_home_caption_after(ctx->canvas);
#endif
    s_drawn = true;
#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    account(t_drawn - t_start, false);
#endif
}

void obk_home_canvas_back(void)
{
    s_canvas_back = true;
}

const ui_face_t ui_face_obk_home = {
    .name = "openbot_home",
    .init = init,
    .activate = activate,
    .feed_pcm = NULL, /* levels are enough */
    .render = render,
};

#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
void obk_home_idle_owner(bool up, bool was_taken)
{
    /* Called only when the owner changes, so up is the clock coming up: over
     * the face, or over something that has painted the whole canvas. */
    if (up) {
        s_idle_enter = true;
        s_idle_fade = !was_taken;
    }
}

bool obk_home_idle_frame(const ui_clock_state_t *st)
{
    lv_obj_t *canvas = s_canvas;
    if (canvas == NULL || st == NULL) {
        return false;
    }
    /* st->now_ms is the same frame clock as a render's now_us, in 32-bit ms:
     * carried on from the last frame seen, so it never wraps. */
    const int64_t now_us = s_wall_us + (int64_t)(uint32_t)(st->now_ms - (uint32_t)(s_wall_us / 1000)) * 1000;
    s_wall_us = now_us;
    const int64_t t_frame = esp_timer_get_time();

#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (s_sw) {
        /* From the stopwatch, which drew on these same rings: they carry on,
         * easing from its brightness to the clock's, and the text layer swaps
         * the stopwatch's centre for the time (at once, no fade). */
        s_sw = false;
        s_idle = true;
        s_idle_enter = false;
        s_idle_k = 1.0f;
        s_idle_after_sw = true;
        s_idle_dim = s_sw_dim;
    }
#endif
    if (s_idle_enter || !s_idle) {
        /* Whatever was on the canvas -- the face and ui.c's overlays over it,
         * or a ring -- goes, and this frame is drawn whole. */
        const bool fade = s_idle_enter ? s_idle_fade : true;
#if CONFIG_OPENBOT_HOME_STOPWATCH
        s_idle_after_sw = false;
#endif
        obk_home_clear(canvas);
        obk_home_idle_text_reset();
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
        obk_home_caption_activate();
#endif
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
        s_spec = s_spec_t = 0.0f;
#endif
        s_idle_k = fade ? 0.0f : 1.0f;
        s_idle = true;
        s_idle_enter = false;
    }

    /* The face's clock, carried on; asleep nothing holds it. */
    if (s_t0_us == 0) {
        s_t0_us = now_us;
    }
    if (s_hold_us != 0) {
        s_t0_us += now_us - s_hold_us;
        s_hold_us = 0;
    }
    const int64_t clock_us = now_us - s_t0_us;
    int64_t d_us = clock_us - s_last_us;
    s_last_us = clock_us;
    d_us = d_us < 0 ? 0 : d_us;
    float dt = (float)d_us * 1e-6f;
    dt = dt > IDLE_DT_CAP_S ? IDLE_DT_CAP_S : dt;

    s_intro += dt / INTRO_S;
    s_intro = s_intro > 1.0f ? 1.0f : s_intro;
    s_idle_k += dt / IDLE_FADE_S;
    s_idle_k = s_idle_k > 1.0f ? 1.0f : s_idle_k;
    const float k = s_idle_k * s_idle_k * (3.0f - 2.0f * s_idle_k);
    s_e_ring = ease(s_e_ring, 0.0f, EASE_HZ, dt);
    s_e_glow = ease(s_e_glow, 0.0f, EASE_HZ, dt);
    obk_home_rot_advance(s_rot, s_e_glow, dt);

    const float two_pi = 6.2831853f;
    const float ox = DRIFT_PX * sinf(two_pi * (float)(st->now_ms % DRIFT_X_MS) / (float)DRIFT_X_MS);
    const float oy = DRIFT_PX * sinf(two_pi * (float)(st->now_ms % DRIFT_Y_MS) / (float)DRIFT_Y_MS);
    obk_home_frame_t f = {
        .t = CLOCK_START_S + (double)clock_us * 1e-6,
        .e_glow = s_e_glow,
        .e_ring = s_e_ring,
        .intro = s_intro,
        .dim = k * IDLE_DIM,
        .ox = ox,
        .oy = oy,
    };
    memcpy(f.rot, s_rot, sizeof s_rot);
#if CONFIG_OPENBOT_HOME_STOPWATCH
    if (s_idle_after_sw) {
        s_idle_dim = ease(s_idle_dim, IDLE_DIM, SW_EASE_HZ, dt);
        f.dim = s_idle_dim;
    }
    s_idle_dim = f.dim;
#endif

    const uint32_t tint = st->tint_rgb & 0xFFFFFFu;
    const obk_home_idle_text_t txt = {
        .hh = st->hh,
        .mm = st->mm,
        .h12 = st->h12,
        .next = st->next,
        .ink = caption_ink(tint),
        .hint = ui_tone_grey(tint, UI_HINT_RGB),
        .opa = (uint8_t)(k * 255.0f + 0.5f),
        .dx = (int)lroundf(ox),
        .dy = (int)lroundf(oy),
        /* The stock row's warning alone: low (its red fill) and not charging. */
        .low_pct = st->bat_valid && st->bat_low && !st->bat_charging
                       ? (st->bat_percent < 0 ? 0 : st->bat_percent > 100 ? 100 : st->bat_percent)
                       : -1,
    };
    obk_home_idle_text_before(canvas, &txt);
    const int64_t t_start = esp_timer_get_time();
    obk_home_draw(canvas, &f);
    const int64_t t_drawn = esp_timer_get_time();
    obk_home_idle_text_after(canvas);
    s_drawn = true;
#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    account(t_drawn - t_start, true);
#endif

    /* Once a minute, as the stock clock logs its own: what a frame costs
     * while it sleeps, the rings and the time apart, and the area flushed. */
    if ((uint32_t)st->mm != s_idle_log_mm) {
        s_idle_log_mm = (uint32_t)st->mm;
        obk_home_stats_t hs;
        obk_home_idle_stats_t is;
        obk_home_last_stats(&hs);
        obk_home_idle_text_last_stats(&is);
        ESP_LOGI("face_obk_home", "EVT obkhome idle draw %u us (rings %u text %u) inv_px=%u",
                 (unsigned)(esp_timer_get_time() - t_frame), (unsigned)(t_drawn - t_start), (unsigned)is.us,
                 (unsigned)(hs.inv_px + is.inv_px));
    }
    return true;
}
#endif

#if CONFIG_OPENBOT_HOME_STOPWATCH
void obk_home_sw_owner(bool up, bool clock_up)
{
    /* Called after obk_home_idle_owner, whenever the owner changes. */
    if (up) {
        s_sw_enter = true;
    } else if (!clock_up && (s_idle || s_sw)) {
        /* A panel, a ring or the face took the canvas from the clock or the
         * stopwatch: whichever comes next starts afresh, and the face, if it
         * is next, draws whole. */
        s_idle = false;
        s_sw = false;
        s_canvas_back = true;
    }
}

bool obk_home_sw_frame(const ui_clock_state_t *st, const sw_t *sw, int pressed)
{
    lv_obj_t *canvas = s_canvas;
    if (canvas == NULL || st == NULL || sw == NULL || !obk_home_sw_fits()) {
        return false;
    }
    const int64_t now_us = s_wall_us + (int64_t)(uint32_t)(st->now_ms - (uint32_t)(s_wall_us / 1000)) * 1000;
    s_wall_us = now_us;
    const bool running = sw->state == SW_RUNNING;

    if (s_sw_enter || !s_sw) {
        if (s_idle) {
            /* Over the idle clock: its rings carry on, from its brightness
             * and its motion (they come to rest from there if it is not
             * running). */
            s_sw_dim = s_idle_dim;
            s_sw_run = 1.0f;
        } else {
            /* Over anything else: drawn whole, at the state's brightness. */
            obk_home_clear(canvas);
            obk_home_idle_text_reset();
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
            obk_home_caption_activate();
#endif
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
            s_spec = s_spec_t = 0.0f;
#endif
            s_sw_dim = running ? 0.0f : IDLE_DIM;
            s_sw_run = running ? 1.0f : 0.0f;
        }
        s_idle = false;
        s_idle_after_sw = false;
        s_sw = true;
        s_sw_enter = false;
        /* Already running: the next beat is the next whole second's. */
        s_sw_beat_s = sw_elapsed(sw, st->now_ms) / 1000u;
        s_sw_beat_age = 1.0f;
    }

    /* The face's clock, carried on, but only as far as the rings are moving:
     * at rest it is held, as a frozen session holds it, so a stopwatch left
     * paused for hours hands the face back where it was. */
    if (s_t0_us == 0) {
        s_t0_us = now_us;
    }
    if (s_hold_us != 0) {
        s_t0_us += now_us - s_hold_us;
        s_hold_us = 0;
    }
    int64_t d_us = (now_us - s_t0_us) - s_last_us;
    d_us = d_us < 0 ? 0 : d_us;
    float wall_dt = (float)d_us * 1e-6f;
    wall_dt = wall_dt > IDLE_DT_CAP_S ? IDLE_DT_CAP_S : wall_dt;
    s_sw_run = ease(s_sw_run, running ? 1.0f : 0.0f, SW_EASE_HZ, wall_dt);
    s_sw_run = s_sw_run < 0.01f ? 0.0f : s_sw_run; /* at rest after about 0.8 s, not creeping on */
    const int64_t held = d_us - (int64_t)((float)d_us * s_sw_run);
    s_t0_us += held;
    const int64_t clock_us = now_us - s_t0_us;
    s_last_us = clock_us;
    const float dt = wall_dt * s_sw_run;

    /* The beat, on the stopwatch's own seconds; the rings take it at the
     * face's attack rate both ways, so it settles in about a quarter second. */
    /* Struck on the frame the second turns over and decaying from there in
     * wall time, so every beat is as strong wherever the second falls
     * between frames (its decay is shorter than a frame). */
    const uint32_t ms = sw_elapsed(sw, st->now_ms);
    float want = 0.0f;
    if (running) {
        if (ms / 1000u != s_sw_beat_s) {
            s_sw_beat_s = ms / 1000u;
            s_sw_beat_age = 0.0f;
        } else {
            s_sw_beat_age += wall_dt;
        }
        want = ENERGY_READY + (1.0f - ENERGY_READY) * expf(-s_sw_beat_age / SW_BEAT_TAU_S);
    } else {
        s_sw_beat_s = UINT32_MAX;
    }
    s_e_ring = ease(s_e_ring, want, (float)CONFIG_OPENBOT_HOME_ATTACK_HZ, wall_dt);
    s_e_glow = ease(s_e_glow, want, EASE_HZ, wall_dt);
    obk_home_rot_advance(s_rot, s_e_glow, dt);
    s_intro += wall_dt / INTRO_S;
    s_intro = s_intro > 1.0f ? 1.0f : s_intro;
    s_sw_dim = ease(s_sw_dim, running ? 0.0f : IDLE_DIM, SW_EASE_HZ, wall_dt);

    const float two_pi = 6.2831853f;
    const float ox = DRIFT_PX * sinf(two_pi * (float)(st->now_ms % DRIFT_X_MS) / (float)DRIFT_X_MS);
    const float oy = DRIFT_PX * sinf(two_pi * (float)(st->now_ms % DRIFT_Y_MS) / (float)DRIFT_Y_MS);
    obk_home_frame_t f = {
        .t = CLOCK_START_S + (double)clock_us * 1e-6,
        .e_glow = s_e_glow,
        .e_ring = s_e_ring,
        .intro = s_intro,
        .dim = s_sw_dim,
        .ox = ox,
        .oy = oy,
    };
    memcpy(f.rot, s_rot, sizeof s_rot);

    /* The centre: ui_clock.c's stopwatch text, and its buttons in the touch
     * panel's colours, a press shown in the pressed shade. */
    char big[12], small[12], line[12] = "", lap_big[12], lap_small[12], lap[24];
    sw_fmt(ms, big, sizeof big, small, sizeof small);
    const char *lap_s = NULL;
    if (sw->laps > 0) {
        sw_fmt(sw->lap_ms, lap_big, sizeof lap_big, lap_small, sizeof lap_small);
        snprintf(lap, sizeof lap, "%s%s", lap_big, lap_small);
        snprintf(line, sizeof line, "LAP %u", (unsigned)sw->laps);
        lap_s = lap;
    } else {
        strlcpy(line, sw->state == SW_READY ? "READY" : running ? "RUNNING" : "PAUSED", sizeof line);
    }
    const uint32_t tint = st->tint_rgb & 0xFFFFFFu;
    ui_panel_palette_t pal;
    ui_panel_kit_palette(tint, &pal);
    const obk_home_sw_view_t view = {
        .big = big,
        .small = small,
        .line = line,
        .lap = lap_s,
        .running = running,
        .left_bg = pressed == 0 ? pal.hint : pal.secondary,
        .left_ink = pal.text,
        .right_bg = pressed == 1 ? ui_tone_mul(pal.primary, 0xC8C8C8) : pal.primary,
        .right_ink = pal.primary_ink,
    };
    const obk_home_idle_text_t txt = {
        .ink = caption_ink(tint),
        .hint = ui_tone_grey(tint, UI_HINT_RGB),
        .opa = 255,
        .dx = (int)lroundf(ox),
        .dy = (int)lroundf(oy),
        .low_pct = st->bat_valid && st->bat_low && !st->bat_charging
                       ? (st->bat_percent < 0 ? 0 : st->bat_percent > 100 ? 100 : st->bat_percent)
                       : -1,
        .sw = &view,
    };
    obk_home_idle_text_before(canvas, &txt);
    const int64_t t_start = esp_timer_get_time();
    obk_home_draw(canvas, &f);
    const int64_t t_drawn = esp_timer_get_time();
    obk_home_idle_text_after(canvas);
    s_drawn = true;
#if CONFIG_OPENBOT_HOME_PHASE_TIMING
    account(t_drawn - t_start, true);
#else
    (void)t_start;
    (void)t_drawn;
#endif
    return true;
}
#endif
