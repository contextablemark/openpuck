#include "obk_client.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static const char *TAG = "obk_client";

#define API_PREFIX "/api/v2/organizations/"

static esp_http_client_handle_t s_client;
static char *s_body;             /* allocated once, never grown, never freed */
static uint32_t s_boot_random;
static bool s_boot_random_set;

esp_err_t obk_client_open(void)
{
    if (s_body == NULL) {
        s_body = heap_caps_malloc(OBK_BODY_CAP, MALLOC_CAP_SPIRAM);
        if (s_body == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (!s_boot_random_set) {
        s_boot_random = esp_random();
        s_boot_random_set = true;
    }
    if (s_client == NULL) {
        esp_http_client_config_t cfg = {
            .url = CONFIG_OPENBOT_BASE_URL,
            .timeout_ms = OBK_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .keep_alive_enable = false,
        };
        s_client = esp_http_client_init(&cfg);
        if (s_client == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

void obk_client_close(void)
{
    if (s_client != NULL) {
        esp_http_client_cleanup(s_client);
        s_client = NULL;
    }
}

/*
 * Charge the next blocking step against the overall budget: fail with
 * ESP_ERR_TIMEOUT once the deadline has passed, otherwise cap the transport's
 * per-operation timeout at the time left, so no single step can overrun it.
 */
static esp_err_t arm_step(int64_t deadline)
{
    int64_t left_us = deadline - esp_timer_get_time();
    if (left_us <= 0) {
        return ESP_ERR_TIMEOUT;
    }
    int ms = (int)((left_us + 999) / 1000);
    if (ms > OBK_TIMEOUT_MS) {
        ms = OBK_TIMEOUT_MS;
    }
    esp_http_client_set_timeout_ms(s_client, ms);
    return ESP_OK;
}

/*
 * One request, start to finish. On ESP_OK the body is in s_body, NUL-terminated
 * (*len bytes), and *http is the status. *truncated is set when the body was cut
 * at the buffer.
 *
 * The server answers `Connection: close` on every response, so there is no
 * connection to keep: the handle is cleaned up at the end of EVERY request, on
 * success, truncation, timeout and error alike. The next request reconnects
 * with a fresh TLS handshake, which is normal, not an error.
 */
static esp_err_t request(esp_http_client_method_t method, const char *path,
                         const char *idem_key, const char *body,
                         int *http, size_t *len, bool *truncated)
{
    char url[384];
    char auth[256];
    esp_err_t err;

    *http = 0;
    *len = 0;
    *truncated = false;

    err = obk_client_open();
    if (err != ESP_OK) {
        return err;
    }
    if (snprintf(url, sizeof(url), "%s" API_PREFIX "%s%s", CONFIG_OPENBOT_BASE_URL,
                 CONFIG_OPENBOT_ORG, path) >= (int)sizeof(url) ||
        snprintf(auth, sizeof(auth), "Bearer %s", CONFIG_OPENBOT_API_KEY) >= (int)sizeof(auth)) {
        err = ESP_ERR_INVALID_SIZE;
        goto done;
    }

    int64_t deadline = esp_timer_get_time() + (int64_t)OBK_TIMEOUT_MS * 1000;
    int body_len = body != NULL ? (int)strlen(body) : 0;

    esp_http_client_set_url(s_client, url);
    esp_http_client_set_method(s_client, method);
    esp_http_client_set_header(s_client, "Authorization", auth);
    esp_http_client_set_header(s_client, "Content-Type", "application/json");
    esp_http_client_set_header(s_client, "Accept-Encoding", "identity");
    if (idem_key != NULL) {
        esp_http_client_set_header(s_client, "Idempotency-Key", idem_key);
    } else {
        esp_http_client_delete_header(s_client, "Idempotency-Key");
    }

    /* The 10 s budget covers the whole request: it is re-checked after every
     * step, and each blocking step is given only the time that is left. */
    if ((err = arm_step(deadline)) != ESP_OK) {
        goto done;
    }
    err = esp_http_client_open(s_client, body_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open failed: %s", esp_err_to_name(err));
        err = ESP_FAIL;
        goto done;
    }
    if ((err = arm_step(deadline)) != ESP_OK) {
        goto done;
    }
    if (body_len > 0 && esp_http_client_write(s_client, body, body_len) != body_len) {
        ESP_LOGE(TAG, "write failed");
        err = ESP_FAIL;
        goto done;
    }

    int64_t hdr;
    do {
        if ((err = arm_step(deadline)) != ESP_OK) {
            goto done;
        }
        hdr = esp_http_client_fetch_headers(s_client);
    } while (hdr == -ESP_ERR_HTTP_EAGAIN);
    if (hdr < 0) {
        ESP_LOGE(TAG, "fetch_headers failed: %d", (int)hdr);
        err = ESP_FAIL;
        goto done;
    }
    *http = esp_http_client_get_status_code(s_client);

    size_t cap = OBK_BODY_CAP - 1;
    size_t used = 0;
    while (used < cap) {
        if ((err = arm_step(deadline)) != ESP_OK) {
            goto done;
        }
        int n = esp_http_client_read(s_client, s_body + used, (int)(cap - used));
        if (n == -ESP_ERR_HTTP_EAGAIN) {
            continue;
        }
        if (n < 0) {
            ESP_LOGE(TAG, "read failed: %d", n);
            err = ESP_FAIL;
            goto done;
        }
        if (n == 0) {
            break;
        }
        used += (size_t)n;
    }
    *truncated = used >= cap;
    s_body[used] = '\0';
    *len = used;
    err = ESP_OK;

done:
    obk_client_close();
    return err;
}

/* Parses the body left by request(); NULL becomes the right error code. */
static cJSON *parse_body(size_t len, bool truncated, esp_err_t *err)
{
    cJSON *root = cJSON_ParseWithLength(s_body, len);
    if (root == NULL) {
        *err = truncated ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
    }
    return root;
}

static bool http_ok(int http)
{
    return http >= 200 && http < 300;
}

static void copy_str(char *dst, size_t cap, const cJSON *item)
{
    dst[0] = '\0';
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        snprintf(dst, cap, "%s", item->valuestring);
    }
}

esp_err_t obk_create_conversation(const char *bot_id, char conv_id[64])
{
    char key[128];
    int http;
    size_t len;
    bool truncated;
    esp_err_t err = ESP_FAIL;

    cJSON *req = cJSON_CreateObject();
    cJSON *ids = cJSON_AddArrayToObject(req, "botIds");
    char *body = NULL;
    if (req == NULL || ids == NULL) {
        cJSON_Delete(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToArray(ids, cJSON_CreateString(bot_id));
    body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (!s_boot_random_set) {
        s_boot_random = esp_random();
        s_boot_random_set = true;
    }
    snprintf(key, sizeof(key), "puck-create-%s-%08" PRIx32, bot_id, s_boot_random);

    err = request(HTTP_METHOD_POST, "/conversations", key, body, &http, &len, &truncated);
    cJSON_free(body);
    if (err != ESP_OK) {
        return err;
    }
    if (!http_ok(http)) {
        return ESP_FAIL;
    }
    cJSON *root = parse_body(len, truncated, &err);
    if (root == NULL) {
        return err;
    }
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(root, "conversation"), "id");
    if (!cJSON_IsString(id)) {
        err = ESP_FAIL;
    } else {
        copy_str(conv_id, 64, id);
        err = ESP_OK;
    }
    cJSON_Delete(root);
    return err;
}

esp_err_t obk_send_message(const char *conv_id, const char *bot_id, const char *msg_id,
                           const char *text, obk_send_t *out)
{
    char path[160];
    size_t len;
    bool truncated;
    esp_err_t err;

    memset(out, 0, sizeof(*out));
    cJSON *req = cJSON_CreateObject();
    if (req == NULL) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(req, "id", msg_id);
    cJSON_AddStringToObject(req, "text", text);
    cJSON_AddStringToObject(req, "botId", bot_id);
    char *body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (snprintf(path, sizeof(path), "/conversations/%s/messages", conv_id) >= (int)sizeof(path)) {
        cJSON_free(body);
        return ESP_ERR_INVALID_SIZE;
    }

    err = request(HTTP_METHOD_POST, path, msg_id, body, &out->http, &len, &truncated);
    cJSON_free(body);
    if (err != ESP_OK) {
        return err;
    }
    if (!http_ok(out->http)) {
        return ESP_FAIL;
    }
    cJSON *root = parse_body(len, truncated, &err);
    if (root == NULL) {
        return err;
    }
    copy_str(out->run_id, sizeof(out->run_id), cJSON_GetObjectItemCaseSensitive(root, "id"));
    out->queued = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "queued"));
    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t obk_get_run(const char *conv_id, const char *run_id, obk_run_t *out)
{
    char path[192];
    size_t len;
    bool truncated;
    esp_err_t err;

    memset(out, 0, sizeof(*out));
    if (snprintf(path, sizeof(path), "/conversations/%s/runs/%s", conv_id, run_id) >= (int)sizeof(path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    err = request(HTTP_METHOD_GET, path, NULL, NULL, &out->http, &len, &truncated);
    if (err != ESP_OK) {
        return err;
    }
    if (out->http == 404) {
        return ESP_OK;              /* still queued: found stays false */
    }
    if (!http_ok(out->http)) {
        return ESP_FAIL;
    }
    cJSON *root = parse_body(len, truncated, &err);
    if (root == NULL) {
        return err;
    }
    out->found = true;
    copy_str(out->outcome, sizeof(out->outcome),
             cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "run"), "outcome"));
    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t obk_list_after(const char *conv_id, const char *bot_id, const char *msg_id, obk_list_t *out)
{
    char path[256];
    size_t len;
    bool truncated;
    esp_err_t err;

    memset(out, 0, sizeof(*out));
    if (snprintf(path, sizeof(path), "/conversations/%s/messages?limit=%d&botId=%s",
                 conv_id, CONFIG_OPENBOT_LIST_LIMIT, bot_id) >= (int)sizeof(path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    err = request(HTTP_METHOD_GET, path, NULL, NULL, &out->http, &len, &truncated);
    if (err != ESP_OK) {
        return err;
    }
    if (!http_ok(out->http)) {
        return ESP_FAIL;
    }
    cJSON *root = parse_body(len, truncated, &err);
    if (root == NULL) {
        return err;
    }

    /* Newest first: bot entries met before my own message sit above it, and the
     * last one met is the oldest of them, the one just above mine. */
    const char *oldest = NULL;
    int bots = 0;
    const cJSON *msg;
    cJSON_ArrayForEach(msg, cJSON_GetObjectItemCaseSensitive(root, "messages")) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(msg, "id");
        if (cJSON_IsString(id) && strcmp(id->valuestring, msg_id) == 0) {
            out->mine_seen = true;
            break;
        }
        const cJSON *role = cJSON_GetObjectItemCaseSensitive(msg, "role");
        if (cJSON_IsString(role) && strcmp(role->valuestring, "bot") == 0) {
            const cJSON *text = cJSON_GetObjectItemCaseSensitive(msg, "text");
            bots++;
            oldest = cJSON_IsString(text) ? text->valuestring : "";
        }
    }
    if (out->mine_seen) {
        out->bot_after = bots;
        if (oldest != NULL) {
            size_t n = strlen(oldest);
            if (n > OBK_REPLY_MAX) {
                n = OBK_REPLY_MAX;
            }
            memcpy(out->reply, oldest, n);
            out->reply[n] = '\0';
            out->reply_len = n;
        }
    }
    cJSON_Delete(root);
    return ESP_OK;
}
