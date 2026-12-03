/* main/obk_user.c against the real cJSON and an in-memory NVS. Run by
 * obk_user.sh, under ASan/UBSan. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "nvs.h"
#include "obk_user.h"

char host_log_last[512];
const char *esp_err_to_name(esp_err_t err) { (void)err; return "ERR"; }

/* ---- the NVS stub ---- */
static char s_saved[64];
static bool s_have;
static esp_err_t s_erase_err = ESP_OK;   /* what nvs_erase_key returns */
static esp_err_t s_set_err = ESP_OK;     /* what nvs_set_str returns */

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h) { (void)ns; (void)mode; *h = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    (void)h; (void)key;
    if (!s_have) return ESP_ERR_NVS_NOT_FOUND;
    snprintf(out, *len, "%s", s_saved);
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value)
{
    (void)h; (void)key;
    if (s_set_err != ESP_OK) return s_set_err;
    snprintf(s_saved, sizeof s_saved, "%s", value);
    s_have = true;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    (void)h; (void)key;
    if (s_erase_err != ESP_OK) return s_erase_err;
    if (!s_have) return ESP_ERR_NVS_NOT_FOUND;
    s_have = false;
    return ESP_OK;
}

/* ---- allocation failure ---- */
static int s_allocs, s_fail_at = -1;
static void *failing_malloc(size_t n)
{
    if (s_fail_at >= 0 && s_allocs++ >= s_fail_at) return NULL;
    return malloc(n);
}

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool call(const char *name, const char *args, char *out, size_t cap)
{
    cJSON *fn = cJSON_CreateObject();
    cJSON_AddStringToObject(fn, "name", name);
    cJSON_AddStringToObject(fn, "arguments", args);
    const bool r = obk_user_tool(name, fn, out, cap);
    cJSON_Delete(fn);
    return r;
}

/* Each entry has a name, a description and an object "parameters" with an
 * object "properties". */
static bool well_formed(const cJSON *f)
{
    const cJSON *p = cJSON_GetObjectItem(f, "parameters");
    return cJSON_IsString(cJSON_GetObjectItem(f, "name")) && cJSON_IsString(cJSON_GetObjectItem(f, "description")) &&
           cJSON_IsObject(p) && cJSON_IsObject(cJSON_GetObjectItem(p, "properties"));
}

int main(void)
{
    char out[128];

    /* Set, then the prompt sentence carries it. */
    CHECK(call("set_user_name", "{\"name\":\" Alex \"}", out, sizeof out));
    CHECK(strcmp(obk_user_get(), "Alex") == 0 && s_have && strcmp(s_saved, "Alex") == 0);
    char desc[256];
    obk_user_describe(desc, sizeof desc);
    CHECK(strstr(desc, "called Alex") != NULL);

    /* Not ours: false, out untouched. */
    strcpy(out, "x");
    CHECK(!call("set_name", "{\"name\":\"Nova\"}", out, sizeof out) && strcmp(out, "x") == 0);

    /* A refused name is not copied raw into the log: a newline in it would
     * forge a log line of its own. */
    CHECK(call("set_user_name", "{\"name\":\"Bo\\nEVT soak done\"}", out, sizeof out));
    CHECK(strcmp(obk_user_get(), "Alex") == 0);
    CHECK(strchr(host_log_last, '\n') == NULL && strstr(host_log_last, "EVT") == NULL);

    /* Forget when the flash erase fails: the reply must not say it worked,
     * because the name comes back at the next boot. */
    s_erase_err = ESP_FAIL;
    CHECK(call("forget_user_name", "{}", out, sizeof out));
    CHECK(strstr(out, "forgotten") == NULL);
    CHECK(obk_user_get()[0] == '\0');   /* still gone for this session */
    s_erase_err = ESP_OK;

    /* Set when the flash write fails: used for this session, but the reply
     * must not promise it is kept (the prompt says names survive unplugging). */
    s_set_err = ESP_FAIL;
    CHECK(call("set_user_name", "{\"name\":\"Sam\"}", out, sizeof out));
    CHECK(strcmp(obk_user_get(), "Sam") == 0);
    CHECK(strstr(out, "restart") != NULL);
    s_set_err = ESP_OK;
    CHECK(call("set_user_name", "{\"name\":\"Alex\"}", out, sizeof out));
    CHECK(strstr(out, "restart") == NULL && s_have && strcmp(s_saved, "Alex") == 0);

    /* Forget for real. */
    CHECK(call("forget_user_name", "{}", out, sizeof out));
    CHECK(strstr(out, "forgotten") != NULL && obk_user_get()[0] == '\0' && !s_have);
    obk_user_describe(desc, sizeof desc);
    CHECK(strstr(desc, "don't know") != NULL);

    /* The functions: both whole, or the array as it was, at every allocation
     * failure in turn. */
    bool swept = false;
    for (int at = 0; at < 200; at++) {
        cJSON *arr = cJSON_CreateArray();
        cJSON_Hooks hooks = { failing_malloc, free };
        cJSON_InitHooks(&hooks);
        s_allocs = 0;
        s_fail_at = at;
        obk_user_add_functions(arr);
        const bool reached = s_allocs > at;
        s_fail_at = -1;
        cJSON_InitHooks(NULL);
        const int n = cJSON_GetArraySize(arr);
        CHECK(n == 0 || n == 2);
        if (n == 2) {
            CHECK(well_formed(cJSON_GetArrayItem(arr, 0)) && well_formed(cJSON_GetArrayItem(arr, 1)));
        }
        cJSON_Delete(arr);
        if (!reached) {
            CHECK(n == 2);
            swept = true;
            break;
        }
    }
    CHECK(swept);   /* reached an attempt with no failure: every allocation was covered */

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
