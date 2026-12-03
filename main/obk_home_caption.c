/*
 * The openbot_home face's speaking caption, device side. See
 * obk_home_caption.h for the threading, main/obk_caption.c for which line
 * shows when.
 *
 * THE PLAYBACK POSITION. TLM's played= is not it: audio_io's s_played counts
 * bytes put INTO the playback ring, which runs seconds ahead of the speaker.
 * What has left the ring is s_played less what is still in it
 * (audio_io_ring_fill(), a hook in audio_io.c), and both count the bytes the
 * speaker will actually play: none of a muted turn's, none dropped on a full
 * ring. A sentence's start is s_played when its text arrives. Between the ring
 * and the speaker sit the drain task's 1 kB chunk and the I2S DMA (6 x 240
 * frames): about 120 ms, LEAD_BYTES.
 *
 * A MUTED TURN'S TEXT is not kept (audio_io_playback_muted(), the other hook):
 * after a tap interrupts a turn the server goes on sending the rest of it,
 * and audio_io drops its audio until the mute is released, so its sentences
 * would be pinned at a stream position that never moves -- and the next
 * reply's audio, played from there, would show them first. The test is the
 * one audio_io_play() makes for the audio arriving with them, so a sentence
 * is kept exactly when its audio is.
 *
 * THE PIXELS. The line is drawn straight into the face's canvas, after the
 * field, from the font's own 4 bpp glyphs (Montserrat Medium 28, FONT_PANEL_M,
 * already in flash) -- not through an LVGL layer, whose finish invalidates
 * the whole canvas, and not as a label object, which would float over every
 * other screen and face. What it covers is copied aside first and put back
 * before the next frame's field is drawn, so it nests with the dots' erase
 * (it is drawn after them and put back before them, and is kept inside the
 * radius ring 0's dots never reach, caption_maxw()) and leaves nothing
 * behind. Only its own box is invalidated, and only on a frame where the line
 * or its opacity changes, or the field redrew rows under it. A status word
 * other than "speaking" takes the line off in the frame it appears
 * (obk_home_caption_centre()).
 *
 * THE FADE. A line replaces the last at once. When the speech ends (the ring
 * has run dry) the last line fades out over FADE_S; a clear, the user
 * speaking, a stopped or frozen session take it off in one frame.
 */
#include "obk_home_caption.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "obk_caption.h"
#include "obk_home_raster.h"
#include "ui_fonts.h"

#ifdef OBK_HOST_TEST
/* The host's audio counters and lock: the test drives them. */
void audio_io_stats(uint32_t *played, uint32_t *dropped, uint32_t *captured);
size_t audio_io_ring_fill(void);
bool audio_io_playback_muted(void);
#define CAP_LOCK() ((void)0)
#define CAP_UNLOCK() ((void)0)
#else
#include "freertos/FreeRTOS.h"

#include "audio_io.h"
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define CAP_LOCK() portENTER_CRITICAL(&s_mux)
#define CAP_UNLOCK() portEXIT_CRITICAL(&s_mux)
#endif

/* Between leaving the ring and leaving the speaker: the drain task's 1024-byte
 * chunk and the I2S DMA's 1440 frames, at 32 bytes a millisecond. */
#define LEAD_BYTES 3840
/* While the last sentence's audio is still arriving it is taken to be at least
 * this long a character: 13.3 characters a second, slower than the agent's
 * voices speak, so lines are never early (they catch up once it has all
 * arrived, usually well before it has played). */
#define BYTES_PER_CHAR 2400
/* Arriving: queued grew within this. */
#define ARRIVING_US 300000
#define FADE_S 0.35f
/* A line's width at most, on the 466 px panel: comfortably inside ring 0 at
 * R 179, whose dots stay 185 px from the centre. Narrower when the rings are
 * drawn smaller (caption_maxw()). */
#define MAX_W_466 330

typedef struct {
    int16_t x0, y0, x1, y1;
} box_t;

typedef struct {
    obk_cap_store_t shared; /* written by the hooks, under the lock */
    uint32_t seen_q;        /* the playback counter as last read, under the lock */
    obk_cap_store_t local;  /* the LVGL task's copy */
    obk_cap_reader_t rd;
    char line[OBK_CAP_LINE];  /* this frame's */
    char shown[OBK_CAP_LINE]; /* on the canvas */
    uint16_t *save;           /* what the line covers, row by row */
    int save_w, save_h;
    int w, h, maxw;
} cap_t;

static cap_t *s_c; /* PSRAM; NULL until the face is first shown; published with release */

