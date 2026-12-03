/*
 * The openbot_home face's glue on the host: the energy each session state asks
 * for, the rings' fast rise and the web's 5/s ease, the intro on activation
 * and again on a session start, the frozen hold, and the rings' directions;
 * the spectrum ring's fades while listening; and the caption while speaking,
 * through the real glyphs and a model of the playback ring: shown at
 * playback not arrival, the user's words never, cleared at once by a flush or
 * by listening, faded when the ring runs dry, nothing left behind, only its
 * own box invalidated, and the status label's centre handed back; an
 * interrupted turn's text (arriving while the playback is muted) never
 * shown, not even ahead of the next reply; and a long line inside ring 0 at
 * the build's R.
 * Drives main/face_obk_home.c through ui_face_t with made-up frames and reads
 * back what it handed obk_home_draw. Host only; run by host/obk_home.sh.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_home_raster.h"
#include "ui_face.h"
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
#include "obk_home_caption.h"
#include "ui_fonts.h"
#include "ui_tone.h"
#endif

/* The playback ring, as the caption reads it (audio_io.c on the device), and
 * the interrupted turn's mute. */
static uint32_t s_queued, s_fill;
static bool s_muted;
bool audio_io_playback_muted(void)
{
    return s_muted;
}
void audio_io_stats(uint32_t *played, uint32_t *dropped, uint32_t *captured)
{
    if (played) *played = s_queued;
    if (dropped) *dropped = 0;
    if (captured) *captured = 0;
}
size_t audio_io_ring_fill(void)
{
    return s_fill;
}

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

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION || CONFIG_OPENBOT_HOME_IDLE_CLOCK
static int in_glass(int x, int y)
{
    const float dx = x + 0.5f - 233.0f, dy = y + 0.5f - 233.0f;
    return dx * dx + dy * dy <= 233.0f * 233.0f;
}

/* The field alone as it should stand on the canvas: the gradient as last
 * drawn, black off the glass, and the last frame's dots. */
static const uint16_t *field_want(void)
{
    static uint16_t want[466 * 466];
    const uint16_t *g = obk_home_test_glow();
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            want[y * 466 + x] = (g != NULL && in_glass(x, y)) ? g[y * 466 + x] : 0;
        }
    }
    obk_home_test_redots(want, 466, obk_home_test_last(NULL));
    return want;
}

/* Pixels in [x0, x1] x [y0, y1], outside skip if given, where the canvas is
 * not the field alone. */
static int not_field_but(lv_obj_t *canvas, int x0, int y0, int x1, int y1, const lv_area_t *skip)
{
    const uint16_t *want = field_want();
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    int n = 0;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            if (skip != NULL && x >= skip->x1 && x <= skip->x2 && y >= skip->y1 && y <= skip->y2) {
                continue;
            }
            n += px[y * 466 + x] != want[y * 466 + x];
        }
    }
    return n;
}

static int not_field(lv_obj_t *canvas, int x0, int y0, int x1, int y1)
{
    return not_field_but(canvas, x0, y0, x1, y1, NULL);
}

#define CAP(c) not_field(c, 60, 205, 405, 260)

/* The box of every pixel that is not the field alone (the caption's ink). */
static void ink_box(lv_obj_t *canvas, lv_area_t *b)
{
    const uint16_t *want = field_want();
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    *b = (lv_area_t){ 466, 466, -1, -1 };
    for (int y = 0; y < 466; y++) {
        for (int x = 0; x < 466; x++) {
            if (px[y * 466 + x] != want[y * 466 + x]) {
                b->x1 = x < b->x1 ? x : b->x1;
                b->y1 = y < b->y1 ? y : b->y1;
                b->x2 = x > b->x2 ? x : b->x2;
                b->y2 = y > b->y2 ? y : b->y2;
            }
        }
    }
}
#define ALL(c) not_field(c, 0, 0, 465, 465)
#endif

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION

static void caption_tests(lv_obj_t *canvas, double dt)
{
    /* 32 bytes a millisecond: a frame at 15 fps plays 2133. */
    const uint32_t per_frame = (uint32_t)(32000 * dt);
    lv_obj_t *status = lvgl_fake_canvas(4, 4);
    s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
    s_ctx.source = UI_SRC_AGENT;
    s_ctx.amp = 0.3f;
    frames(5, dt);
    check(CAP(canvas) == 0 && ALL(canvas) == 0, "speaking, no text: the field alone", CAP(canvas), 0);
    obk_home_caption_text("user", "Hey, can you check the weather?");
    obk_home_caption_text("assistant", "Tomorrow looks lovely.");
    s_queued += 40000;
    s_fill += 40000;
    frame(dt);
    check(CAP(canvas) == 0, "text and audio arrived, none played: nothing drawn", CAP(canvas), 0);
    /* Playback: the frame where drained passes the lead (3840) is the first. */
    int first = -1;
    for (int i = 0; i < 4 && first < 0; i++) {
        s_fill -= per_frame;
        frame(dt);
        if (CAP(canvas) > 0) {
            first = i;
        }
    }
    check(first == 1, "drawn on the frame playback passes start + lead (frame 2)", first, 1);
    obk_home_caption_stats_t cs;
    obk_home_caption_last_stats(&cs);
    check(cs.areas == 1 && cs.inv_px > 0 && cs.inv_px < 340 * 40, "it invalidated one box, its own (under 340 x 40)",
          cs.inv_px, 340 * 40);
    check(obk_home_caption_centre(status, "speaking") && lv_obj_has_flag(status, LV_OBJ_FLAG_HIDDEN),
          "status label hidden: the caption has the centre", 1, 1);
    const int lit = CAP(canvas);
    int steady = 1;
    for (int i = 0; i < 12; i++) {
        s_fill -= 100; /* a slow trickle: the same line */
        frame(dt);
        obk_home_caption_last_stats(&cs);
        steady &= CAP(canvas) == lit;
        obk_home_caption_centre(status, "speaking");
    }
    obk_home_caption_last_stats(&cs);
    check(steady, "the line holds while the glow's stripes pass under it", CAP(canvas), lit);
    frame(dt);
    const int up = CAP(canvas);
    lv_area_t ink;
    ink_box(canvas, &ink);
    lvgl_fake_reset_invalidations();
    check(up == lit && obk_home_caption_centre(status, "volume 5") == false && CAP(canvas) == 0 &&
              ALL(canvas) == 0,
          "a flashed status takes the centre back in the frame it shows, nothing left", up, lit);
    const lv_area_t *ia;
    const int nia = lvgl_fake_areas(&ia);
    check(nia == 1 && ia[0].x1 <= ink.x1 && ia[0].x2 >= ink.x2 && ia[0].y1 <= ink.y1 && ia[0].y2 >= ink.y2,
          "its box invalidated as it comes off", nia, 1);
    frame(dt);
    obk_home_caption_last_stats(&cs);
    check(obk_home_caption_centre(status, "volume 5") == false && cs.px == 0 && cs.areas == 0 && CAP(canvas) == 0,
          "while the status shows, the line is not drawn at all", cs.px, 0);
    lv_obj_remove_flag(status, LV_OBJ_FLAG_HIDDEN);
    obk_home_caption_centre(status, "speaking");
    frame(dt);
    check(CAP(canvas) == lit, "back when the status says speaking again", CAP(canvas), lit);
    obk_home_caption_centre(status, "speaking");
    /* The ring runs dry: the line fades over 0.35 s (about 6 frames). */
    s_fill = 0;
    int fade_frames = 0;
    for (int i = 0; i < 10; i++) {
        frame(dt);
        obk_home_caption_centre(status, "speaking");
        fade_frames += CAP(canvas) > 0;
    }
    check(fade_frames >= 4 && fade_frames <= 6 && CAP(canvas) == 0 && ALL(canvas) == 0,
          "the speech ends: faded out over 0.35 s, nothing left behind", fade_frames, 5);
    check(!obk_home_caption_centre(status, "speaking"), "and the centre is the status label's again", 0, 0);

    /* Barge-in: a flush takes it off in one frame. */
    obk_home_caption_text("assistant", "This is a long answer that you are about to interrupt.");
    s_queued += 90000;
    s_fill += 90000;
    s_fill -= 3 * per_frame;
    frame(dt);
    check(CAP(canvas) > 0, "a new reply playing", CAP(canvas), 1);
    obk_home_caption_flush();
    s_fill = 0;
    frame(dt);
    check(CAP(canvas) == 0 && ALL(canvas) == 0, "barge-in: gone in one frame, no fade, nothing left", CAP(canvas), 0);
    s_queued += 20000;
    s_fill += 20000;
    frames(3, dt);
    check(CAP(canvas) == 0, "the reply's audio still arriving does not bring it back", CAP(canvas), 0);
    s_fill = 0;

    /* Listening takes it off at once, and the spectrum ring follows. */
    obk_home_caption_text("assistant", "Anything else?");
    s_queued += 30000;
    s_fill += 30000 - 3 * per_frame;
    frame(dt);
    check(CAP(canvas) > 0, "speaking again", CAP(canvas), 1);
    s_ctx.behaviour = UI_BEHAVIOUR_LISTENING;
    s_ctx.source = UI_SRC_MIC;
    const obk_home_frame_t *f = frame(dt);
    obk_home_stats_t hs;
    obk_home_last_stats(&hs);
    check(ALL(canvas) == 0, "listening: the caption is off at once, nothing left", ALL(canvas), 0);
#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
    check(f->spec.gain == 0.0f, "the spectrum ring waits that frame (never both at once)", f->spec.gain, 0.0);
    f = frame(dt);
    check(f->spec.gain > 0.0f, "and rises the next", f->spec.gain, 0.26);
    s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
    s_ctx.source = UI_SRC_AGENT;
    f = frame(dt);
    check(f->spec.gain > 0.0f && CAP(canvas) == 0, "speaking: the spectrum ring fades before any caption",
          f->spec.gain, 0.5);
    frames(4, dt);
    f = obk_home_test_last(NULL);
    check(f->spec.gain == 0.0f && CAP(canvas) > 0, "then the caption, the spectrum ring gone", CAP(canvas), 1);
#endif
    (void)f;
    const int cap_before = CAP(canvas); /* "Anything else?" */
    /* A session that fails mid-sentence: the face holds its last frame, but
     * the line comes off (the status word takes the centre). */
    s_fill = 0; /* "Anything else?" has played */
    obk_home_caption_text("assistant", "Let me look that up for you.");
    s_queued += 40000;
    s_fill += 40000 - 3 * per_frame;
    frames(2, dt);
    const int cap_line = CAP(canvas);
    check(cap_line > 0 && cap_line != cap_before, "a line up: the new sentence's", cap_line, 1);
    s_ctx.frozen = true;
    frame(dt);
    check(ALL(canvas) == 0, "frozen: the line is taken off, nothing left", ALL(canvas), 0);
    s_ctx.frozen = false;
    s_fill = 0;
    frames(10, dt);
    check(ALL(canvas) == 0, "the end: the field alone", ALL(canvas), 0);
}
#endif

