/*
 * Test controls for the fake esp_http_client beneath obk_client.c. Not part of
 * any real API.
 *
 * Responses are queued here and handed out one per esp_http_client_open(); an
 * open with nothing queued gets 500 "{}". Each open records what the module
 * sent -- URL, method, the headers set on the handle at that moment, and the
 * body bytes written -- so a test can assert on the request it produced.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Clear the queue, the records and the clock. The heap counters survive, so a
 * leak across a reset still shows. */
void fake_http_reset(void);

void fake_http_push(int status, const char *body, bool chunked);
/* len bytes of 'x' -- deliberately not JSON. */
void fake_http_push_filler(int status, size_t len, bool chunked);
/* A server that never answers: fetch_headers and read return
 * -ESP_ERR_HTTP_EAGAIN and advance the clock 1 s per call. */
void fake_http_push_stall(void);

/* A server that dribbles: the body is read 1 byte per call and every read
 * advances the clock ms_per_read ms. */
void fake_http_push_trickle(int status, const char *body, int ms_per_read);

/* Opens since the last reset. */
int fake_http_requests(void);
/* Opens that needed a fresh connection: the first after init, close or cleanup. */
int fake_http_connects(void);

/* The value of a header at the LAST open, or NULL if it was not set. */
const char *fake_http_header(const char *key);
const char *fake_http_url(void);
const char *fake_http_method(void);
/* The bytes written for the last request, NUL-terminated. */
const char *fake_http_body(void);

/* From the config passed to the last esp_http_client_init(). */
int fake_http_timeout_ms(void);
/* The last esp_http_client_set_timeout_ms() value, or -1 if never called. */
int fake_http_last_set_timeout_ms(void);
bool fake_http_bundle_attached(void);

int64_t fake_now_us(void);

size_t fake_heap_live(void);
size_t fake_heap_peak(void);
/* How many heap_caps_malloc() calls asked for exactly n bytes, ever. */
int fake_heap_count_of_size(size_t n);