/* For the hooks, on other tasks: s_c with acquire, so its contents are seen. */
static inline cap_t *cap_get(void)
{
    return __atomic_load_n(&s_c, __ATOMIC_ACQUIRE);
}

/* LVGL task state: a few dozen bytes. */
static bool s_drawn;          /* the line in shown[] is on the canvas, over box */
static box_t s_box;
static uint8_t s_opa;         /* as drawn */
static bool s_want;           /* this frame: a line to draw */
static uint8_t s_want_opa;
static float s_fade;          /* opacity, 1 while speaking, falling once ended */
static box_t s_inv;           /* this frame's box to invalidate; empty x0 > x1 */
static uint32_t s_last_queued;
static int64_t s_arrived_us;
static bool s_rendered;       /* the face drew this frame (for the status hook) */
static bool s_centre_free = true; /* the status word last said "speaking" */
static lv_obj_t *s_canvas;    /* the face's, as the last frame drew the line into it */
static int64_t s_t0;
static obk_home_caption_stats_t s_st;

static uint16_t s_col[3]; /* the colour, RGB565 channel units Q8 */
static uint32_t s_col_rgb;  /* the same, as 0xRRGGBB */
static bool s_recolour;     /* the colour changed since the line was drawn */

/* ---------------- the font ---------------- */

static int measure(uint32_t cp, uint32_t next, void *ctx)
{
    (void)ctx;
    lv_font_glyph_dsc_t g;
    if (!lv_font_get_glyph_dsc(FONT_PANEL_M, &g, cp, next)) {
        return 0;
    }
    return g.adv_w;
}

/* Glyph cp's 4 bpp bitmap (rows packed, no padding), or NULL. */
static const uint8_t *glyph_bits(const lv_font_glyph_dsc_t *g)
{
    const lv_font_t *f = FONT_PANEL_M;
    const lv_font_fmt_txt_dsc_t *fd = (const lv_font_fmt_txt_dsc_t *)f->dsc;
    if (g->resolved_font != f || fd == NULL || fd->bpp != 4 || fd->bitmap_format != LV_FONT_FMT_TXT_PLAIN ||
        g->stride != 0 || g->box_w == 0 || g->box_h == 0) {
        return NULL;
    }
    return &fd->glyph_bitmap[fd->glyph_dsc[g->gid.index].bitmap_index];
}