#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
#include "obk_home_idle_test.h"
#endif
#if CONFIG_OPENBOT_HOME_STOPWATCH
#include "obk_home_sw_test.h"
#endif

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
/* After the idle clock, so as not to move the clock it runs at. */
static void muted_turn_tests(double dt)
{
    const uint32_t per_frame = (uint32_t)(32000 * dt);
    lv_obj_t *canvas = s_ctx.canvas;
    lv_obj_t *status = lvgl_fake_canvas(4, 4);
    s_ctx.stopped = false;
    s_ctx.frozen = false;
    s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
    s_ctx.source = UI_SRC_AGENT;
    s_fill = 0;
    frames(30, dt);

    /* A tap interrupts a turn: the ring is flushed and the rest of the turn's
     * audio dropped while the mute holds, but its text keeps coming. Then the
     * turn ends (the mute released, no flush) and the agent speaks again,
     * its audio a little ahead of its text. Nothing of the interrupted turn
     * may show: the first line up is the new reply's, once its audio plays. */
    obk_home_caption_centre(status, "speaking");
    obk_home_caption_text("assistant", "This answer gets interrupted.");
    s_queued += 30000;
    s_fill += 30000 - 3 * per_frame;
    frame(dt);
    obk_home_caption_centre(status, "speaking");
    check(CAP(canvas) > 0, "a reply playing", CAP(canvas), 1);
    obk_home_caption_flush(); /* the tap */
    s_fill = 0;
    s_muted = true;
    frame(dt);
    obk_home_caption_text("assistant", "The rest of the interrupted answer."); /* its audio dropped */
    frames(3, dt);
    check(ALL(canvas) == 0, "interrupted: off at once, the rest of the turn not shown", ALL(canvas), 0);
    s_muted = false; /* the turn done */
    const uint32_t at = s_queued;
    s_queued += 8000; /* the next reply's audio, ahead of its text */
    s_fill += 8000;
    frame(dt);
    obk_home_caption_text("assistant", "A new reply.");
    s_queued += 30000;
    s_fill += 30000;
    int early = 0, shown = 0;
    for (int i = 0; i < 16; i++) {
        s_fill -= per_frame;
        frame(dt);
        obk_home_caption_centre(status, "speaking");
        const uint32_t drained = s_queued - s_fill - at;
        early += CAP(canvas) > 0 && drained < 8000 + 3840;
        shown += CAP(canvas) > 0;
    }
    check(early == 0 && shown > 0, "the next reply: nothing until its own audio plays, then its line", early, 0);
    s_fill = 0;
    frames(10, dt);
}

