/*
 * The openbot_home face's idle clock: what the panel shows while the puck
 * sleeps (or the clock is swiped up) when openbot_home is the face. The
 * face's own rings, dimmer and drifting a few pixels, with the time in their
 * middle, in place of the stock orb clock's look (ui_clock.c), whose sphere
 * and hour and minute rings it does without.
 *
 * Of the stock clock's status row it keeps only the warning. In normal
 * conditions nothing is drawn there: no Wi-Fi bars, no battery percentage,
 * no charging bolt. While the battery is low (ui_clock_state_t's bat_low, the
 * threshold at which the stock row turns its gauge's fill to its low-battery
 * colour) and not charging, a low-battery mark sits where the stock row does:
 * the stock row's small battery glyph and the percentage, both in that
 * low-battery colour. It is redrawn only when it appears, goes, or its
 * percentage changes (and, as the time is, when it drifts a pixel or fades in).
 *
 * The rest of the clock screen is ui.c's and unchanged: when it shows, how it
 * wakes, the swipe to the stopwatch (drawn in the same rings with
 * CONFIG_OPENBOT_HOME_STOPWATCH, its centre and buttons by this layer), the
 * alarms ringing over it.
 *
 * The rings are face_obk_home.c's, drawn by obk_home_raster.c as in a session
 * (the same rotation carries on, so falling asleep fades rather than cuts).
 * The time and the mark are this file's: drawn straight into the face's
 * canvas from the clock's own fonts (and the mark's shapes), after the rings,
 * copied aside and put back the way the speaking caption is
 * (obk_home_caption.c), each redrawn only when what it shows changes: for the
 * time the minute, the next alarm, a pixel of drift, the colour, or its
 * opacity while it fades in.
 *
 * LVGL task only, like everything the frame timer runs.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"
#include "sdkconfig.h"
#include "ui_clock.h"

/* ---- hooks into ui.c (each tagged "openbot-puck hook" there) ---- */

/*
 * paint_clock(), in place of ui_clock_frame() while openbot_home is the face:
 * one idle frame. False when the face has never been set up, and nothing is
 * drawn; ui.c then paints the stock clock. In face_obk_home.c.
 */
bool obk_home_idle_frame(const ui_clock_state_t *st);

/*
 * frame_timer_cb(), on a frame where what owns the screen changes: whether the
 * clock owns it from now (up), and whether anything (the panel, a ring, the
 * stopwatch, Echo, the clock) owned it the frame before (was_taken). The
 * clock coming up straight over the face fades from the session's rings to
 * the idle ones; over anything else it starts dim. In face_obk_home.c.
 */
void obk_home_idle_owner(bool up, bool was_taken);

#if CONFIG_OPENBOT_HOME_STOPWATCH
/*
 * paint_stopwatch(), in place of ui_clock_stopwatch_frame() while openbot_home
 * is the face: one stopwatch frame, the face's rings with the stopwatch's
 * time and buttons in their middle. pressed is the button showing pressed
 * (-1 none, 0 left, 1 right). False when the face has never been set up, or
 * its rings leave no room for the buttons (obk_home_sw_fits), and nothing is
 * drawn; ui.c then paints the stock stopwatch. In face_obk_home.c.
 */
bool obk_home_sw_frame(const ui_clock_state_t *st, const sw_t *sw, int pressed);

/*
 * frame_timer_cb(), on a frame where what owns the screen changes, after
 * obk_home_idle_owner(): whether the stopwatch owns it from now (up), and
 * whether the clock does (clock_up). Coming up over the idle clock the rings
 * carry on; over anything else its first frame is drawn whole. When neither
 * owns it, what either drew is forgotten. In face_obk_home.c.
 */
void obk_home_sw_owner(bool up, bool clock_up);
#endif

/* ---- the time (this file), the face's side ---- */

#if CONFIG_OPENBOT_HOME_STOPWATCH
/*
 * The stopwatch screen's centre and buttons, drawn by this layer in place of
 * the time while openbot_home is the face (face_obk_home.c's
 * obk_home_sw_frame). The layout is ui_clock.c's stopwatch: the digits with
 * their smaller centiseconds on one ink bottom, the state or the latest lap
 * under them, and its two round buttons in its places, so its hit test still
 * finds them. Strings are copied; the caller's need only last the call.
 */
typedef struct {
    const char *big, *small;  /* sw_fmt()'s: "12:34" and ".56", or "1:02:03" and "" */
    const char *line;         /* "READY", "RUNNING", "PAUSED", or "LAP n" with a lap */
    const char *lap;          /* that lap's time, "11:53.36"; NULL for none */
    bool running;             /* the icons: flag and pause, else reset and play */
    uint32_t left_bg, left_ink;    /* the dark button and its icon, 0xRRGGBB (pressed shade */
    uint32_t right_bg, right_ink;  /* already applied); the white one and its icon */
} obk_home_sw_view_t;

/* Whether the stopwatch's buttons, at their stock places and on the drift,
 * keep inside the rings' clear radius: false with the rings drawn small
 * (OPENBOT_HOME_R_PX under about 171), when the face leaves the stopwatch
 * to the stock painter. */
bool obk_home_sw_fits(void);

/* The box the buttons cover on the canvas, inclusive; false when they are
 * not up. */
bool obk_home_idle_buttons_box(lv_area_t *a);
#endif

typedef struct {
    int hh, mm;        /* local, 24-hour */
    bool h12;          /* "2:38" + "PM" rather than "14:38", as the stock clock */
    const char *next;  /* the next-alarm line, "" or NULL for none */
    uint32_t ink;      /* the digits and AM/PM, 0xRRGGBB */
    uint32_t hint;     /* the next-alarm line, 0xRRGGBB */
    uint8_t opa;       /* 0..255; 0 draws nothing */
    int dx, dy;        /* the column's centre, whole pixels off the panel's */
    int low_pct;       /* the low-battery mark's percentage; -1 for none (the battery
                        * not low, charging, or not read) */
#if CONFIG_OPENBOT_HOME_STOPWATCH
    const obk_home_sw_view_t *sw; /* non-NULL: the stopwatch's centre and buttons in place of
                                   * the time (hh, mm, h12 and next unused) */
#endif
} obk_home_idle_text_t;

/* PSRAM for the pixels under the text; w x h is the canvas. */
esp_err_t obk_home_idle_text_init(int w, int h);

/* The canvas was cleared: nothing of the text is on it. */
void obk_home_idle_text_reset(void);

/* Before the rings are drawn: this frame's text and mark and, for each that
 * differs from what is on the canvas, put back what was under the old. */
void obk_home_idle_text_before(lv_obj_t *canvas, const obk_home_idle_text_t *t);

/* After the rings: draw the text and the mark where they are not on the
 * canvas, and invalidate the boxes that changed (each its own area). */
void obk_home_idle_text_after(lv_obj_t *canvas);

typedef struct {
    uint32_t us;     /* before + after */
    uint32_t px;     /* pixels blended and put back */
    uint32_t inv_px; /* invalidated */
    uint32_t areas;  /* 0 to 3: the time's box (or the stopwatch's centre), the mark's,
                      * the stopwatch's buttons' */
} obk_home_idle_stats_t;

void obk_home_idle_text_last_stats(obk_home_idle_stats_t *s);

/* The box the text covers on the canvas, inclusive; false when none is. */
bool obk_home_idle_text_box(lv_area_t *a);

/* The box the low-battery mark covers on the canvas, inclusive; false when
 * it is not up. */
bool obk_home_idle_mark_box(lv_area_t *a);
