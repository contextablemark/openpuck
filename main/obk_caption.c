/*
 * The speaking caption's logic. See obk_caption.h; checked by
 * host/obk_caption_test.c.
 */
#include "obk_caption.h"

#include <string.h>

/* ---------------- text ---------------- */

/* U+00C0 .. U+017F without their accents; '*' marks the ones that fold to
 * two letters (FOLD2). Made with Python's unicodedata (NFKD, marks dropped). */
static const char FOLD1[] = "AAAAAA*CEEEEIIIIDNOOOOOxOUUUUY**aaaaaa*ceeeeiiiidnooooo/ouuuuy*y"
                            "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi**JjKkkLlLlLlLlLl"
                            "NnNnNnnNnOoOoOo**RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
static const struct {
    uint16_t cp;
    char s[3];
} FOLD2[] = {
    { 0xC6, "AE" }, { 0xDE, "Th" }, { 0xDF, "ss" }, { 0xE6, "ae" }, { 0xFE, "th" },
    { 0x132, "IJ" }, { 0x133, "ij" }, { 0x152, "OE" }, { 0x153, "oe" },
};

/* The next code point of s[i, n), advancing *i; -1 for a malformed byte
 * (skipped alone), so nothing malformed can swallow what follows it. */
static int32_t utf8_next(const unsigned char *s, size_t n, size_t *i)
{
    const unsigned char c = s[*i];
    if (c < 0x80) {
        (*i)++;
        return c;
    }
    int len;
    int32_t cp, min;
    if ((c & 0xE0) == 0xC0) {
        len = 2, cp = c & 0x1F, min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3, cp = c & 0x0F, min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4, cp = c & 0x07, min = 0x10000;
    } else {
        (*i)++;
        return -1;
    }
    if (*i + (size_t)len > n) {
        (*i)++;
        return -1;
    }
    for (int k = 1; k < len; k++) {
        const unsigned char cc = s[*i + (size_t)k];
        if ((cc & 0xC0) != 0x80) {
            (*i)++;
            return -1;
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        (*i)++;
        return -1;
    }
    *i += (size_t)len;
    return cp;
}

/* What cp folds to: up to three ASCII bytes into o, " " for white space, ""
 * to drop it. */
static const char *fold_cp(int32_t cp, char o[4])
{
    o[0] = o[1] = o[2] = o[3] = 0;
    if (cp < 0) {
        return o;
    }
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F ||
        cp == 0x205F || cp == 0x3000) {
        o[0] = ' ';
        return o;
    }
    if (cp >= 0x20 && cp < 0x7F) {
        o[0] = (char)cp;
        return o;
    }
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032: case 0x00B4:
        o[0] = '\'';
        return o;
    case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0x2033: case 0x00AB: case 0x00BB:
        o[0] = '"';
        return o;
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212:
        o[0] = '-';
        return o;
    case 0x2026:
        memcpy(o, "...", 3);
        return o;
    case 0x00B0:
        memcpy(o, "deg", 3);
        return o;
    default:
        break;
    }
    if (cp >= 0xC0 && cp < 0x180) {
        const char f = FOLD1[cp - 0xC0];
        if (f != '*') {
            o[0] = f;
            return o;
        }
        for (size_t k = 0; k < sizeof FOLD2 / sizeof FOLD2[0]; k++) {
            if (FOLD2[k].cp == cp) {
                memcpy(o, FOLD2[k].s, 2);
                return o;
            }
        }
    }
    return o; /* emoji, other scripts, controls: dropped */
}

size_t obk_cap_fold(const char *in, size_t in_len, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    const unsigned char *s = (const unsigned char *)in;
    size_t i = 0, n = 0;
    bool space = false; /* one owed before the next character */
    while (i < in_len && s[i] != 0) {
        char o[4];
        fold_cp(utf8_next(s, in_len, &i), o);
        for (int k = 0; k < 3 && o[k]; k++) {
            if (o[k] == ' ') {
                space = n > 0;
                continue;
            }
            if (n + (space ? 2 : 1) > cap - 1) {
                out[n] = 0;
                return n;
            }
            if (space) {
                out[n++] = ' ';
                space = false;
            }
            out[n++] = o[k];
        }
    }
    out[n] = 0;
    return n;
}

size_t obk_cap_utf8_clip(const char *in, size_t in_len, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    if (in_len <= cap - 1) {
        return in_len;
    }
    size_t n = cap - 1;
    /* Back off continuation bytes to the start of the sequence n cuts. */
    while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80) {
        n--;
    }
    return n;
}

