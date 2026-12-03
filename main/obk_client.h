/*
 * The OpenBot REST client: four calls over HTTPS, one request per connection.
 *
 * WIRE RULES (verified on the wire, see host/testdata/obk/wire.md)
 *
 * Paths: {base}/api/v2/organizations/{org}/conversations
 *        [/{id}/messages | /runs/{runId}]
 *
 * Headers: `Authorization: Bearer obk_...`, `Content-Type: application/json`,
 * `Accept-Encoding: identity`. Never `Origin`.
 *
 * `Idempotency-Key` goes on EVERY POST; without it the server answers 400
 * VALIDATION_ERROR. Send uses `msg_id`. Create uses
 * `puck-create-<bot_id>-<boot random as 8 lowercase hex digits, PRIx32>`.
 *
 * Send body: {"id":msg_id,"text":text,"botId":bot_id}.
 *
 * Create always makes a NEW conversation; it is not find-or-create. Callers
 * reuse a known conversation id when they have one.
 *
 * Response shapes:
 *   create  201 {"conversation":{"id","name","botIds","threadId","active",
 *               "lastMessageAt"}}
 *   send    202 {"id":run_id,"queued":true}   (the id is the RUN id)
 *           a new key with the same message id -> 202 {"queued":false}
 *           a replay -> the same 202 plus `idempotent-replayed: true`
 *   run     404 CONVERSATION_RUN_NOT_FOUND while queued, then
 *           {"run":{"id","outcome":null|"succeeded"|"interrupted"|
 *           "cancelled"|"failed","endedAt"}}
 *   list    {"messages":[{"id","role":"person"|"bot"|"tool"|"system",
 *           "personId","botId","text","status","createdAt"}],"nextCursor"}
 *           newest first
 *
 * Every response carries `Content-Length` and `Connection: close` (no
 * chunking, no gzip seen; the client still handles chunked), so there is no
 * connection reuse: the client closes after every request and each request is
 * a fresh TLS handshake.
 *
 * Return codes: ESP_OK; ESP_FAIL (non-2xx, `http` still set);
 * ESP_ERR_TIMEOUT (10 s deadline); ESP_ERR_INVALID_SIZE (body truncated at
 * 32,768 B and unparseable).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define OBK_BODY_CAP   32768
#define OBK_TIMEOUT_MS 10000
#define OBK_REPLY_MAX  600

typedef struct { int http; bool queued; char run_id[64]; } obk_send_t;
typedef struct { int http; bool found; char outcome[16]; } obk_run_t;        /* found=false on 404; outcome "" while running */
typedef struct { int http; bool mine_seen; int bot_after; char reply[601]; size_t reply_len; } obk_list_t;

esp_err_t obk_client_open(void);
void obk_client_close(void);
esp_err_t obk_create_conversation(const char *bot_id, char conv_id[64]);
esp_err_t obk_send_message(const char *conv_id, const char *bot_id, const char *msg_id, const char *text, obk_send_t *out);
esp_err_t obk_get_run(const char *conv_id, const char *run_id, obk_run_t *out);
esp_err_t obk_list_after(const char *conv_id, const char *bot_id, const char *msg_id, obk_list_t *out);  /* limit=CONFIG_OPENBOT_LIST_LIMIT (3), newest first */
