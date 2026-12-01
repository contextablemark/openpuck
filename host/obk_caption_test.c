/*
 * The speaking caption's logic on the host (main/obk_caption.c): folding
 * UTF-8 to the fonts' ASCII, lines by measured width, pacing by bytes, lines
 * aligned to playback rather than to arrival, the last sentence, clears
 * (barge-in, interrupt, a new session), and the sentence store's bounds. The
 * font is a stub: a fixed advance per glyph from a table, with one kerning
 * pair. Host only; run by host/obk_home.sh.
 */
#include <stdio.h>
#include <string.h>

#include "obk_caption.h"

static int s_fail;

static void check(int ok, const char *what)
{
    printf("  %-66s %s\n", what, ok ? "ok" : "FAILED");
    s_fail |= !ok;
}

static void check_str(const char *got, const char *want, const char *what)
{
    const int ok = got != NULL && strcmp(got, want) == 0;
    printf("  %-66s %s", what, ok ? "ok" : "FAILED");
    if (!ok) {
        printf(" (got \"%s\", want \"%s\")", got ? got : "(null)", want);
    }
    printf("\n");
    s_fail |= !ok;
}

/* The stub font: 10 px a glyph, M and W 16, i l . , ' 5, space 6; "AV"
 * kerns by -2. */
static int adv(uint32_t cp, uint32_t next, void *ctx)
{
    (void)ctx;
    int w = 10;
    switch (cp) {
    case 'M': case 'W': w = 16; break;
    case 'i': case 'l': case '.': case ',': case '\'': w = 5; break;
    case ' ': w = 6; break;
    default: break;
    }
    if (cp == 'A' && next == 'V') {
        w -= 2;
    }
    return w;
}

static void fold_tests(void)
{
    char o[64];
    printf("caption (UTF-8):\n");
    obk_cap_fold("Hello, world.", 13, o, sizeof o);
    check_str(o, "Hello, world.", "ASCII passes through");
    const char *q = "It\xe2\x80\x99s \xe2\x80\x9c" "fine\xe2\x80\x9d \xe2\x80\x94 really\xe2\x80\xa6";
    obk_cap_fold(q, strlen(q), o, sizeof o);
    check_str(o, "It's \"fine\" - really...", "curly quotes, em dash and ellipsis fold to ASCII");
    const char *acc = "Caf\xc3\xa9 Zo\xc3\xab \xc5\x81\xc3\xb3" "d\xc5\xba Stra\xc3\x9f" "e \xc3\x86sir";
    obk_cap_fold(acc, strlen(acc), o, sizeof o);
    check_str(o, "Cafe Zoe Lodz Strasse AEsir", "Latin letters lose their accents (and \xc3\x9f, \xc3\x86 become two)");
    const char *emo = "  Sunny \xf0\x9f\x8c\x9e\t\ttoday\n \xe4\xbd\xa0\xe5\xa5\xbd  ";
    obk_cap_fold(emo, strlen(emo), o, sizeof o);
    check_str(o, "Sunny today", "emoji and other scripts dropped, white space collapsed and trimmed");
    const char bad[] = { 'a', (char)0xFF, 'b', (char)0xC3, 'c', (char)0xC0, (char)0xAF, 'd', (char)0xED, (char)0xA0,
                         (char)0x80, 'e', (char)0xE2, (char)0x80, 0 };
    obk_cap_fold(bad, sizeof bad - 1, o, sizeof o);
    check_str(o, "abcde", "malformed bytes dropped, never the character after them");
    obk_cap_fold("abcdefghij", 10, o, 6);
    check_str(o, "abcde", "output bounded (cap 6: five characters and the NUL)");
    const char two[] = "ab\xc3\xa9"; /* a, b, then a two-byte e-acute */
    check(obk_cap_utf8_clip(two, 4, 4) == 2, "clip backs off a split two-byte sequence");
    const char four[] = "x\xf0\x9f\x8c\x9e";
    check(obk_cap_utf8_clip(four, 5, 4) == 1 && obk_cap_utf8_clip(four, 5, 6) == 5,
          "clip backs off a split four-byte sequence, keeps a whole one");
}

