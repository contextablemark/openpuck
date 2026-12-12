#pragma once

/*
 * Self-driving session soak (CONFIG_OPENBOT_SPIKE_SOAK, bench only).
 *
 * Starts and stops the agent session in a loop with nobody at the bench, and
 * logs one line per transition:
 *
 *   EVT soak cycle=<n> start
 *   EVT soak cycle=<n> ready t=<ms>
 *   EVT soak cycle=<n> stopped t=<ms>
 *   EVT soak done cycles=<n>
 *
 * The hooks let a caller act on a cycle. They are called on the soak task and
 * must not block. before_start runs just before session_ctl_request_start();
 * on_ready runs right after the "ready" line. Set them before the first cycle:
 * the task waits at least 2 s before cycle 1.
 */

#include <stdint.h>

#include "sdkconfig.h"

typedef void (*spike_soak_hook_t)(uint32_t cycle);

#if CONFIG_OPENBOT_SPIKE_SOAK

void spike_soak_start(void);
void spike_soak_set_hooks(spike_soak_hook_t before_start, spike_soak_hook_t on_ready);

#else

static inline void spike_soak_start(void) {}
static inline void spike_soak_set_hooks(spike_soak_hook_t before_start, spike_soak_hook_t on_ready)
{
    (void)before_start;
    (void)on_ready;
}

#endif
