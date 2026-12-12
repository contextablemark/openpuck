/*
 * Exercises main/obk_client.c against a fake esp_http_client.
 *
 * The wire rules in obk_client.h were found by probing the live API, so the
 * tests pin them: the headers, the paths, the bodies, the Idempotency-Key on
 * every POST, the absence of Origin, the 32 KB body cap and the 10 s deadline.
 *
 * The real main/obk_client.c is compiled here. Only the HTTP client beneath it
 * is fake (host/obk_client_stubs).
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "fake_http.h"
#include "obk_client.h"

#define ORG_URL "https://api.example.test/api/v2/organizations/org-1/conversations"

static int failures;
static int total;

static void check(const char *what, int ok)
{
    printf("%-36s %s\n", what, ok ? "ok" : "FAILED");
    total++;
    if (!ok) {
        failures++;
    }
}

static int streq(const char *a, const char *b)
{
    return a && b && strcmp(a, b) == 0;
}

static int ends_with(const char *s, const char *suffix)
{
    if (!s || !suffix) {
        return 0;
    }
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* A fresh fake and a fresh client. */
static void begin(void)
{
    fake_http_reset();
    obk_client_open();
}

static void send_sets_idempotency_key(void)
{
    obk_send_t s;
    obk_run_t r;
    char id[64] = "";
    int ok = 1;

    begin();
    fake_http_push(202, "{\"id\":\"r-1\",\"queued\":true}", false);
    ok &= obk_send_message("c-1", "agent_bot", "m-1", "hi", &s) == ESP_OK;
    ok &= streq(fake_http_header("Idempotency-Key"), "m-1");
    ok &= streq(fake_http_header("Authorization"), "Bearer obk_test");
    ok &= streq(fake_http_header("Content-Type"), "application/json");
    ok &= streq(fake_http_header("Accept-Encoding"), "identity");
    ok &= streq(fake_http_method(), "POST");
    ok &= streq(fake_http_url(), ORG_URL "/c-1/messages");
    ok &= streq(fake_http_body(), "{\"id\":\"m-1\",\"text\":\"hi\",\"botId\":\"agent_bot\"}");

    /* A GET carries no key. (Each request opens a fresh handle, so this
     * checks the request, not that a key set earlier was removed.) */
    fake_http_push(200, "{\"run\":{\"id\":\"r-1\",\"outcome\":null}}", false);
    ok &= obk_get_run("c-1", "r-1", &r) == ESP_OK;
    ok &= fake_http_header("Idempotency-Key") == NULL;

    /* Create is a POST too, and the server rejects a POST without a key. */
    fake_http_push(201,
        "{\"conversation\":{\"id\":\"c-9\",\"name\":\"General Assistant\","
        "\"botIds\":[\"agent_bot\"],\"threadId\":\"t-1\",\"active\":true,"
        "\"lastMessageAt\":null}}", false);
    ok &= obk_create_conversation("agent_bot", id) == ESP_OK;
    ok &= streq(id, "c-9");
    ok &= streq(fake_http_method(), "POST");
    ok &= streq(fake_http_url(), ORG_URL);
    ok &= streq(fake_http_body(), "{\"botIds\":[\"agent_bot\"]}");
    ok &= streq(fake_http_header("Idempotency-Key"), "puck-create-agent_bot-1234abcd");
    check("send_sets_idempotency_key", ok);
}

static void send_202_parses_run_id(void)
{
    obk_send_t s;
    int ok;

    begin();
    fake_http_push(202, "{\"id\":\"r-1\",\"queued\":true}", false);
    ok = obk_send_message("c-1", "agent_bot", "m-1", "hi", &s) == ESP_OK;
    ok &= streq(s.run_id, "r-1");
    ok &= s.queued;
    ok &= s.http == 202;
    check("send_202_parses_run_id", ok);
}

static void send_replay_queued_false(void)
{
    obk_send_t s;
    int ok;

    begin();
    fake_http_push(202, "{\"queued\":false}", false);
    ok = obk_send_message("c-1", "agent_bot", "m-1", "hi", &s) == ESP_OK;
    ok &= !s.queued;
    ok &= streq(s.run_id, "");
    check("send_replay_queued_false", ok);
}

static void run_404_not_found(void)
{
    obk_run_t r;
    int ok;

    begin();
    fake_http_push(404, "{\"error\":{\"code\":\"CONVERSATION_RUN_NOT_FOUND\"}}", false);
    ok = obk_get_run("c-1", "r-1", &r) == ESP_OK;
    ok &= !r.found;
    ok &= r.http == 404;
    ok &= streq(fake_http_method(), "GET");
    ok &= streq(fake_http_url(), ORG_URL "/c-1/runs/r-1");
    check("run_404_not_found", ok);
}