static void chunk_tests(void)
{
    printf("caption (lines):\n");
    check(obk_cap_width("AV", 2, adv, NULL) == 18 && obk_cap_width("VA", 2, adv, NULL) == 20,
          "width uses the next glyph (kerning)");
    const char *t = "Clear skies, a light breeze, and fifteen degrees by nine.";
    obk_cap_chunk_t ch[OBK_CAP_CHUNKS];
    int n = obk_cap_chunk(t, strlen(t), 150, adv, NULL, ch, OBK_CAP_CHUNKS);
    int fits = 1, nonempty = 1, joined_ok;
    char joined[128] = "";
    for (int i = 0; i < n; i++) {
        fits &= ch[i].width <= 150 && ch[i].width == obk_cap_width(t + ch[i].off, ch[i].len, adv, NULL);
        nonempty &= ch[i].len > 0 && !ch[i].ellipsis;
        if (i) {
            strcat(joined, " ");
        }
        strncat(joined, t + ch[i].off, ch[i].len);
    }
    joined_ok = strcmp(joined, t) == 0;
    check(n == 4 && fits && nonempty, "57 characters at 150 px: 4 lines, each measured and within width");
    check(joined_ok, "the lines are the sentence, split at spaces, nothing lost");
    /* Greedy: a line takes the next word whenever it still fits. */
    int greedy = 1;
    for (int i = 0; i + 1 < n; i++) {
        const int with_next = obk_cap_width(t + ch[i].off, ch[i + 1].off + ch[i + 1].len - ch[i].off, adv, NULL);
        const size_t first = strcspn(t + ch[i + 1].off, " ");
        const int w = obk_cap_width(t + ch[i].off, ch[i + 1].off + first - ch[i].off, adv, NULL);
        greedy &= w > 150 || with_next > 150;
    }
    check(greedy, "greedy: no line could have taken the next word");
    n = obk_cap_chunk(t, strlen(t), 330, adv, NULL, ch, OBK_CAP_CHUNKS);
    check(n == 2, "330 px: the same sentence in 2 lines");
    const char *lw = "Supercalifragilisticexpialidocious indeed";
    n = obk_cap_chunk(lw, strlen(lw), 150, adv, NULL, ch, OBK_CAP_CHUNKS);
    check(n == 2 && ch[0].ellipsis && ch[0].len == 34 && ch[0].vis < 34 && ch[0].width <= 150 &&
              ch[0].width == obk_cap_width(lw, ch[0].vis, adv, NULL) + 3 * 5 && ch[1].len == 6 && !ch[1].ellipsis,
          "a word wider than a line: alone, cut with \"...\" to fit, not wrapped");
    n = obk_cap_chunk("  ", 2, 150, adv, NULL, ch, OBK_CAP_CHUNKS);
    check(n == 0, "no words, no lines");
    /* Pacing: lines of 10, 20 and 10 characters over 4000 bytes from 1000. */
    obk_cap_chunk_t p[3] = { { 0, 10, 10, false, 0 }, { 11, 20, 20, false, 0 }, { 32, 10, 10, false, 0 } };
    check(obk_cap_chunk_at(1000, 5000, 999, p, 3, 40) == -1, "pacing: nothing before the start");
    check(obk_cap_chunk_at(1000, 5000, 1999, p, 3, 40) == 0 && obk_cap_chunk_at(1000, 5000, 2000, p, 3, 40) == 1,
          "pacing: line 2 at 10/40 of the bytes");
    check(obk_cap_chunk_at(1000, 5000, 3999, p, 3, 40) == 1 && obk_cap_chunk_at(1000, 5000, 4000, p, 3, 40) == 2,
          "pacing: line 3 at 30/40");
    check(obk_cap_chunk_at(1000, 5000, 9000, p, 3, 40) == 2, "pacing: the last line holds past the end");
    check(obk_cap_chunk_at(1000, 5000, 1499, p, 3, 80) == 0 && obk_cap_chunk_at(1000, 5000, 1500, p, 3, 80) == 1 &&
              obk_cap_chunk_at(1000, 5000, 2500, p, 3, 80) == 2 && obk_cap_chunk_at(1000, 5000, 4999, p, 3, 80) == 2,
          "pacing: a clipped sentence's lines take their share, the last the rest");
}

/* ---------------- playback ---------------- */