/* Where line goes: its pen start and the box its glyphs cover, clipped. */
static bool layout(const char *line, int width, int *pen_x, int *top, box_t *b)
{
    const lv_font_t *f = FONT_PANEL_M;
    *pen_x = s_c->w / 2 - width / 2;
    *top = s_c->h / 2 - f->line_height / 2;
    int x = *pen_x;
    b->x0 = b->y0 = INT16_MAX;
    b->x1 = b->y1 = INT16_MIN;
    for (const char *p = line; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (!lv_font_get_glyph_dsc(f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
            continue;
        }
        if (g.box_w > 0 && g.box_h > 0) {
            const int gx = x + g.ofs_x, gy = *top + (f->line_height - f->base_line) - g.box_h - g.ofs_y;
            b->x0 = gx < b->x0 ? gx : b->x0;
            b->y0 = gy < b->y0 ? gy : b->y0;
            b->x1 = gx + g.box_w - 1 > b->x1 ? gx + g.box_w - 1 : b->x1;
            b->y1 = gy + g.box_h - 1 > b->y1 ? gy + g.box_h - 1 : b->y1;
        }
        x += g.adv_w;
    }
    b->x0 = b->x0 < 0 ? 0 : b->x0;
    b->y0 = b->y0 < 0 ? 0 : b->y0;
    b->x1 = b->x1 > s_c->w - 1 ? s_c->w - 1 : b->x1;
    b->y1 = b->y1 > s_c->h - 1 ? s_c->h - 1 : b->y1;
    /* And no more than the copy-aside holds. */
    b->x1 = b->x1 - b->x0 + 1 > s_c->save_w ? b->x0 + s_c->save_w - 1 : b->x1;
    b->y1 = b->y1 - b->y0 + 1 > s_c->save_h ? b->y0 + s_c->save_h - 1 : b->y1;
    return b->x0 <= b->x1 && b->y0 <= b->y1;
}

/* Blend line into px at opacity opa (0..255), inside b only. Returns pixels. */
static uint32_t draw_line(uint16_t *px, int32_t stride, const char *line, int pen_x, int top, const box_t *b,
                          uint8_t opa)
{
    const lv_font_t *f = FONT_PANEL_M;
    const uint32_t cr = s_col[0], cg = s_col[1], cb = s_col[2];
    uint32_t n = 0;
    int x = pen_x;
    for (const char *p = line; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (!lv_font_get_glyph_dsc(f, &g, (unsigned char)p[0], (unsigned char)p[1])) {
            continue;
        }
        const uint8_t *bits = glyph_bits(&g);
        if (bits != NULL) {
            const int gx = x + g.ofs_x, gy = top + (f->line_height - f->base_line) - g.box_h - g.ofs_y;
            uint32_t bit = 0; /* nibble index, rows packed */
            for (int r = 0; r < g.box_h; r++) {
                const int y = gy + r;
                for (int c = 0; c < g.box_w; c++, bit++) {
                    const int xx = gx + c;
                    const uint32_t a4 = (bit & 1) ? bits[bit >> 1] & 0x0F : bits[bit >> 1] >> 4;
                    if (a4 == 0 || y < b->y0 || y > b->y1 || xx < b->x0 || xx > b->x1) {
                        continue;
                    }
                    /* a in 0..256: the glyph's coverage times the opacity,
                     * 256 for both full; the blend rounds to nearest (as the
                     * idle clock's text, obk_home_idle.c). */
                    const uint32_t a = (a4 * 17u * opa * 256u + 32512u) / 65025u;
                    uint16_t *o = &px[(size_t)y * stride + xx];
                    const uint32_t v = *o;
                    const int32_t r5 = (int32_t)(v >> 11), g6 = (int32_t)((v >> 5) & 0x3F), b5 = (int32_t)(v & 0x1F);
                    const int32_t nr = r5 + ((((int32_t)cr - (r5 << 8)) * (int32_t)a + 32768) >> 16);
                    const int32_t ng = g6 + ((((int32_t)cg - (g6 << 8)) * (int32_t)a + 32768) >> 16);
                    const int32_t nb = b5 + ((((int32_t)cb - (b5 << 8)) * (int32_t)a + 32768) >> 16);
                    *o = (uint16_t)((nr << 11) | (ng << 5) | nb);
                    n++;
                }
            }
        }
        x += g.adv_w;
    }
    return n;
}

static void save_box(const uint16_t *px, int32_t stride, const box_t *b)
{
    const int w = b->x1 - b->x0 + 1;
    for (int y = b->y0; y <= b->y1; y++) {
        memcpy(&s_c->save[(size_t)(y - b->y0) * w], &px[(size_t)y * stride + b->x0], (size_t)w * sizeof(uint16_t));
    }
}

/* Put back rows [ya, yb] of the box. */
static uint32_t restore_rows(uint16_t *px, int32_t stride, const box_t *b, int ya, int yb)
{
    const int w = b->x1 - b->x0 + 1;
    uint32_t n = 0;
    for (int y = ya < b->y0 ? b->y0 : ya; y <= b->y1 && y <= yb; y++) {
        memcpy(&px[(size_t)y * stride + b->x0], &s_c->save[(size_t)(y - b->y0) * w], (size_t)w * sizeof(uint16_t));
        n += (uint32_t)w;
    }
    return n;
}

static void inv_add(const box_t *b)
{
    if (s_inv.x0 > s_inv.x1) {
        s_inv = *b;
        return;
    }
    s_inv.x0 = b->x0 < s_inv.x0 ? b->x0 : s_inv.x0;
    s_inv.y0 = b->y0 < s_inv.y0 ? b->y0 : s_inv.y0;
    s_inv.x1 = b->x1 > s_inv.x1 ? b->x1 : s_inv.x1;
    s_inv.y1 = b->y1 > s_inv.y1 ? b->y1 : s_inv.y1;
}

/* ---------------- hooks ---------------- */

/*
 * Under the lock, queued read under it too: counters lower than last read are
 * a new session's (audio_io_reset()), and what the store holds is the last
 * one's. Whichever side reads them first clears it -- the text hook, ahead of
 * the new session's first sentence, or a frame -- so a sentence of the new
 * session is never taken for an old one, however long the face goes without
 * a frame (the idle clock swiped up over it). Returns queued.
 */
static uint32_t read_queued(cap_t *c)
{
    uint32_t queued = 0;
    audio_io_stats(&queued, NULL, NULL);
    if (queued < c->seen_q) {
        obk_cap_clear(&c->shared);
    }
    c->seen_q = queued;
    return queued;
}

void obk_home_caption_text(const char *role, const char *content)
{
    cap_t *c = cap_get();
    if (c == NULL || role == NULL || content == NULL || strcmp(role, "assistant") != 0) {
        return;
    }
    if (audio_io_playback_muted()) {
        return; /* an interrupted turn's: its audio is being dropped too */
    }
    CAP_LOCK();
    obk_cap_push(&c->shared, content, read_queued(c));
    CAP_UNLOCK();
}

void obk_home_caption_flush(void)
{
    cap_t *c = cap_get();
    if (c == NULL) {
        return;
    }
    CAP_LOCK();
    obk_cap_clear(&c->shared);
    CAP_UNLOCK();
}

bool obk_home_caption_centre(lv_obj_t *status, const char *word)
{
    s_centre_free = word != NULL && strcmp(word, "speaking") == 0;
    const bool mine = s_rendered;
    s_rendered = false;
    if (mine && s_drawn && !s_centre_free && s_canvas != NULL) {
        /* This frame's word (a flashed confirmation, or the session moving
         * on) takes the centre now, not a frame late: the line drawn this
         * frame comes off before the frame is flushed, and comes back when
         * the word says "speaking" again. */
        obk_home_caption_hide(s_canvas);
    }
    if (!mine || !s_drawn || !s_centre_free || status == NULL) {
        return false;
    }
    if (!lv_obj_has_flag(status, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(status, LV_OBJ_FLAG_HIDDEN);
    }
    return true;
}

/* ---------------- the face's side ---------------- */

/* The widest line whose corners (half of it out from the centre, half the
 * line box up or down) stay inside the radius ring 0's dots never reach
 * (obk_home_clear_radius(), from R and the dot scale), less 2 px a side for
 * glyphs inked past their advance; and no wider than MAX_W_466. Under about
 * R 163 (at the default dot scale) the rings set it: 240 px at R 120. */
static int caption_maxw(int w)
{
    const int cap = MAX_W_466 * w / 466;
    const float clear = obk_home_clear_radius();
    const float hy = (float)FONT_PANEL_M->line_height * 0.5f + 1.0f;
    if (!(clear > hy)) {
        return cap;
    }
    const int fit = 2 * ((int)sqrtf(clear * clear - hy * hy) - 2);
    return fit < cap ? fit : cap;
}

esp_err_t obk_home_caption_init(int w, int h)
{
    if (s_c != NULL) {
        return ESP_OK;
    }
    const int save_w = w, save_h = FONT_PANEL_M->line_height + 8;
    cap_t *c = heap_caps_calloc(1, sizeof(cap_t), MALLOC_CAP_SPIRAM);
    uint16_t *save = heap_caps_malloc((size_t)save_w * save_h * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (c == NULL || save == NULL) {
        heap_caps_free(c);
        heap_caps_free(save);
        return ESP_ERR_NO_MEM;
    }
    c->save = save;
    c->save_w = save_w;
    c->save_h = save_h;
    c->w = w;
    c->h = h;
    c->maxw = caption_maxw(w);
    obk_cap_reader_init(&c->rd);
    s_col_rgb = ~OBK_HOME_CAPTION_RGB; /* differs, so the next line sets it */
    obk_home_caption_set_ink(OBK_HOME_CAPTION_RGB);
    s_recolour = false;
    __atomic_store_n(&s_c, c, __ATOMIC_RELEASE); /* last: the hooks test it */
    return ESP_OK;
}

void obk_home_caption_set_ink(uint32_t rgb)
{
    rgb &= 0xFFFFFFu;
    if (rgb == s_col_rgb) {
        return;
    }
    s_col_rgb = rgb;
    s_col[0] = (uint16_t)((((rgb >> 16) & 0xFF) * 31 * 256 + 127) / 255);
    s_col[1] = (uint16_t)((((rgb >> 8) & 0xFF) * 63 * 256 + 127) / 255);
    s_col[2] = (uint16_t)(((rgb & 0xFF) * 31 * 256 + 127) / 255);
    s_recolour = true;
}

void obk_home_caption_activate(void)
{
    s_drawn = false;
    s_want = false;
    s_fade = 0.0f;
    s_inv = (box_t){ 1, 0, 0, -1 };
}

void obk_home_caption_hide(lv_obj_t *canvas)
{
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    s_want = false;
    s_fade = 0.0f;
    if (s_c == NULL || !s_drawn || buf == NULL || buf->data == NULL) {
        return;
    }
    restore_rows((uint16_t *)buf->data, (int32_t)(buf->header.stride / sizeof(uint16_t)), &s_box, 0, s_c->h - 1);
    const lv_area_t a = { s_box.x0, s_box.y0, s_box.x1, s_box.y1 };
    lv_obj_invalidate_area(canvas, &a);
    s_drawn = false;
}

bool obk_home_caption_up(void)
{
    return s_drawn || s_want;
}

void obk_home_caption_before(lv_obj_t *canvas, int64_t now_us, float dt, bool allow)
{
    cap_t *c = s_c;
    s_rendered = true;
    s_inv = (box_t){ 1, 0, 0, -1 };
    s_st = (obk_home_caption_stats_t){ 0 };
    if (c == NULL) {
        return;
    }
    s_t0 = esp_timer_get_time();
    CAP_LOCK();
    const uint32_t queued = read_queued(c);
    CAP_UNLOCK();
    const uint32_t fill = (uint32_t)audio_io_ring_fill();
    if (queued != s_last_queued) {
        s_arrived_us = now_us;
        s_last_queued = queued;
    }
    /* A copy of the sentences when they have changed: a few kB, rarely. */
    if (c->shared.head != c->local.head || c->shared.gen != c->local.gen) {
        CAP_LOCK();
        c->local = c->shared;
        CAP_UNLOCK();
    }
    const obk_cap_cfg_t cfg = {
        .maxw = c->maxw, .lead = LEAD_BYTES, .bytes_per_char = BYTES_PER_CHAR, .measure = measure,
    };
    obk_cap_view_t v;
    obk_cap_update(&c->rd, &c->local, queued, fill, now_us - s_arrived_us < ARRIVING_US, &cfg, c->line, &v);

    /* This frame's line and opacity. */
    allow = allow && s_centre_free;
    if (!allow || v.cut) {
        s_want = false;
        s_fade = 0.0f;
    } else if (v.line != NULL && (v.changed || !v.ended)) {
        if (v.changed || !s_want) {
            memcpy(c->shown, v.line, sizeof c->shown);
        }
        s_want = true;
        s_fade = 1.0f;
    }
    if (s_want && v.ended) {
        s_fade -= dt / FADE_S;
        if (s_fade <= 0.0f) {
            s_fade = 0.0f;
            s_want = false;
        }
    }
    s_want_opa = (uint8_t)(s_fade * 255.0f + 0.5f);
    s_want = s_want && s_want_opa > 0;

    /* Put back what the old line covered, before the field: unless nothing
     * about it changes. */
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (s_drawn && buf != NULL && buf->data != NULL &&
        (!s_want || s_want_opa != s_opa || v.changed || s_recolour)) {
        s_st.px += restore_rows((uint16_t *)buf->data, (int32_t)(buf->header.stride / sizeof(uint16_t)), &s_box, 0,
                                c->h - 1);
        inv_add(&s_box);
        s_drawn = false;
    }
    s_recolour = false;
}

void obk_home_caption_after(lv_obj_t *canvas)
{
    cap_t *c = s_c;
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (c == NULL || buf == NULL || buf->data == NULL) {
        return;
    }
    s_canvas = canvas;
    uint16_t *px = (uint16_t *)buf->data;
    const int32_t stride = (int32_t)(buf->header.stride / sizeof(uint16_t));
    if (s_drawn && obk_home_rows_redrawn(s_box.y0, s_box.y1)) {
        /* The field drew over some of its rows (the glow's stripe, or the
         * whole panel): put back the rest and draw it again. */
        for (int y = s_box.y0; y <= s_box.y1; y++) {
            if (!obk_home_rows_redrawn(y, y)) {
                s_st.px += restore_rows(px, stride, &s_box, y, y);
            }
        }
        inv_add(&s_box);
        s_drawn = false;
    }
    if (s_want && !s_drawn) {
        int pen_x, top;
        box_t b;
        const int width = obk_cap_width(c->shown, strlen(c->shown), measure, NULL);
        if (layout(c->shown, width, &pen_x, &top, &b)) {
            save_box(px, stride, &b);
            s_st.px += draw_line(px, stride, c->shown, pen_x, top, &b, s_want_opa);
            s_box = b;
            s_opa = s_want_opa;
            s_drawn = true;
            inv_add(&b);
        }
    }
    if (s_inv.x0 <= s_inv.x1) {
        const lv_area_t a = { s_inv.x0, s_inv.y0, s_inv.x1, s_inv.y1 };
        lv_obj_invalidate_area(canvas, &a);
        s_st.inv_px = (uint32_t)((a.x2 - a.x1 + 1) * (a.y2 - a.y1 + 1));
        s_st.areas = 1;
    }
    s_st.us = (uint32_t)(esp_timer_get_time() - s_t0);
}

void obk_home_caption_last_stats(obk_home_caption_stats_t *s)
{
    if (s != NULL) {
        *s = s_st;
    }
}
