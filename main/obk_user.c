#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "nvs.h"

#include "obk_user.h"

static const char *TAG = "obk_user";

/* The namespace voices.c and agent_name.c already use. */
#define NVS_NAMESPACE "dgagent"
#define NVS_KEY_USER  "user_name"

static char s_user[OBK_USER_MAX];
static bool s_loaded;

/*
 * agent_name.c's sanitise(), which is static there: trim, then refuse empty,
 * too long, or any control character (a newline would let a spoken "name"
 * forge a heading in the prompt).
 */
static bool sanitise(const char *in, char *out, size_t out_len)
{
    if (in == NULL) {
        return false;
    }
    while (*in != '\0' && isspace((unsigned char)*in)) {
        in++;
    }
    size_t len = strlen(in);
    while (len > 0 && isspace((unsigned char)in[len - 1])) {
        len--;
    }
    if (len == 0 || len >= out_len) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (iscntrl((unsigned char)in[i])) {
            return false;
        }
    }
    memcpy(out, in, len);
    out[len] = '\0';
    return true;
}

static void load(void)
{
    s_loaded = true;
    s_user[0] = '\0';

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return;
    }
    char saved[OBK_USER_MAX];
    size_t len = sizeof(saved);
    err = nvs_get_str(h, NVS_KEY_USER, saved, &len);
    nvs_close(h);
    if (err == ESP_OK && sanitise(saved, s_user, sizeof(s_user))) {
        ESP_LOGI(TAG, "user name: %s (saved)", s_user);
    } else if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "reading user name failed: %s", esp_err_to_name(err));
    }
}

const char *obk_user_get(void)
{
    if (!s_loaded) {
        load();
    }
    return s_user;
}

/* Saves `name`, or erases the key when it is NULL. The session keeps the
 * change either way; only the next boot sees the difference. */
static esp_err_t persist(const char *name)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = (name != NULL) ? nvs_set_str(h, NVS_KEY_USER, name)
                             : nvs_erase_key(h, NVS_KEY_USER);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;   /* nothing saved is the same as erased */
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not persist user name: %s", esp_err_to_name(err));
    }
    return err;
}

void obk_user_add_functions(cJSON *functions)
{
    /*
     * The description carries the rules, as set_name's does: the model is
     * passing on something it heard, and set_name is right next to this one,
     * so each says which name it is for.
     *
     * Both are built whole before either is added, so out of memory leaves
     * the array as it was rather than sending a half-built function.
     */
    cJSON *set = cJSON_CreateObject();
    cJSON *forget = cJSON_CreateObject();
    bool ok = set != NULL && forget != NULL;

    cJSON *params = ok ? cJSON_AddObjectToObject(set, "parameters") : NULL;
    cJSON *props = (params != NULL) ? cJSON_AddObjectToObject(params, "properties") : NULL;
    cJSON *prop = (props != NULL) ? cJSON_AddObjectToObject(props, "name") : NULL;
    cJSON *required = (params != NULL) ? cJSON_AddArrayToObject(params, "required") : NULL;
    /* Adding to an array cannot fail once both exist, so req_name is never left loose. */
    cJSON *req_name = (required != NULL) ? cJSON_CreateString("name") : NULL;
    ok = ok && req_name != NULL && cJSON_AddItemToArray(required, req_name)
        && cJSON_AddStringToObject(set, "name", "set_user_name") != NULL
        && cJSON_AddStringToObject(set, "description",
               "Remember the PERSON's own name, the one they want you to call them. Use "
               "when they tell you their name or ask you to call them something. Pass "
               "ONLY the name itself, spelled as a name and capitalised, not the sentence "
               "you heard it in. If you did not catch it clearly, ask them to say it "
               "again instead of guessing. Do not call this when they are naming YOU; "
               "that is set_name.") != NULL
        && cJSON_AddStringToObject(params, "type", "object") != NULL
        && cJSON_AddStringToObject(prop, "type", "string") != NULL;

    cJSON *fparams = ok ? cJSON_AddObjectToObject(forget, "parameters") : NULL;
    ok = ok && fparams != NULL
        && cJSON_AddStringToObject(forget, "name", "forget_user_name") != NULL
        && cJSON_AddStringToObject(forget, "description",
               "Forget the person's own name. Use only when they ask you to forget it "
               "or stop calling them by it.") != NULL
        && cJSON_AddStringToObject(fparams, "type", "object") != NULL
        && cJSON_AddObjectToObject(fparams, "properties") != NULL;

    if (!ok) {
        cJSON_Delete(set);
        cJSON_Delete(forget);
        return;
    }
    cJSON_AddItemToArray(functions, set);
    cJSON_AddItemToArray(functions, forget);
}

bool obk_user_tool(const char *name, const cJSON *fn, char *out, size_t cap)
{
    if (strcmp(name, "forget_user_name") == 0) {
        (void)obk_user_get();   /* so a later lazy load cannot bring it back */
        s_user[0] = '\0';
        if (persist(NULL) != ESP_OK) {
            /* The flash still has it, so it comes back at the next boot. */
            snprintf(out, cap, "You'll stop using their name now, but the device could not "
                               "erase it, so tell them it may come back after a restart.");
            return true;
        }
        ESP_LOGI(TAG, "EVT username -> (forgotten)");
        snprintf(out, cap, "Their name is forgotten. Don't use it from here on.");
        return true;
    }
    if (strcmp(name, "set_user_name") != 0) {
        return false;
    }

    const char *wanted = NULL;
    cJSON *args = NULL;
    const cJSON *args_str = cJSON_GetObjectItemCaseSensitive(fn, "arguments");
    if (cJSON_IsString(args_str)) {
        args = cJSON_Parse(args_str->valuestring);
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(args, "name");
        if (cJSON_IsString(n)) {
            wanted = n->valuestring;
        }
    }

    char clean[OBK_USER_MAX];
    if (!sanitise(wanted, clean, sizeof(clean))) {
        /* Not the text itself: it came from speech, and a newline in it would
         * forge a log line of its own. */
        ESP_LOGW(TAG, "refused user name (%u bytes)", (unsigned)((wanted != NULL) ? strlen(wanted) : 0));
        snprintf(out, cap, "That name will not work on this device. Ask them to say "
                           "just their name on its own.");
    } else {
        (void)obk_user_get();
        strlcpy(s_user, clean, sizeof(s_user));
        if (persist(s_user) != ESP_OK) {
            /* In use now, but not on the flash: the prompt says names survive
             * unplugging, so say this one may not. */
            snprintf(out, cap, "Call them %s, but the device could not save it, so "
                               "tell them it may be gone after a restart.", s_user);
        } else {
            ESP_LOGI(TAG, "EVT username -> \"%s\"", s_user);
            snprintf(out, cap, "You'll call them %s from now on. Say it back once.", s_user);
        }
    }
    cJSON_Delete(args);
    return true;
}