static void run_outcome_null_is_running(void)
{
    obk_run_t r;
    int ok;

    begin();
    fake_http_push(200, "{\"run\":{\"id\":\"r-1\",\"outcome\":null}}", false);
    ok = obk_get_run("c-1", "r-1", &r) == ESP_OK;
    ok &= r.found;
    ok &= streq(r.outcome, "");
    check("run_outcome_null_is_running", ok);
}

static void list_finds_reply_above_mine(void)
{
    obk_list_t l;
    int ok;

    begin();
    fake_http_push(200,
        "{\"messages\":["
        "{\"id\":\"b2\",\"role\":\"bot\",\"text\":\"B2\"},"
        "{\"id\":\"b1\",\"role\":\"bot\",\"text\":\"B1\"},"
        "{\"id\":\"m-1\",\"role\":\"person\",\"text\":\"hi\"},"
        "{\"id\":\"b0\",\"role\":\"bot\",\"text\":\"old\"}],"
        "\"nextCursor\":null}", false);
    ok = obk_list_after("c-1", "agent_bot", "m-1", &l) == ESP_OK;
    ok &= l.mine_seen;
    ok &= l.bot_after == 2;
    ok &= streq(l.reply, "B1");
    ok &= l.reply_len == 2;
    ok &= ends_with(fake_http_url(), "/messages?limit=3&botId=agent_bot");
    check("list_finds_reply_above_mine", ok);
}

static void list_mine_absent(void)
{
    obk_list_t l;
    int ok;

    begin();
    fake_http_push(200,
        "{\"messages\":["
        "{\"id\":\"b2\",\"role\":\"bot\",\"text\":\"B2\"},"
        "{\"id\":\"b1\",\"role\":\"bot\",\"text\":\"B1\"},"
        "{\"id\":\"b0\",\"role\":\"bot\",\"text\":\"old\"}],"
        "\"nextCursor\":null}", false);
    ok = obk_list_after("c-1", "agent_bot", "m-1", &l) == ESP_OK;
    ok &= !l.mine_seen;
    ok &= l.http == 200;
    check("list_mine_absent", ok);
}

static void obk_body_cap(void)
{
    obk_run_t r;
    int ok;

    begin();
    fake_http_push_filler(200, 100 * 1024, true);
    ok = obk_get_run("c-1", "r-1", &r) == ESP_ERR_INVALID_SIZE;
    ok &= fake_heap_count_of_size(32768) == 1;
    ok &= fake_heap_live() <= 32768;
    check("obk_body_cap", ok);
}

static void obk_timeout(void)
{
    obk_run_t r;
    int ok;

    begin();
    fake_http_push_stall();
    ok = obk_get_run("c-1", "r-1", &r) == ESP_ERR_TIMEOUT;
    ok &= fake_now_us() <= 10500000;
    ok &= fake_http_timeout_ms() == 10000;
    ok &= fake_http_bundle_attached();
    check("obk_timeout", ok);
}

static void obk_trickle_timeout(void)
{
    obk_run_t r;
    char body[400];
    int ok;

    begin();
    memset(body, ' ', sizeof(body) - 1);
    body[sizeof(body) - 1] = '\0';
    fake_http_push_trickle(200, body, 500);
    ok = obk_get_run("c-1", "r-1", &r) == ESP_ERR_TIMEOUT;
    ok &= fake_now_us() <= 10500000;
    ok &= fake_http_last_set_timeout_ms() <= 10000 && fake_http_last_set_timeout_ms() > 0;
    check("obk_trickle_timeout", ok);
}

static void no_origin_header(void)
{
    obk_send_t s;
    obk_run_t r;
    obk_list_t l;
    int ok = 1;

    begin();
    fake_http_push(202, "{\"id\":\"r-1\",\"queued\":true}", false);
    ok &= obk_send_message("c-1", "agent_bot", "m-1", "hi", &s) == ESP_OK;
    ok &= fake_http_header("Origin") == NULL;

    fake_http_push(200, "{\"run\":{\"id\":\"r-1\",\"outcome\":null}}", false);
    ok &= obk_get_run("c-1", "r-1", &r) == ESP_OK;
    ok &= fake_http_header("Origin") == NULL;

    fake_http_push(200, "{\"messages\":[],\"nextCursor\":null}", false);
    ok &= obk_list_after("c-1", "agent_bot", "m-1", &l) == ESP_OK;
    ok &= fake_http_header("Origin") == NULL;

    /* The server answers Connection: close, so none of the three may reuse. */
    ok &= fake_http_connects() == 3;
    check("no_origin_header", ok);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    send_sets_idempotency_key();
    send_202_parses_run_id();
    send_replay_queued_false();
    run_404_not_found();
    run_outcome_null_is_running();
    list_finds_reply_above_mine();
    list_mine_absent();
    obk_body_cap();
    obk_timeout();
    obk_trickle_timeout();
    no_origin_header();

    printf("%d/%d passed\n", total - failures, total);
    return (failures == 0 && total == 11) ? 0 : 1;
}
