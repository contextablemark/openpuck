/*
 * esp_http_client, as much of it as obk_client.c can tell apart: a handle that
 * keeps its headers across requests, a connection that is reused until it is
 * closed, and a response that arrives in TCP-segment-sized reads.
 *
 * The header persistence matters. Real IDF keeps every set_header on the handle
 * until delete_header or cleanup, so a header set for one request rides along
 * on the next -- which is exactly the leak a client reusing one handle has to
 * guard against, and it would not show up if this stub forgot them per request.
 *
 * Everything the fake keeps for itself uses plain malloc, so the heap_caps
 * counters see only what the module under test allocates.
 */
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "fake_http.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_HEADERS    16
#define MAX_QUEUE      32
#define MAX_SIZES      256
#define READ_CHUNK     1460         /* one TCP segment */
#define STALL_STEP_US  1000000

int host_log_enabled;

typedef struct {
    char *key;
    char *value;
} header_t;

typedef struct {
    int status;
    char *body;
    size_t len;
    bool chunked;
    bool stall;
    int trickle_ms;
} response_t;

struct esp_http_client {
    char *url;
    esp_http_client_method_t method;
    header_t headers[MAX_HEADERS];
    int n_headers;
    bool connected;
    bool has_response;
    response_t resp;
    size_t pos;
};

static response_t s_queue[MAX_QUEUE];
static int s_queued;

static int s_requests;
static int s_connects;
static header_t s_snap[MAX_HEADERS];
static int s_n_snap;
static char *s_url;
static const char *s_method;
static char *s_body;
static size_t s_body_len;
static int s_timeout_ms;
static int s_set_timeout_ms = -1;
static bool s_bundle;
static int64_t s_now_us;

static size_t s_heap_live;
static size_t s_heap_peak;
static struct { size_t size; int count; } s_sizes[MAX_SIZES];
static int s_n_sizes;

static void *xmalloc(size_t n)
{
    void *p = malloc(n);
    if (p == NULL) {
        fprintf(stderr, "fake_http: out of memory\n");
        abort();
    }
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

static void headers_clear(header_t *h, int *n)
{
    for (int i = 0; i < *n; i++) {
        free(h[i].key);
        free(h[i].value);
    }
    *n = 0;
}

static void response_drop(esp_http_client_handle_t c)
{
    if (c->has_response) {
        free(c->resp.body);
        c->has_response = false;
    }
}

static void push(response_t r)
{
    if (s_queued == MAX_QUEUE) {
        fprintf(stderr, "fake_http: response queue full\n");
        abort();
    }
    s_queue[s_queued++] = r;
}

/* ---- test controls ---- */

void fake_http_reset(void)
{
    for (int i = 0; i < s_queued; i++) {
        free(s_queue[i].body);
    }
    s_queued = 0;
    s_requests = 0;
    s_connects = 0;
    headers_clear(s_snap, &s_n_snap);
    free(s_url);
    s_url = NULL;
    s_method = NULL;
    free(s_body);
    s_body = NULL;
    s_body_len = 0;
    s_timeout_ms = 0;
    s_set_timeout_ms = -1;
    s_bundle = false;
    s_now_us = 0;
}

void fake_http_push(int status, const char *body, bool chunked)
{
    push((response_t){ .status = status, .body = xstrdup(body),
                       .len = strlen(body), .chunked = chunked });
}

void fake_http_push_filler(int status, size_t len, bool chunked)
{
    char *body = xmalloc(len + 1);
    memset(body, 'x', len);
    body[len] = '\0';
    push((response_t){ .status = status, .body = body, .len = len, .chunked = chunked });
}

void fake_http_push_trickle(int status, const char *body, int ms_per_read)
{
    push((response_t){ .status = status, .body = xstrdup(body),
                       .len = strlen(body), .trickle_ms = ms_per_read });
}

void fake_http_push_stall(void)
{
    push((response_t){ .stall = true });
}

int fake_http_requests(void) { return s_requests; }
int fake_http_connects(void) { return s_connects; }

const char *fake_http_header(const char *key)
{
    for (int i = 0; i < s_n_snap; i++) {
        if (strcasecmp(s_snap[i].key, key) == 0) {
            return s_snap[i].value;
        }
    }
    return NULL;
}

const char *fake_http_url(void) { return s_url; }
const char *fake_http_method(void) { return s_method; }
const char *fake_http_body(void) { return s_body != NULL ? s_body : ""; }
int fake_http_timeout_ms(void) { return s_timeout_ms; }
int fake_http_last_set_timeout_ms(void) { return s_set_timeout_ms; }
bool fake_http_bundle_attached(void) { return s_bundle; }
int64_t fake_now_us(void) { return s_now_us; }

size_t fake_heap_live(void) { return s_heap_live; }
size_t fake_heap_peak(void) { return s_heap_peak; }

int fake_heap_count_of_size(size_t n)
{
    for (int i = 0; i < s_n_sizes; i++) {
        if (s_sizes[i].size == n) {
            return s_sizes[i].count;
        }
    }
    return 0;
}

/* ---- the IDF surface ---- */

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK:                   return "ESP_OK";
    case ESP_FAIL:                 return "ESP_FAIL";
    case ESP_ERR_NO_MEM:           return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:      return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:    return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:     return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:        return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_TIMEOUT:          return "ESP_ERR_TIMEOUT";
    case ESP_ERR_HTTP_CONNECT:     return "ESP_ERR_HTTP_CONNECT";
    case ESP_ERR_HTTP_WRITE_DATA:  return "ESP_ERR_HTTP_WRITE_DATA";
    case ESP_ERR_HTTP_FETCH_HEADER:return "ESP_ERR_HTTP_FETCH_HEADER";
    case ESP_ERR_HTTP_EAGAIN:      return "ESP_ERR_HTTP_EAGAIN";
    default:                       return "UNKNOWN ERROR";
    }
}

esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void)conf;
    return ESP_OK;
}

int64_t esp_timer_get_time(void) { return s_now_us; }

uint32_t esp_random(void) { return 0x1234abcd; }

typedef union {
    size_t size;
    max_align_t align;
} heap_hdr_t;

static void *heap_alloc(size_t size)
{
    heap_hdr_t *h = malloc(sizeof(*h) + size);
    if (h == NULL) {
        return NULL;
    }
    h->size = size;
    s_heap_live += size;
    if (s_heap_live > s_heap_peak) {
        s_heap_peak = s_heap_live;
    }
    return h + 1;
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    int i = 0;
    while (i < s_n_sizes && s_sizes[i].size != size) {
        i++;
    }
    if (i == s_n_sizes && s_n_sizes < MAX_SIZES) {
        s_sizes[s_n_sizes].size = size;
        s_sizes[s_n_sizes].count = 0;
        s_n_sizes++;
    }
    if (i < s_n_sizes) {
        s_sizes[i].count++;
    }
    return heap_alloc(size);
}

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    (void)caps;
    if (size != 0 && n > SIZE_MAX / size) {
        return NULL;
    }
    void *p = heap_alloc(n * size);
    if (p != NULL) {
        memset(p, 0, n * size);
    }
    return p;
}

void heap_caps_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    heap_hdr_t *h = (heap_hdr_t *)ptr - 1;
    s_heap_live -= h->size;
    free(h);
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    esp_http_client_handle_t c = xmalloc(sizeof(*c));
    memset(c, 0, sizeof(*c));
    c->url = xstrdup(config->url != NULL ? config->url : "");
    c->method = HTTP_METHOD_GET;
    s_timeout_ms = config->timeout_ms;
    s_bundle = config->crt_bundle_attach != NULL;
    return c;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout_ms)
{
    (void)client;
    s_set_timeout_ms = timeout_ms;
    return ESP_OK;
}

esp_err_t esp_http_client_set_url(esp_http_client_handle_t client, const char *url)
{
    free(client->url);
    client->url = xstrdup(url);
    return ESP_OK;
}