/* A model of the ring: bytes queued and bytes played, 32 bytes a ms. */
static obk_cap_store_t st;
static obk_cap_reader_t rd;
static uint32_t queued, drained;
static char line[OBK_CAP_LINE];
static const obk_cap_cfg_t CFG = { .maxw = 150, .lead = 3840, .bytes_per_char = 2400, .measure = adv };

static obk_cap_view_t view(int arriving)
{
    obk_cap_view_t v;
    obk_cap_update(&rd, &st, queued, queued - drained, arriving, &CFG, line, &v);
    return v;
}

static void play(uint32_t bytes)
{
    drained += bytes;
    drained = drained > queued ? queued : drained;
}

static void playback_tests(void)
{
    printf("caption (playback):\n");
    memset(&st, 0, sizeof st);
    obk_cap_reader_init(&rd);
    queued = drained = 0;

    /* Sentence 1 arrives, then its audio: 22 characters, 40000 bytes. */
    obk_cap_push(&st, "Tomorrow looks lovely.", queued);
    queued += 40000;
    obk_cap_view_t v = view(1);
    check(v.line == NULL, "text arrived and audio queued, none played: nothing shown");
    play(3800);
    v = view(1);
    check(v.line == NULL, "played less than the lead (the DMA): still nothing");
    play(100);
    v = view(1);
    check_str(v.line, "Tomorrow looks", "shown once playback passes start + lead, not on arrival");
    check(v.changed && !v.ended, "a new line, not ended");
    /* Sentence 2 arrives while sentence 1 still plays: 57 characters. */
    obk_cap_push(&st, "Clear skies, a light breeze, and fifteen degrees by nine.", queued);
    queued += 110000;
    v = view(1);
    check_str(v.line, "Tomorrow looks", "a later sentence arriving changes nothing on screen");
    /* Sentence 1's lines are paced over its 40000 bytes: "Tomorrow looks"
     * is 14 of its lines' 21 characters, so line 2 at 40000 x 14 / 21. */
    play(26667 + 3840 - drained - 1);
    v = view(1);
    check_str(v.line, "Tomorrow looks", "line 1 until 14/21 of sentence 1's bytes have played");
    play(1);
    v = view(1);
    check_str(v.line, "lovely.", "line 2 at 14/21, to the byte");
    play(40000 + 3840 - drained - 1);
    v = view(1);
    check_str(v.line, "lovely.", "sentence 1 holds to its last byte (+ lead)");
    play(1);
    v = view(1);
    check_str(v.line, "Clear skies, a", "sentence 2 replaces it the moment its audio plays");
    check(st.tail == 1, "sentence 1 dropped from the store once passed");
    /* Sentence 2 is the last: its 110000 bytes are all in. */
    play(110000 * 20 / 57);
    v = view(0);
    check(v.line != NULL && strcmp(v.line, "Clear skies, a") != 0, "the last sentence paced over the bytes received");
    play(1000000);
    v = view(0);
    check(v.line != NULL && v.ended, "the ring runs dry: the last line ends (to be faded)");
    check_str(v.line, "by nine.", "and it is the sentence's last line");
    v = view(0);
    check(v.ended && !v.changed, "and stays ended");

    /* The next turn: its text arrives; the speaker is silent. */
    obk_cap_push(&st, "Anything else?", queued);
    v = view(1);
    check(v.ended, "next turn's text, no audio yet: the old line stays ended");
    queued += 30000;
    play(2000);
    v = view(1);
    check(v.ended && (v.line == NULL || strcmp(v.line, "by nine.") == 0),
          "its audio starts within the lead: the old line does not come back");
    play(2000);
    v = view(1);
    check_str(v.line, "Anything else?", "then the new sentence shows, full");
    check(!v.ended, "not ended");

    /* The last sentence while its audio is still arriving: 57 characters,
     * at least 57 x 2400 bytes long, though only 40000 are in. */
    obk_cap_clear(&st);
    v = view(1);
    check(v.cut && v.line == NULL, "a clear takes the line off at once (cut, no fade)");
    drained = queued;
    obk_cap_push(&st, "Clear skies, a light breeze, and fifteen degrees by nine.", queued);
    const uint32_t s0 = queued;
    queued += 40000;
    play(3840 + 20000);
    v = view(1);
    check_str(v.line, "Clear skies, a", "still arriving: paced as at least its characters' length, not early");
    v = view(0);
    check(v.line != NULL && strcmp(v.line, "Clear skies, a") != 0, "arrived (40000 bytes in all): paced over those");
    (void)s0;

    /* Still arriving, past its characters' length (21 x 2400): its end is
     * what has arrived, and moves out as more does. A line shown stays shown:
     * the pacing never takes the caption back to an earlier line. */
    obk_cap_clear(&st);
    view(1);
    drained = queued;
    obk_cap_push(&st, "Tomorrow looks lovely.", queued);
    queued += 60000;
    play(3840 + 42000); /* 42000 of 60000: past "Tomorrow looks"'s 14/21 */
    v = view(1);
    check_str(v.line, "lovely.", "arriving, 60000 bytes in: the second line at 42000");
    queued += 20000; /* 80000 in: 42000 is now short of 14/21 of it */
    v = view(1);
    check(v.line != NULL && strcmp(v.line, "lovely.") == 0 && !v.changed,
          "more arrives, the end moves out: the line never goes back");

    /* Barge-in mid-sentence: the ring is flushed, the store cleared, and the
     * reply's audio still in flight queues again: it must not bring it back. */
    drained = queued; /* the earlier lines have played */
    obk_cap_push(&st, "This is a long answer that the user interrupts.", queued);
    queued += 80000;
    play(3840 + 1000);
    v = view(1);
    check(v.line != NULL && strncmp(v.line, "This is a long", 14) == 0, "a reply playing: its own line");
    obk_cap_clear(&st);
    drained = queued; /* the flush */
    v = view(1);
    check(v.cut && v.line == NULL, "barge-in: cut at once");
    queued += 16000;
    play(8000);
    v = view(1);
    check(v.line == NULL && !v.cut, "the reply's audio still arriving after it: nothing comes back");
    drained = queued;

    /* An interrupted (muted) turn: its sentences arrive, none of its audio is
     * queued, so they have no length and never show. */
    obk_cap_push(&st, "Muted sentence one.", queued);
    obk_cap_push(&st, "Muted sentence two.", queued);
    v = view(1);
    check(v.line == NULL, "an interrupted turn's text, no audio: nothing shown");
    v = view(0);
    check(v.line == NULL, "nor once it stops arriving");

    /* A new session: the counters start again from zero. */
    obk_cap_push(&st, "Hello.", queued);
    queued += 20000;
    play(10000);
    v = view(1);
    check_str(v.line, "Hello.", "a line up");
    queued = 5000;
    drained = 0;
    v = view(1);
    check(v.cut && v.line == NULL && st.tail == st.head, "counters fall (new session): cut, store cleared");

    /* UTF-8 through the store, and a sentence longer than a slot. */
    obk_cap_clear(&st);
    queued = drained = 0;
    view(0);
    obk_cap_push(&st, "Na\xc3\xafve caf\xc3\xa9 \xe2\x80\x94 \xe2\x80\x9cyes\xe2\x80\x9d!", queued);
    queued += 20000;
    play(5000);
    v = view(1);
    check_str(v.line, "Naive cafe -", "UTF-8 sentence shown folded");
    char longs[400];
    memset(longs, 0, sizeof longs);
    for (int i = 0; i < 39; i++) {
        memcpy(longs + i * 10, "abcdefghi ", 10);
    }
    obk_cap_clear(&st);
    queued = drained = 0;
    view(0);
    obk_cap_push(&st, longs, 0);
    const obk_cap_sent_t *ls = &st.s[(st.head - 1) % OBK_CAP_SLOTS];
    check(strlen(ls->text) == OBK_CAP_BYTES - 1 && ls->full_len == 390, "a long sentence kept clipped, its length known");
    for (int i = 0; i < 9; i++) {
        obk_cap_push(&st, "x", queued);
    }
    check(st.head - st.tail == OBK_CAP_SLOTS, "more sentences than slots: the oldest go, the store stays bounded");
}

int main(void)
{
    fold_tests();
    chunk_tests();
    playback_tests();
    printf("caption %s\n", s_fail ? "FAILED" : "ok");
    return s_fail;
}
