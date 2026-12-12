/* Host stub: every log line is kept in host_log_last for obk_user_test.c. */
#pragma once

#include <stdio.h>

extern char host_log_last[512];

#define HOST_LOG(fmt, ...) snprintf(host_log_last, sizeof host_log_last, fmt, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) ((void)(tag), HOST_LOG(fmt, ##__VA_ARGS__))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag), HOST_LOG(fmt, ##__VA_ARGS__))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag), HOST_LOG(fmt, ##__VA_ARGS__))