/* ---------------- lines ---------------- */

/* The width of s[0, n) followed by "..." when ell. */
static int span_width(const char *s, size_t n, bool ell, obk_cap_measure_fn m, void *ctx)
{
    int w = 0;
    for (size_t i = 0; i < n; i++) {
        const uint32_t next = i + 1 < n ? (unsigned char)s[i + 1] : ell ? '.' : 0;
        w += m((unsigned char)s[i], next, ctx);
    }
    if (ell) {
        w += m('.', '.', ctx) * 2 + m('.', 0, ctx);
    }
    return w;
}

int obk_cap_width(const char *s, size_t len, obk_cap_measure_fn m, void *ctx)
{
    return span_width(s, len, false, m, ctx);
}

int obk_cap_chunk(const char *text, size_t len, int maxw, obk_cap_measure_fn m, void *ctx, obk_cap_chunk_t *out,
                  int max)
{
    int n = 0;
    size_t i = 0;
    while (i < len && n < max) {
        while (i < len && text[i] == ' ') {
            i++;
        }
        if (i >= len) {
            break;
        }
        /* The first word, then more while the line still fits. */
        size_t e = i;
        while (e < len && text[e] != ' ') {
            e++;
        }
        obk_cap_chunk_t *c = &out[n];
        c->off = (uint16_t)i;
        c->len = (uint16_t)(e - i);
        c->vis = c->len;
        c->ellipsis = false;
        c->width = (int16_t)span_width(text + i, e - i, false, m, ctx);
        if (c->width > maxw) {
            /* One word too wide for a line: as much of it as fits with "...". */
            size_t v = e - i;
            int w = c->width;
            while (v > 1 && (w = span_width(text + i, v - 1, true, m, ctx)) > maxw) {
                v--;
            }
            c->vis = (uint16_t)(v > 1 ? v - 1 : 1);
            c->ellipsis = true;
            c->width = (int16_t)span_width(text + i, c->vis, true, m, ctx);
        } else {
            for (;;) {
                size_t f = e;
                while (f < len && text[f] == ' ') {
                    f++;
                }
                if (f >= len) {
                    break;
                }
                size_t g = f;
                while (g < len && text[g] != ' ') {
                    g++;
                }
                const int w = span_width(text + i, g - i, false, m, ctx);
                if (w > maxw) {
                    break;
                }
                e = g;
                c->len = c->vis = (uint16_t)(e - i);
                c->width = (int16_t)w;
            }
        }
        n++;
        i = e;
    }
    return n;
}

int obk_cap_chunk_at(uint32_t start, uint32_t end, uint32_t pos, const obk_cap_chunk_t *ch, int n, uint32_t total)
{
    if (n <= 0 || pos < start) {
        return -1;
    }
    const uint64_t dur = end > start ? end - start : 0;
    const uint64_t into = pos - start;
    uint32_t cum = 0;
    int k = 0;
    /* The last line takes whatever is left, to the end and past it. */
    for (int j = 0; j < n - 1; j++) {
        cum += ch[j].len;
        if (total == 0 || into * total < dur * cum) {
            break;
        }
        k = j + 1;
    }
    return k;
}

/* ---------------- the sentences ---------------- */

void obk_cap_push(obk_cap_store_t *st, const char *utf8, uint32_t start)
{
    const size_t full = strlen(utf8);
    obk_cap_sent_t *s = &st->s[st->head % OBK_CAP_SLOTS];
    const size_t n = obk_cap_utf8_clip(utf8, full, sizeof s->text);
    memcpy(s->text, utf8, n);
    s->text[n] = 0;
    s->start = start;
    s->full_len = (uint16_t)(full > 0xFFFF ? 0xFFFF : full);
    st->head++;
    if (st->head - st->tail > OBK_CAP_SLOTS) {
        st->tail = st->head - OBK_CAP_SLOTS;
    }
}

void obk_cap_clear(obk_cap_store_t *st)
{
    st->tail = st->head;
    st->gen++;
}

/* ---------------- the line on screen ---------------- */

void obk_cap_reader_init(obk_cap_reader_t *rd)
{
    memset(rd, 0, sizeof *rd);
    rd->chunk = -1;
}

/* Sentence seq's audio has begun leaving the speaker: drained is past its
 * start by the lead, or the ring has emptied with some of it gone. */
