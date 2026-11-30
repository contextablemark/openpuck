/*
 * The openbot_home face's glue on the host: the energy each session state asks
 * for, the rings' fast rise and the web's 5/s ease, the intro on activation
 * and again on a session start, the frozen hold, and the rings' directions.
 * Drives main/face_obk_home.c through ui_face_t with made-up frames and reads
 * back what it handed obk_home_draw. Host only; run by host/obk_home.sh.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "obk_home_raster.h"
#include "ui_face.h"

extern const ui_face_t ui_face_obk_home;

static int s_fail;
static int64_t s_now = 1000000;
static ui_render_ctx_t s_ctx;

static void check(int ok, const char *what, double got, double want)
{
    printf("  %-58s %s (got %.4f, want %.4f)\n", what, ok ? "ok" : "FAILED", got, want);
    s_fail |= !ok;
}

/* One frame dt seconds after the last; returns what was drawn. */
static const obk_home_frame_t *frame(double dt)
{
    s_now += (int64_t)(dt * 1e6);
    s_ctx.now_us = s_now;
    s_ctx.frame++;
    ui_face_obk_home.render(&s_ctx);
    return obk_home_test_last(NULL);
}

static const obk_home_frame_t *frames(int n, double dt)
{
    const obk_home_frame_t *f = NULL;
    for (int i = 0; i < n; i++) {
        f = frame(dt);
    }
    return f;
}

int main(void)
{
    const double dt = 1.0 / 15.0;
    lv_obj_t *canvas = lvgl_fake_canvas(466, 466);
    if (canvas == NULL || ui_face_obk_home.init(canvas) != ESP_OK) {
        printf("face init FAILED\n");
        return 1;
    }
    ui_face_obk_home.activate();
    s_ctx.canvas = canvas;
    s_ctx.stopped = true;
    s_ctx.behaviour = UI_BEHAVIOUR_DISCONNECTED;

    printf("face (no session):\n");
    const obk_home_frame_t *f = frame(dt);
    check(f->t == 7.0 && f->intro == 0.0f, "first frame: clock 7, intro 0", f->t, 7.0);
    f = frame(dt);
    check(fabs(f->intro - dt / 1.3) < 1e-4, "intro runs over 1.3 s", f->intro, dt / 1.3);
    f = frames(30, dt);
    check(f->intro == 1.0f, "intro done after 1.3 s", f->intro, 1.0);
    check(f->e_glow == 0.0f && f->e_ring == 0.0f, "no session: energy 0", f->e_ring, 0.0);
    const obk_home_rot_t r0[3] = { f->rot[0], f->rot[1], f->rot[2] };
    f = frames(15, dt);
    const double turn0 = (f->rot[0].cells - r0[0].cells) + (double)(f->rot[0].frac - r0[0].frac);
    const double turn1 = (f->rot[1].cells - r0[1].cells) + (double)(f->rot[1].frac - r0[1].frac);
    const double turn2 = (f->rot[2].cells - r0[2].cells) + (double)(f->rot[2].frac - r0[2].frac);
    /* 1 s at energy 0: speed / cell = .045 x 84 / 2 pi, -.06 x 74 / 2 pi, .075 x 64 / 2 pi. */
    check(fabs(turn0 - 0.045 * 84 / 6.2831853) < 1e-3, "ring 0 turns +0.045 rad/s", turn0, 0.045 * 84 / 6.2831853);
    check(fabs(turn1 + 0.060 * 74 / 6.2831853) < 1e-3, "ring 1 turns -0.060 rad/s", turn1, -0.060 * 74 / 6.2831853);
    check(fabs(turn2 - 0.075 * 64 / 6.2831853) < 1e-3, "ring 2 turns +0.075 rad/s", turn2, 0.075 * 64 / 6.2831853);
    check(fabs(f->t - (7.0 + 46 * dt)) < 1e-3, "clock runs at real time", f->t, 7.0 + 46 * dt);

    printf("face (a session starts):\n");
    s_ctx.stopped = false;
    s_ctx.behaviour = UI_BEHAVIOUR_CONNECTING;
    f = frame(dt);
#if CONFIG_OPENBOT_HOME_INTRO_ON_SESSION
    check(fabs(f->intro - dt / 1.3) < 1e-4, "session start replays the intro", f->intro, dt / 1.3);
#endif
    f = frames(10, dt);
    check(f->e_ring == 0.0f, "connecting: energy 0", f->e_ring, 0.0);
    s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
    f = frames(30, dt);
    check(fabs(f->e_glow - 0.3) < 0.002 && fabs(f->e_ring - 0.3) < 0.002, "ready: energy eases to 0.3",
          f->e_glow, 0.3);

    printf("face (voice):\n");
    s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
    s_ctx.source = UI_SRC_AGENT;
    s_ctx.amp = 0.7f;
    f = frame(dt);
    const double ring1 = 0.3 + 0.7 * (1 - exp(-CONFIG_OPENBOT_HOME_ATTACK_HZ * dt));
    const double glow1 = 0.3 + 0.7 * (1 - exp(-5.0 * dt));
    check(fabs(f->e_ring - ring1) < 1e-3, "full agent voice: rings rise at the attack rate", f->e_ring, ring1);
    check(fabs(f->e_glow - glow1) < 1e-3, "full agent voice: glow eases at 5/s", f->e_glow, glow1);
    s_ctx.amp = 0.35f;
    f = frames(30, dt);
    check(fabs(f->e_ring - 0.65) < 0.002, "half agent voice: energy 0.65", f->e_ring, 0.65);
    s_ctx.behaviour = UI_BEHAVIOUR_LISTENING;
    s_ctx.source = UI_SRC_MIC;
    s_ctx.amp = 0.45f;
    f = frames(10, dt);
    check(fabs(f->e_ring - 1.0) < 0.002, "full mic voice: energy 1", f->e_ring, 1.0);
    s_ctx.amp = 0.0f;
    const float before = f->e_ring;
    f = frame(dt);
    const double fall = 0.3 + (before - 0.3) * exp(-5.0 * dt);
    check(fabs(f->e_ring - fall) < 1e-3, "voice stops: rings fall at 5/s", f->e_ring, fall);

    printf("face (frozen):\n");
    uint32_t n0, n1;
    obk_home_test_last(&n0);
    const double t0 = f->t;
    s_ctx.frozen = true;
    frames(10, dt);
    obk_home_test_last(&n1);
    check(n1 == n0, "frozen: nothing drawn", n1 - n0, 0);
    s_ctx.frozen = false;
    f = frame(dt);
    check(fabs(f->t - (t0 + dt)) < 1e-6, "resumed: the clock skipped the freeze", f->t, t0 + dt);

    printf("face %s\n", s_fail ? "FAILED" : "ok");
    return s_fail;
}
