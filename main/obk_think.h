/*
 * The think fallback: a second think provider for when the first one fails.
 * See obk_think.c.
 */
#pragma once

#include <stdbool.h>

#include "cJSON.h"

/*
 * Turns agent.think from one provider object into a two-entry list: the
 * existing entry, then `type`/`model` with a reference to the same functions.
 * Leaves agent.think as it was if anything is missing or an allocation fails.
 * Returns true when the fallback was added.
 */
bool obk_think_add_fallback(cJSON *agent, const char *type, const char *model);
