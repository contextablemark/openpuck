/*
 * The Bot palettes and the seed hash. See obk_palette.h.
 *
 * ORDER IS THE CONTRACT: the hash picks a palette by index, so the table is the
 * upstream orb-palette.ts table, row for row.
 */

#include <stddef.h>

#include "obk_palette.h"

const obk_palette_t OBK_PALETTES[8] = {
    {{0x23d5a2, 0x1fbf92, 0x7480f1, 0x85ecce}},
    {{0x8dc1f1, 0x686fdf, 0x4b4fb8, 0xa9aef8}},
    {{0x8dc1f1, 0x7480f1, 0x686fdf, 0xa9aef8}},
    {{0x23d5a2, 0x8dc1f1, 0x5e8fd9, 0xa9c9f5}},
    {{0x7480f1, 0xffac4d, 0xe8894a, 0xffd36b}},
    {{0xffac4d, 0xfa5f67, 0x686fdf, 0xff9aa0}},
    {{0xbec2ff, 0x9aa3ff, 0x7480f1, 0xb3a6f5}},
    {{0x8dc1f1, 0x23d5a2, 0x189370, 0x85ecce}},
};

/* The palettes a rerouted seed may take: everything but the starters' 0 and 6. */
static const uint8_t OTHER[6] = {1, 2, 3, 4, 5, 7};

static uint32_t fnv_unit(uint32_t h, uint32_t unit)
{
    h ^= unit;
    return h * 0x01000193u;
}

/* One code point from s at *i, advancing *i. Any invalid byte is U+FFFD and
 * consumes just itself. */
static uint32_t next_code_point(const unsigned char *s, size_t *i)
{
    unsigned char b = s[*i];
    int extra;
    uint32_t cp, min;

    (*i)++;
    if (b < 0x80) {
        return b;
    } else if (b >= 0xC2 && b <= 0xDF) {
        extra = 1; cp = b & 0x1F; min = 0x80;
    } else if (b >= 0xE0 && b <= 0xEF) {
        extra = 2; cp = b & 0x0F; min = 0x800;
    } else if (b >= 0xF0 && b <= 0xF4) {
        extra = 3; cp = b & 0x07; min = 0x10000;
    } else {
        return 0xFFFD;
    }
    for (int k = 0; k < extra; k++) {
        unsigned char c = s[*i + k];
        if ((c & 0xC0) != 0x80) {
            return 0xFFFD; /* also catches the terminating NUL */
        }
        cp = (cp << 6) | (c & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return 0xFFFD;
    }
    *i += (size_t)extra;
    return cp;
}

uint32_t obk_fnv1a_utf16(const char *utf8)
{
    uint32_t h = 0x811c9dc5u;
    const unsigned char *s = (const unsigned char *)utf8;
    size_t i = 0;

    if (s == NULL) {
        return h;
    }
    while (s[i] != 0) {
        uint32_t cp = next_code_point(s, &i);
        if (cp > 0xFFFF) {
            cp -= 0x10000;
            h = fnv_unit(h, 0xD800 + (cp >> 10));
            h = fnv_unit(h, 0xDC00 + (cp & 0x3FF));
        } else {
            h = fnv_unit(h, cp);
        }
    }
    return h;
}

static int is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* agent_ + 8-4-4-4-12 hex digits, exactly 42 characters. */
static int is_agent_id(const char *s)
{
    static const char prefix[] = "agent_";
    size_t i;

    for (i = 0; i < 6; i++) {
        if (s[i] != prefix[i]) {
            return 0;
        }
    }
    for (; i < 42; i++) {
        size_t p = i - 6; /* position within the uuid */
        if (p == 8 || p == 13 || p == 18 || p == 23) {
            if (s[i] != '-') {
                return 0;
            }
        } else if (!is_hex(s[i])) {
            return 0;
        }
    }
    return s[42] == '\0';
}

int obk_palette_index(const char *seed)
{
    if (seed == NULL || seed[0] == '\0') {
        return 0;
    }
    uint32_t h = obk_fnv1a_utf16(seed);
    int idx = (int)(h % 8);

    if ((idx == 0 || idx == 6) && is_agent_id(seed)) {
        return OTHER[(h / 8) % 6];
    }
    return idx;
}

const obk_palette_t *obk_palette_for_seed(const char *seed)
{
    return &OBK_PALETTES[obk_palette_index(seed)];
}
