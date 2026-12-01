/* main/obk_think.c against the real cJSON. Run by obk_think.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obk_think.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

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

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
