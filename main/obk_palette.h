/*
 * The Bot palettes: the eight four-colour sets an OpenBot agent's orb is drawn
 * with, and the hash that picks one from the agent's seed.
 *
 * Plain 0xRRGGBB values, no LVGL, for the same reason orb_colors.h gives.
 *
 * HOW A SEED PICKS A PALETTE
 *
 * index = obk_fnv1a_utf16(seed) % 8. An empty or NULL seed gives index 0.
 *
 * One exception: a seed shaped like an agent id,
 * ^agent_[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$
 * (case-insensitive), whose index lands on 0 or 6 is rerouted to
 * OTHER[(hash / 8) % 6] with OTHER = {1, 2, 3, 4, 5, 7}. Those two palettes
 * belong to the starter agents (general-assistant gets 6, personal-assistant
 * gets 0), so every other agent keeps off them.
 */
#pragma once

#include <stdint.h>

typedef struct {
    uint32_t c[4]; /* 0xRRGGBB, c1..c4, as orb-palette.ts:21-30 */
} obk_palette_t;

extern const obk_palette_t OBK_PALETTES[8];

/* FNV-1a over the UTF-16 code units of a UTF-8 string; offset 0x811c9dc5,
 * prime 0x01000193. */
uint32_t obk_fnv1a_utf16(const char *utf8);

/* Palette index 0..7 for a seed, by the rules above. */
int obk_palette_index(const char *seed);

/* == &OBK_PALETTES[obk_palette_index(seed)] */
const obk_palette_t *obk_palette_for_seed(const char *seed);
