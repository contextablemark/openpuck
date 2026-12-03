/* main/obk_think.c against the real cJSON. Run by obk_think.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_think.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Fails the allocation numbered s_fail_at (counting from 0), and every one
 * after it, while armed. */
static int s_allocs, s_fail_at = -1;
static void *failing_malloc(size_t n)
{
    if (s_fail_at >= 0 && s_allocs++ >= s_fail_at) {
        return NULL;
    }
    return malloc(n);
}

static cJSON *settings(bool with_functions)
{
    const char *j = with_functions
        ? "{\"agent\":{\"listen\":{},\"think\":{\"provider\":{\"type\":\"open_ai\",\"model\":\"gpt-4.1-mini\"},"
          "\"prompt\":\"P\",\"functions\":[{\"name\":\"adjust_volume\"},{\"name\":\"get_battery\"}]},\"speak\":{}}}"
        : "{\"agent\":{\"think\":{\"provider\":{\"type\":\"open_ai\",\"model\":\"m\"},\"prompt\":\"P\"}}}";
    return cJSON_Parse(j);
}

int main(void)
{
    /* The fallback: a list, the original entry first and untouched, then the provider with the same functions. */
    cJSON *root = settings(true);
    cJSON *agent = cJSON_GetObjectItem(root, "agent");
    char *before = cJSON_PrintUnformatted(cJSON_GetObjectItem(agent, "think"));
    CHECK(obk_think_add_fallback(agent, "anthropic", "claude-haiku-4-5"));
    cJSON *think = cJSON_GetObjectItem(agent, "think");
    CHECK(cJSON_IsArray(think) && cJSON_GetArraySize(think) == 2);
    char *first = cJSON_PrintUnformatted(cJSON_GetArrayItem(think, 0));
    CHECK(strcmp(before, first) == 0);
    cJSON *fb = cJSON_GetArrayItem(think, 1);
    cJSON *p = cJSON_GetObjectItem(fb, "provider");
    CHECK(strcmp(cJSON_GetObjectItem(p, "type")->valuestring, "anthropic") == 0);
    CHECK(strcmp(cJSON_GetObjectItem(p, "model")->valuestring, "claude-haiku-4-5") == 0);
    CHECK(cJSON_GetObjectItem(fb, "prompt") == NULL);   /* inherited from the first entry */
    char *f0 = cJSON_PrintUnformatted(cJSON_GetObjectItem(cJSON_GetArrayItem(think, 0), "functions"));
    char *f1 = cJSON_PrintUnformatted(cJSON_GetObjectItem(fb, "functions"));
    CHECK(f0 && f1 && strcmp(f0, f1) == 0);
    char *wire = cJSON_PrintUnformatted(root);
    CHECK(wire != NULL && strstr(wire, "\"think\":[{") != NULL);
    printf("wire: %s\n", wire);
    free(before); free(first); free(f0); free(f1); free(wire);
    cJSON_Delete(root);   /* the reference must not be freed twice (ASan) */

    /* No functions: the fallback is just the provider. */
    root = settings(false);
    agent = cJSON_GetObjectItem(root, "agent");
    CHECK(obk_think_add_fallback(agent, "anthropic", "claude-haiku-4-5"));
    think = cJSON_GetObjectItem(agent, "think");
    CHECK(cJSON_GetArraySize(think) == 2 && cJSON_GetObjectItem(cJSON_GetArrayItem(think, 1), "functions") == NULL);
    cJSON_Delete(root);

    /* Refusals leave agent.think exactly as it was. */
    root = settings(true);
    agent = cJSON_GetObjectItem(root, "agent");
    before = cJSON_PrintUnformatted(root);
    CHECK(!obk_think_add_fallback(agent, "", "claude-haiku-4-5"));
    CHECK(!obk_think_add_fallback(agent, "anthropic", ""));
    CHECK(!obk_think_add_fallback(agent, NULL, "x"));
    CHECK(!obk_think_add_fallback(NULL, "anthropic", "x"));
    char *after = cJSON_PrintUnformatted(root);
    CHECK(strcmp(before, after) == 0);
    /* Already a list (or missing): not touched. */
    CHECK(obk_think_add_fallback(agent, "anthropic", "claude-haiku-4-5"));
    char *once = cJSON_PrintUnformatted(root);
    CHECK(!obk_think_add_fallback(agent, "google", "gemini-2.5-flash"));
    char *twice = cJSON_PrintUnformatted(root);
    CHECK(strcmp(once, twice) == 0);
    free(before); free(after); free(once); free(twice);
    cJSON_Delete(root);
    cJSON *bare = cJSON_Parse("{\"listen\":{}}");
    CHECK(!obk_think_add_fallback(bare, "anthropic", "x"));
    cJSON_Delete(bare);

    /* The list as it comes out with no failure, to compare against. */
    char *full;
    {
        cJSON *r = settings(true);
        cJSON *ag = cJSON_GetObjectItem(r, "agent");
        obk_think_add_fallback(ag, "anthropic", "claude-haiku-4-5");
        full = cJSON_PrintUnformatted(cJSON_GetObjectItem(ag, "think"));
        cJSON_Delete(r);
    }
    /* Out of memory at every allocation the call makes, in turn: it either
     * succeeds whole or leaves agent.think exactly as it was. */
    bool swept = false;
    for (int at = 0; at < 64; at++) {
        cJSON *r = settings(true);
        cJSON *ag = cJSON_GetObjectItem(r, "agent");
        char *was = cJSON_PrintUnformatted(cJSON_GetObjectItem(ag, "think"));
        cJSON_Hooks hooks = { failing_malloc, free };
        cJSON_InitHooks(&hooks);
        s_allocs = 0;
        s_fail_at = at;
        const bool ok = obk_think_add_fallback(ag, "anthropic", "claude-haiku-4-5");
        const bool reached = s_allocs > at;
        s_fail_at = -1;
        cJSON_InitHooks(NULL);
        cJSON *t = cJSON_GetObjectItem(ag, "think");
        if (ok) {
            char *now = cJSON_PrintUnformatted(t);
            CHECK(now != NULL && strcmp(now, full) == 0);   /* whole, the same as with no failure */
            free(now);
        } else {
            char *now = cJSON_PrintUnformatted(t);
            CHECK(now != NULL && strcmp(was, now) == 0);
            free(now);
        }
        free(was);
        cJSON_Delete(r);
        if (!reached) {
            CHECK(ok);
            swept = true;
            break;   /* the call made fewer allocations than this: all covered */
        }
    }
    CHECK(swept);
    free(full);

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
