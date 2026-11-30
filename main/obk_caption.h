/*
 * The speaking caption's logic: what line of the agent's reply is on screen,
 * and when. Pure C -- no LVGL, no FreeRTOS, no clock -- so all of it is
 * checked on the host (host/obk_caption_test.c). main/obk_home_caption.c is
 * the device side: the locking, the playback counters, the glyphs.
 *
 * WHERE THE TEXT COMES FROM. Deepgram sends the assistant's reply one
 * sentence at a time (ConversationText, role "assistant"), at about the
 * moment that sentence's audio starts streaming, with no word timings. The
 * audio is queued into the playback ring and plays seconds later, so a
 * sentence is pinned to the stream, not to the clock: obk_cap_push() records
 * how many bytes had been queued when its text arrived -- where its audio
 * starts -- and its audio runs to where the next sentence's starts (the last
 * one's: to whatever has been queued so far).
 *
 * WHEN IT SHOWS. obk_cap_update() is given what has been queued and what is
 * still in the ring, so what has left it (drained) is how far playback has
 * got. A sentence starts once drained has passed its start by the lead (the
 * audio between the ring and the speaker: the drain task's chunk and the I2S
 * DMA). Its chunks are paced across its bytes in proportion to their
 * characters. The last sentence's bytes are not all in while its audio is
 * still arriving, and what has arrived understates it (the network is faster
 * than the speaker), so until it stops arriving it is taken as at least as
 * long as its characters at a slowish speaking rate (bytes_per_char). When
 * the ring runs dry the sentence has ended and the caller fades it; a clear
 * (barge-in, an interrupt, a stopped session, any flush of the ring) takes
 * it off at once.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OBK_CAP_SLOTS 8     /* sentences kept between arrival and playback */
#define OBK_CAP_BYTES 300   /* one sentence as kept, UTF-8, NUL included */
#define OBK_CAP_CHUNKS 24   /* lines a sentence can split into */
#define OBK_CAP_LINE 96     /* one line as drawn, ASCII, NUL included */

/* The width in pixels the font advances for cp followed by next (0 at the
 * end of a line), kerning included; 0 for a character it lacks. */
typedef int (*obk_cap_measure_fn)(uint32_t cp, uint32_t next, void *ctx);

/* UTF-8 down to the printable ASCII the panel's fonts carry: typographic
 * quotes, dashes, ellipsis and odd spaces become their ASCII forms, Latin
 * letters lose their accents, anything else (and any malformed byte) is
 * dropped, and runs of white space become one space with none at the ends.
 * Writes at most cap - 1 bytes and a NUL; returns the length. */
size_t obk_cap_fold(const char *in, size_t in_len, char *out, size_t cap);

/* How many bytes of in (in_len of them) fit in cap - 1 without splitting a
 * UTF-8 sequence. */
size_t obk_cap_utf8_clip(const char *in, size_t in_len, size_t cap);

/* A line: text[off, off + len) of the folded sentence; with ellipsis, only
 * its first vis bytes are drawn, then "...". */
typedef struct {
    uint16_t off, len, vis;
    bool ellipsis;
    int16_t width; /* pixels, as drawn */
} obk_cap_chunk_t;

/* The width of s as one line. */
int obk_cap_width(const char *s, size_t len, obk_cap_measure_fn m, void *ctx);

/* Split folded text into lines of whole words, each at most maxw pixels
 * wide, greedily. A word wider than maxw on its own is a line by itself, cut
 * to fit with "..." after it -- never wrapped. Returns the number of lines. */
int obk_cap_chunk(const char *text, size_t len, int maxw, obk_cap_measure_fn m, void *ctx, obk_cap_chunk_t *out,
                  int max);

/* The line index showing at playback position pos (bytes) for a sentence
 * whose audio is [start, end), lines paced in proportion to their characters
 * out of total (which is more than theirs when the sentence was clipped). */
int obk_cap_chunk_at(uint32_t start, uint32_t end, uint32_t pos, const obk_cap_chunk_t *ch, int n, uint32_t total);

/* ---------------- the sentences ---------------- */

typedef struct {
    char text[OBK_CAP_BYTES]; /* as received, clipped at a character */
    uint32_t start;           /* bytes queued when it arrived: its audio starts here */
    uint16_t full_len;        /* bytes it had (more than strlen(text) if clipped) */
} obk_cap_sent_t;

/* The sentences, shared between whoever pushes and whoever reads: the caller
 * holds its lock around every call that takes one. */
typedef struct {
    obk_cap_sent_t s[OBK_CAP_SLOTS];
    uint32_t head; /* sentences pushed; sentence i is in s[i % OBK_CAP_SLOTS] */
    uint32_t tail; /* the oldest still kept: [tail, head) */
    uint32_t gen;  /* clears */
} obk_cap_store_t;

/* A sentence whose audio starts at start (queued bytes). The oldest goes if
 * all the slots are in use. */
void obk_cap_push(obk_cap_store_t *st, const char *utf8, uint32_t start);

/* Forget every sentence: the line comes off at once. */
void obk_cap_clear(obk_cap_store_t *st);

/* ---------------- the line on screen ---------------- */

typedef struct {
    bool have;       /* a sentence is loaded */
    uint32_t seq;    /* which */
    uint32_t gen;    /* the store's clears, as last seen */
    uint32_t queued; /* as last seen: falling means a new session */
    bool latched;    /* the ring ran dry under it: it has ended */
    int chunk;       /* its line on screen, -1 none; never goes back */
    int nch;
    uint32_t total;  /* characters the pacing divides its bytes by */
    char text[OBK_CAP_BYTES]; /* folded */
    obk_cap_chunk_t ch[OBK_CAP_CHUNKS];
} obk_cap_reader_t;

typedef struct {
    const char *line; /* the line to draw (NUL-terminated ASCII), NULL for none */
    int width;        /* its width, pixels */
    bool ended;       /* playback is past it: fade it out */
    bool cut;         /* cleared: take it off now, no fade */
    bool changed;     /* not the line last returned */
} obk_cap_view_t;

typedef struct {
    int maxw;               /* pixels a line may take */
    uint32_t lead;          /* bytes between leaving the ring and the speaker */
    uint32_t bytes_per_char; /* the last sentence is this long a character at least, while arriving */
    obk_cap_measure_fn measure;
    void *ctx;
} obk_cap_cfg_t;

void obk_cap_reader_init(obk_cap_reader_t *rd);

/*
 * One frame: queued is every byte of agent audio put in the ring this
 * session, fill what is still in it, and arriving whether queued is still
 * growing. Fills *out and line, a buffer of OBK_CAP_LINE bytes the view's
 * line points into. May drop sentences the playback has passed from the
 * store, and clears it when queued falls, so st must be the caller's alone
 * for the call: obk_home_caption.c passes its own copy of the shared store,
 * taken under the lock, never the shared one.
 */
void obk_cap_update(obk_cap_reader_t *rd, obk_cap_store_t *st, uint32_t queued, uint32_t fill, bool arriving,
                    const obk_cap_cfg_t *cfg, char *line, obk_cap_view_t *out);