/* A long line stays inside ring 0, at whatever R the build has: its ink's
 * corners inside the radius the rings' dots never reach (worked out here from
 * R and the dot scale: ring 0 at R (1 + .03 e) 1.08 (1 - .04 e) less its
 * jitter, nearest at e = 1, less the biggest dot's reach), and as wide as
 * that allows, up to 330 px. */
static void caption_width_tests(double dt)
{
    const uint32_t per_frame = (uint32_t)(32000 * dt);
    lv_obj_t *canvas = s_ctx.canvas;
    lv_obj_t *status = lvgl_fake_canvas(4, 4);
    s_ctx.amp = 0.7f; /* a full voice: the rings at their nearest */
    frames(10, dt);
    obk_home_caption_text("assistant",
                          "Tomorrow looks lovely, with sunshine all afternoon and a gentle breeze from the west.");
    s_queued += 90000;
    s_fill += 90000 - 3 * per_frame;
    frame(dt);
    obk_home_caption_centre(status, "speaking");
    lv_area_t ink;
    ink_box(canvas, &ink);
    const int x0 = ink.x1, y0 = ink.y1, x1 = ink.x2, y1 = ink.y2;
    const double r0 = CONFIG_OPENBOT_HOME_R_PX, ds = r0 / 200.0 * CONFIG_OPENBOT_HOME_DOT_SCALE_PCT / 100.0;
    const double clear = r0 * 1.03 * 1.08 * 0.96 - 0.006 * r0 * 1.03 - 3.5 * ds;
    double far = 0;
    for (int c = 0; c < 4; c++) {
        const double cx = (c & 1 ? x1 + 1 : x0) - 233.0, cy = (c & 2 ? y1 + 1 : y0) - 233.0;
        far = fmax(far, sqrt(cx * cx + cy * cy));
    }
    const double hy = FONT_PANEL_M->line_height * 0.5 + 1;
    const double room = fmin(330.0, 2 * sqrt(clear * clear - hy * hy));
    printf("  R %d: the line's ink %d px wide, its corners %.1f px out; the rings' dots from %.1f\n",
           CONFIG_OPENBOT_HOME_R_PX, x1 - x0 + 1, far, clear);
    check(x1 >= x0 && far < clear, "a long line: its corners inside ring 0's dots", far, clear);
    check(x1 - x0 + 1 > room - 60, "and as wide as that room allows (bar a word)", x1 - x0 + 1, room);
    s_fill = 0;
    s_ctx.amp = 0.0f;
    frames(10, dt);
    check(ALL(canvas) == 0, "faded, nothing left", ALL(canvas), 0);
}

