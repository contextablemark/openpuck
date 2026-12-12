/* Host stub: quiet by default. Set HOST_LOG=1 in the environment to see it. */
#pragma once
#include <stdio.h>
#include <stdlib.h>

static inline int host_log_on(void)
{
    static int cached = -1;
    if (cached < 0) {
        cached = getenv("HOST_LOG") != NULL;
    }
    return cached;
}

#define HOST_LOG(level, tag, fmt, ...) \
    do { if (host_log_on()) fprintf(stderr, "[" level "] %s: " fmt "\n", tag, ##__VA_ARGS__); } while (0)

#define ESP_LOGE(tag, fmt, ...) HOST_LOG("E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) HOST_LOG("W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) HOST_LOG("I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) HOST_LOG("D", tag, fmt, ##__VA_ARGS__)
