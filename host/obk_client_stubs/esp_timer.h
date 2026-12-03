#pragma once

#include <stdint.h>

/* The fake clock in fake_http.c: it moves only when a stalled response is
 * polled, so a timeout is a count of polls rather than a wait. */
int64_t esp_timer_get_time(void);
