/*
 * The openbot_home face's speaking caption: one line of the agent's reply in
 * the centre of the rings, in the rings' side colour lightened for black,
 * kept in step with the speaker. The logic is main/obk_caption.c; this is the
 * device side: taking the text off the WebSocket task, reading the playback
 * counters, and drawing the glyphs into the face's canvas.
 *
 * THREADING. obk_home_caption_text() runs on the WebSocket task and
 * obk_home_caption_flush() on whichever task flushes the playback ring; both
 * only touch the sentence store, under a spinlock, for the time of a copy.
 * Everything else runs on the LVGL task, in the face's render or in ui.c's
 * frame, with the LVGL lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

/* ---- hooks into upstream files (each tagged "openbot-puck hook" there) ---- */

/* dg_agent.c, beside its on_conversation_text call: keeps the assistant's
 * sentences, with where their audio starts in the playback stream. Any other
 * role is ignored, and so is anything arriving while audio_io drops an
 * interrupted turn's audio (audio_io_playback_muted()). (There rather than in main.c's handler: a hook there would
 * move the line numbers main.c's ESP_ERROR_CHECKs carry.) */
void obk_home_caption_text(const char *role, const char *content);

/* audio_io_flush(): barge-in, an interrupt, a stopped session. Forgets every
 * sentence; the line comes off on the next frame, without a fade. */
void obk_home_caption_flush(void);

/*
 * ui.c's update_status_shown(), every frame: word is what the centre status
 * label would say. The caption owns the centre only while that word is
 * "speaking" -- a flashed confirmation or any other status wins, and the
 * caption gives way, in the same frame -- and then this keeps the label
 * hidden and returns true (the caller decides nothing more). False leaves the
 * label to ui.c.
 */
bool obk_home_caption_centre(lv_obj_t *status, const char *word);

/* ---- the face's side (LVGL task) ---- */

/* PSRAM for the sentences and the pixels under the line; w x h is the canvas. */
esp_err_t obk_home_caption_init(int w, int h);

/* The canvas was cleared: nothing of the caption is on it. */
void obk_home_caption_activate(void);

/*
 * Before the field is drawn: work out this frame's line and, if it differs
 * from what is on the canvas, put back what was under the old one. allow is
 * false while the caption must not show (listening, stopped, frozen, the
 * spectrum ring still up); dt is the frame's step, for the fade.
 */
void obk_home_caption_before(lv_obj_t *canvas, int64_t now_us, float dt, bool allow);

/* After the field: draw the line, and invalidate the one box that changed. */
void obk_home_caption_after(lv_obj_t *canvas);

/* Take the line off now, when the field itself is not being drawn (a frozen
 * session holds its last frame, and the status word takes the centre). */
void obk_home_caption_hide(lv_obj_t *canvas);

/* Anything of the caption on the canvas (or about to be). */
bool obk_home_caption_up(void);

typedef struct {
    uint32_t us;     /* before + after */
    uint32_t px;     /* pixels blended and put back */
    uint32_t inv_px; /* invalidated */
    uint32_t areas;  /* 0 or 1 */
} obk_home_caption_stats_t;

void obk_home_caption_last_stats(obk_home_caption_stats_t *s);

/* The caption's colour, 0xRRGGBB, until obk_home_caption_set_ink() is called:
 * the rings' side colour (pink and periwinkle half and half, as the rings mix
 * them) taken halfway to white. The face replaces it with the status word's ink
 * (ui_tone_ink of the user's colour), lifted part of the way to white. */
#define OBK_HOME_CAPTION_RGB 0xD9B4E6

/* Sets the caption's colour, 0xRRGGBB. A change redraws a line already shown.
 * LVGL task only. */
void obk_home_caption_set_ink(uint32_t rgb);