esp_err_t esp_http_client_set_method(esp_http_client_handle_t client, esp_http_client_method_t method)
{
    client->method = method;
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    for (int i = 0; i < client->n_headers; i++) {
        if (strcasecmp(client->headers[i].key, key) == 0) {
            free(client->headers[i].value);
            client->headers[i].value = xstrdup(value);
            return ESP_OK;
        }
    }
    if (client->n_headers == MAX_HEADERS) {
        return ESP_ERR_NO_MEM;
    }
    client->headers[client->n_headers].key = xstrdup(key);
    client->headers[client->n_headers].value = xstrdup(value);
    client->n_headers++;
    return ESP_OK;
}

esp_err_t esp_http_client_delete_header(esp_http_client_handle_t client, const char *key)
{
    for (int i = 0; i < client->n_headers; i++) {
        if (strcasecmp(client->headers[i].key, key) == 0) {
            free(client->headers[i].key);
            free(client->headers[i].value);
            client->headers[i] = client->headers[--client->n_headers];
            return ESP_OK;
        }
    }
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    (void)write_len;
    s_requests++;
    if (!client->connected) {
        s_connects++;
        client->connected = true;
    }

    headers_clear(s_snap, &s_n_snap);
    for (int i = 0; i < client->n_headers; i++) {
        s_snap[i].key = xstrdup(client->headers[i].key);
        s_snap[i].value = xstrdup(client->headers[i].value);
    }
    s_n_snap = client->n_headers;
    free(s_url);
    s_url = xstrdup(client->url);
    s_method = (client->method == HTTP_METHOD_POST) ? "POST" : "GET";
    free(s_body);
    s_body = NULL;
    s_body_len = 0;

    response_drop(client);
    if (s_queued > 0) {
        client->resp = s_queue[0];
        memmove(s_queue, s_queue + 1, (size_t)(s_queued - 1) * sizeof(s_queue[0]));
        s_queued--;
    } else {
        client->resp = (response_t){ .status = 500, .body = xstrdup("{}"), .len = 2 };
    }
    client->has_response = true;
    client->pos = 0;
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len)
{
    (void)client;
    if (len < 0) {
        return -1;
    }
    char *grown = realloc(s_body, s_body_len + (size_t)len + 1);
    if (grown == NULL) {
        return -1;
    }
    s_body = grown;
    memcpy(s_body + s_body_len, buffer, (size_t)len);
    s_body_len += (size_t)len;
    s_body[s_body_len] = '\0';
    return len;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    if (!client->has_response) {
        return ESP_FAIL;
    }
    if (client->resp.stall) {
        s_now_us += STALL_STEP_US;
        return -ESP_ERR_HTTP_EAGAIN;
    }
    return client->resp.chunked ? 0 : (int64_t)client->resp.len;
}

bool esp_http_client_is_chunked_response(esp_http_client_handle_t client)
{
    return client->has_response && client->resp.chunked;
}

int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len)
{
    if (!client->has_response) {
        return ESP_FAIL;
    }
    if (client->resp.stall) {
        s_now_us += STALL_STEP_US;
        return -ESP_ERR_HTTP_EAGAIN;
    }
    size_t left = client->resp.len - client->pos;
    size_t n = len < 0 ? 0 : (size_t)len;
    if (client->resp.trickle_ms > 0 && left > 0) {
        s_now_us += (int64_t)client->resp.trickle_ms * 1000;
        if (n > 1) {
            n = 1;
        }
    }
    if (n > READ_CHUNK) {
        n = READ_CHUNK;
    }
    if (n > left) {
        n = left;
    }
    memcpy(buffer, client->resp.body + client->pos, n);
    client->pos += n;
    return (int)n;
}

int esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    return client->has_response ? client->resp.status : 0;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t client)
{
    client->connected = false;
    return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    if (client == NULL) {
        return ESP_FAIL;
    }
    response_drop(client);
    headers_clear(client->headers, &client->n_headers);
    free(client->url);
    free(client);
    return ESP_OK;
}