/* The caption's ink for a tint as RGB565: what a glyph's fully covered pixels
 * are at full opacity, whatever is under them (face_obk_home.c's
 * caption_ink(), then obk_home_caption.c's channels and rounding). */
static uint16_t cap_ink565(uint32_t tint)
{
    const uint32_t ink = ui_tone_ink(tint & 0xFFFFFFu), w = CONFIG_OPENBOT_HOME_CAPTION_WHITE_PCT;
    uint32_t ch[3];
    static const uint32_t MAX[3] = { 31, 63, 31 };
    for (int i = 0; i < 3; i++) {
        const uint32_t c = (ink >> (16 - 8 * i)) & 0xFF, lifted = c + ((255 - c) * w + 50) / 100;
        ch[i] = ((lifted * MAX[i] * 256 + 127) / 255 + 128) >> 8;
    }
    return (uint16_t)((ch[0] << 11) | (ch[1] << 5) | ch[2]);
}

static int count_px(lv_obj_t *canvas, uint16_t v)
{
    const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
    int n = 0;
    for (int y = 205; y <= 260; y++) {
        for (int x = 60; x <= 405; x++) {
            n += px[y * 466 + x] == v;
        }
    }
    return n;
}

/* The colour changing while a line is up (the user picks another): the line
 * is redrawn in the new ink at once, nothing of the old left. */
static void caption_tint_tests(double dt)
{
    const uint32_t per_frame = (uint32_t)(32000 * dt);
    const uint32_t A = 0xE042FFu, B = 0x00B2FFu; /* fuchsia, glass */
    lv_obj_t *canvas = s_ctx.canvas;
    lv_obj_t *status = lvgl_fake_canvas(4, 4);
    s_ctx.tint_rgb = A;
    obk_home_caption_text("assistant", "Mostly sunny.");
    s_queued += 60000;
    s_fill += 60000 - 3 * per_frame;
    frame(dt);
    obk_home_caption_centre(status, "speaking");
    const int a0 = count_px(canvas, cap_ink565(A));
    check(a0 > 50 && count_px(canvas, cap_ink565(B)) == 0, "a line up in the first colour's ink", a0, 50);
    s_ctx.tint_rgb = B;
    s_fill -= 100; /* the same line */
    frame(dt);
    obk_home_caption_centre(status, "speaking");
    const int a1 = count_px(canvas, cap_ink565(A)), b1 = count_px(canvas, cap_ink565(B));
    check(a1 == 0 && b1 == a0, "a new colour mid-line: redrawn in its ink at once, none of the old", b1, a0);
    s_fill = 0;
    frames(10, dt);
    check(ALL(canvas) == 0, "faded, nothing left", ALL(canvas), 0);
    s_ctx.tint_rgb = 0;
}

/* A new session starts (audio_io_reset(): the counters back to 0) and its
 * first sentence arrives before the face draws a frame (the idle clock
 * swiped up over it, or just the next frame not yet due): it is the new
 * session's, kept and shown when its audio plays, not cleared as the old
 * session's. */
static void session_turn_tests(double dt)
{
    const uint32_t per_frame = (uint32_t)(32000 * dt);
    lv_obj_t *canvas = s_ctx.canvas;
    lv_obj_t *status = lvgl_fake_canvas(4, 4);
    check(s_queued > 100000, "an old session's counters, well along", s_queued, 100000);
    s_queued = 0;
    s_fill = 0;
    obk_home_caption_text("assistant", "Hello again.");
    s_queued += 30000;
    s_fill += 30000;
    int shown = 0;
    for (int i = 0; i < 6; i++) {
        s_fill -= per_frame;
        frame(dt);
        obk_home_caption_centre(status, "speaking");
        shown += CAP(canvas) > 0;
    }
    check(shown >= 3, "the new session's first sentence shows when its audio plays", shown, 4);
    s_fill = 0;
    frames(10, dt);
    check(ALL(canvas) == 0, "faded, nothing left", ALL(canvas), 0);
}

/* The pinned caption frames (the board's config): a fresh face, a session,
 * a line up in fuchsia; then the next sentence's first line in glass, mid-
 * fade as the ring runs dry. */
