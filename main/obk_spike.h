#pragma once

/*
 * Experiment 1 driver (CONFIG_OPENBOT_SPIKE_DUAL, bench only).
 *
 * Registers the soak hooks and drives OpenBot calls while the voice session
 * runs, logging one line per event:
 *
 *   EVT obk window open cycle=<n> what=<send|run|list|create>
 *   EVT obk window close cycle=<n> what=<...> ms=<dur> http=<code> dmamin=<bytes> intmin=<bytes>
 *   EVT obk cycle=<n> send=<http> queued=<0|1> run=<id> polls=<k> outcome=<...> reply_len=<n> total_ms=<ms>
 *
 * Arms the MIDTURN and COLLIDE scenarios and enforces the ONE_AT_A_TIME gate.
 * Never touches flash or NVS.
 */

#include "sdkconfig.h"

#if CONFIG_OPENBOT_SPIKE_DUAL

void obk_spike_start(void);

#else

static inline void obk_spike_start(void) {}

#endif
