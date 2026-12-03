#pragma once

#include <stdint.h>

/* Always 0x1234abcd, so anything derived from it is reproducible. */
uint32_t esp_random(void);