static int caption_golden(lv_obj_t *canvas, const char *dir)
{
    const double dt = 1.0 / 15.0;
    const uint32_t per_frame = (uint32_t)(32000 * dt);
    lv_obj_t *status = lvgl_fake_canvas(4, 4);
    static uint8_t rgb[466 * 466 * 3];
    s_now = 1000000;
    s_ctx = (ui_render_ctx_t){ .canvas = canvas, .tint_rgb = 0xE042FFu };
    s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
    frames(30, dt);
    s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
    s_ctx.source = UI_SRC_AGENT;
    s_ctx.amp = 0.4f;
    obk_home_caption_text("assistant", "Tomorrow looks lovely, with sunshine all afternoon.");
    s_queued = 70000;
    s_fill = 70000;
    int rc = 0;
    for (int i = 0; i < 2; i++) {
        for (int k = 0; k < 4; k++) {
            s_fill -= per_frame;
            frame(dt);
            obk_home_caption_centre(status, "speaking");
        }
        if (i == 1) {
            s_ctx.tint_rgb = 0x00B2FFu;
            obk_home_caption_text("assistant", "Bring a hat.");
            s_queued += 20000;
            s_fill = 20000 - 3 * per_frame;
            frame(dt);
            obk_home_caption_centre(status, "speaking");
            s_fill = 0;
            frames(2, dt);
        }
        const uint16_t *px = (const uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
        for (int p = 0; p < 466 * 466; p++) {
            rgb[p * 3 + 0] = (uint8_t)(((px[p] >> 11) & 0x1F) * 255 / 31);
            rgb[p * 3 + 1] = (uint8_t)(((px[p] >> 5) & 0x3F) * 255 / 63);
            rgb[p * 3 + 2] = (uint8_t)((px[p] & 0x1F) * 255 / 31);
        }
        char path[512];
        snprintf(path, sizeof path, "%s/%s.rgb", dir, i == 0 ? "caption_line_fuchsia" : "caption_fade_glass");
        FILE *o = fopen(path, "wb");
        rc |= o == NULL || fwrite(rgb, 1, sizeof rgb, o) != sizeof rgb;
        if (o != NULL) {
            fclose(o);
        }
    }
    return rc;
}
#endif

int main(int argc, char **argv)
{
    const double dt = 1.0 / 15.0;
    lv_obj_t *canvas = lvgl_fake_canvas(466, 466);
    if (canvas == NULL || ui_face_obk_home.init(canvas) != ESP_OK) {
        printf("face init FAILED\n");
        return 1;
    }
    ui_face_obk_home.activate();
    s_ctx.canvas = canvas;
#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
    if (argc == 3 && strcmp(argv[1], "--golden") == 0) {
#if CONFIG_OPENBOT_HOME_STOPWATCH
        if (idle_golden(canvas, argv[2]) != 0) {
            return 1;
        }
        return obk_home_sw_fits() ? sw_golden(canvas, argv[2]) : 0;
#else
        return idle_golden(canvas, argv[2]);
#endif
    }
    if (argc == 3 && strcmp(argv[1], "--sheet") == 0) {
        return idle_sheet(canvas, argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "--movie") == 0) {
        return idle_movie(canvas, (uint32_t)strtoul(argv[2], NULL, 16));
    }
#endif
#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    if (argc == 3 && strcmp(argv[1], "--golden-caption") == 0) {
        return caption_golden(canvas, argv[2]);
    }
#endif
    if (argc > 1) {
        fprintf(stderr, "usage: obk_home_face_test [--golden DIR | --golden-caption DIR | --sheet DIR | --movie RRGGBB]\n");
        return 2;
    }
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

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION || CONFIG_OPENBOT_HOME_IDLE_CLOCK
    printf("face (canvas handed back):\n");
    {
        /* The panel, the ring, Echo and the stopwatch black the canvas when
         * they close straight to the face: one frame later the field must be
         * whole again, and so it must when the session is frozen. */
        uint16_t *px = (uint16_t *)lv_canvas_get_draw_buf(canvas)->data;
        memset(px, 0, 466 * 466 * sizeof(uint16_t));
        obk_home_canvas_back();
        frame(dt);
        const int n = not_field(canvas, 0, 0, 465, 465);
        check(n == 0, "blacked and handed back: next frame whole", n, 0);
        s_ctx.frozen = true;
        frame(dt);
        memset(px, 0, 466 * 466 * sizeof(uint16_t));
        obk_home_canvas_back();
        frame(dt);
        const int nf = not_field(canvas, 0, 0, 465, 465);
        check(nf == 0, "frozen, blacked and handed back: drawn whole", nf, 0);
        s_ctx.frozen = false;
        frame(dt);
    }
#endif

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

#if CONFIG_OPENBOT_HOME_LISTEN_SPECTRUM
    printf("face (spectrum ring):\n");
    s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
    s_ctx.amp = 0.0f;
    f = frames(10, dt);
    check(f->spec.gain == 0.0f, "ready: no spectrum ring", f->spec.gain, 0.0);
    s_ctx.behaviour = UI_BEHAVIOUR_LISTENING;
    s_ctx.source = UI_SRC_MIC;
    s_ctx.amp = 0.225f;
    s_ctx.band_low = 0.8f;
    s_ctx.band_mid = 0.5f;
    s_ctx.band_high = 0.2f;
    f = frame(dt);
    const double g1 = (dt / 0.2) * (dt / 0.2) * (3 - 2 * dt / 0.2);
    check(fabs(f->spec.gain - g1) < 1e-4, "listening: fades in (smoothstep over 0.2 s)", f->spec.gain, g1);
    check(f->spec.low == 0.8f && f->spec.mid == 0.5f && f->spec.high == 0.2f && fabs(f->spec.v - 0.5) < 1e-6,
          "bands as given, voice over the mic's full level", f->spec.v, 0.5);
    f = frames(3, dt);
    check(f->spec.gain == 1.0f, "full after 0.2 s", f->spec.gain, 1.0);
    obk_home_stats_t hs;
    obk_home_last_stats(&hs);
    check(hs.spec_n > 0, "its dots drawn", hs.spec_n, 48);
    const float t_a = f->spec.t;
    f = frame(dt);
    check(fabs(f->spec.t - t_a - dt) < 1e-5, "its flicker clock runs at real time", f->spec.t - t_a, dt);
    s_ctx.behaviour = UI_BEHAVIOUR_SPEAKING;
    s_ctx.source = UI_SRC_AGENT;
    s_ctx.amp = 0.0f;
    s_ctx.band_low = s_ctx.band_mid = s_ctx.band_high = 0.0f;
    f = frame(dt);
    check(f->spec.gain > 0.0f && f->spec.gain < 1.0f, "listening ends: fading, not a pop", f->spec.gain, 0.5);
    check(f->spec.low == 0.8f && fabs(f->spec.v - 0.5) < 1e-6,
          "fading out with the last listening levels, not the agent's silence", f->spec.low, 0.8);
    s_ctx.behaviour = UI_BEHAVIOUR_IDLE;
    s_ctx.source = UI_SRC_MIC;
    f = frames(3, dt);
    obk_home_last_stats(&hs);
    check(f->spec.gain == 0.0f && hs.spec_n == 0, "gone within 0.25 s, nothing drawn", hs.spec_n, 0);
#endif

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    printf("face (caption):\n");
    caption_tests(canvas, dt);
#endif

#if CONFIG_OPENBOT_HOME_IDLE_CLOCK
    idle_tests(canvas);
#endif
#if CONFIG_OPENBOT_HOME_STOPWATCH
    sw_layer_tests(canvas);
    if (obk_home_sw_fits()) {
        sw_frame_tests(canvas);
    } else {
        sw_small_rings_tests();
    }
#endif

#if CONFIG_OPENBOT_HOME_SPEAK_CAPTION
    printf("face (an interrupted turn):\n");
    muted_turn_tests(dt);
    printf("face (the caption's width):\n");
    caption_width_tests(dt);
    printf("face (the caption's colour):\n");
    caption_tint_tests(dt);
    printf("face (a new session's first sentence):\n");
    session_turn_tests(dt);
#endif

    printf("face %s\n", s_fail ? "FAILED" : "ok");
    return s_fail;
}