static bool started(const obk_cap_sent_t *s, uint32_t drained, uint32_t fill, uint32_t lead)
{
    return drained > s->start && (drained - s->start >= lead || fill == 0);
}

static void load(obk_cap_reader_t *rd, const obk_cap_sent_t *s, uint32_t seq, const obk_cap_cfg_t *cfg)
{
    rd->have = true;
    rd->seq = seq;
    rd->latched = false;
    rd->chunk = -1;
    const size_t kept = strlen(s->text);
    const size_t n = obk_cap_fold(s->text, kept, rd->text, sizeof rd->text);
    rd->nch = obk_cap_chunk(rd->text, n, cfg->maxw, cfg->measure, cfg->ctx, rd->ch, OBK_CAP_CHUNKS);
    uint32_t chars = 0;
    for (int i = 0; i < rd->nch; i++) {
        chars += rd->ch[i].len;
    }
    /* Clipped on arrival: the lines it kept cover their share of its audio,
     * the last of them the rest. */
    rd->total = kept > 0 && s->full_len > kept ? (uint32_t)((uint64_t)chars * s->full_len / kept) : chars;
}

void obk_cap_update(obk_cap_reader_t *rd, obk_cap_store_t *st, uint32_t queued, uint32_t fill, bool arriving,
                    const obk_cap_cfg_t *cfg, char *line, obk_cap_view_t *out)
{
    const int was = rd->have ? rd->chunk : -1;
    const uint32_t was_seq = rd->seq;
    memset(out, 0, sizeof *out);
    /* Cleared, or a new session (its counters start again from 0): what was
     * kept belongs to audio that is gone. */
    if (st->gen != rd->gen || queued < rd->queued) {
        if (queued < rd->queued) {
            obk_cap_clear(st);
        }
        rd->gen = st->gen;
        out->cut = rd->have && rd->chunk >= 0;
        rd->have = false;
        rd->chunk = -1;
    }
    rd->queued = queued;
    const uint32_t drained = queued > fill ? queued - fill : 0;

    /* The latest sentence playback has reached. */
    uint32_t cur = st->head;
    for (uint32_t i = st->head; i != st->tail; i--) {
        if (started(&st->s[(i - 1) % OBK_CAP_SLOTS], drained, fill, cfg->lead)) {
            cur = i - 1;
            break;
        }
    }
    if (cur == st->head) {
        out->changed = was >= 0;
        out->ended = true;
        return;
    }
    st->tail = cur; /* the ones before it are done with */
    const obk_cap_sent_t *s = &st->s[cur % OBK_CAP_SLOTS];
    if (!rd->have || rd->seq != cur) {
        load(rd, s, cur, cfg);
    }
    const bool last = cur + 1 == st->head;
    /* The ring running dry under it is its end, and it stays ended -- unless
     * it is still the last sentence and its own audio comes again (a stall). */
    if (fill == 0) {
        rd->latched = true;
    } else if (last) {
        rd->latched = false;
    }
    uint32_t end = last ? queued : st->s[(cur + 1) % OBK_CAP_SLOTS].start;
    if (last && arriving) {
        const uint64_t at_least = (uint64_t)s->start + (uint64_t)rd->total * cfg->bytes_per_char;
        end = at_least > end ? (uint32_t)(at_least > UINT32_MAX ? UINT32_MAX : at_least) : end;
    }
    const uint32_t pos = fill == 0 || drained < cfg->lead ? drained : drained - cfg->lead;
    int k = obk_cap_chunk_at(s->start, end, pos < s->start ? s->start : pos, rd->ch, rd->nch, rd->total);
    k = k < rd->chunk ? rd->chunk : k; /* the end can move out while it arrives: never back */
    rd->chunk = k;
    if (k < 0 || k >= rd->nch) {
        out->changed = was >= 0;
        out->ended = true;
        return;
    }
    const obk_cap_chunk_t *c = &rd->ch[k];
    size_t n = c->vis < OBK_CAP_LINE - 4 ? c->vis : OBK_CAP_LINE - 4;
    memcpy(line, rd->text + c->off, n);
    if (c->ellipsis) {
        memcpy(line + n, "...", 3);
        n += 3;
    }
    line[n] = 0;
    out->line = line;
    out->width = c->width;
    out->ended = rd->latched;
    out->changed = was != k || was_seq != cur;
}
