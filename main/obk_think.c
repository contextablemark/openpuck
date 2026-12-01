/*
 * Deepgram tries agent.think's entries in order on every turn, moving on when a
 * provider errors or times out, and sends FAILED_TO_THINK only when all have
 * failed. On 2026-11-30 its managed open_ai provider answered every request
 * with OpenAI's billing_not_active, and with one provider each turn ended the
 * session.
 *
 * Measured against the live API the same day: a later entry inherits the
 * first entry's prompt, but NOT its functions -- with a provider-only entry the
 * fallback said "Done." to "turn the volume up" and called nothing. So the
 * fallback carries the functions too. In memory it is a cJSON reference to the
 * same array, not a copy; on the wire it is printed twice (about 7 kB).
 */
#include "obk_think.h"

bool obk_think_add_fallback(cJSON *agent, const char *type, const char *model)
{
    if (agent == NULL || type == NULL || model == NULL || type[0] == '\0' || model[0] == '\0') {
        return false;
    }
    cJSON *think = cJSON_GetObjectItemCaseSensitive(agent, "think");
    if (!cJSON_IsObject(think)) {
        return false;
    }

    cJSON *list = cJSON_CreateArray();
    cJSON *fallback = cJSON_CreateObject();
    cJSON *provider = (fallback != NULL) ? cJSON_AddObjectToObject(fallback, "provider") : NULL;
    bool ok = list != NULL && provider != NULL
        && cJSON_AddStringToObject(provider, "type", type) != NULL
        && cJSON_AddStringToObject(provider, "model", model) != NULL;
    cJSON *functions = cJSON_GetObjectItemCaseSensitive(think, "functions");
    if (ok && functions != NULL) {
        ok = cJSON_AddItemReferenceToObject(fallback, "functions", functions);
    }
    if (!ok) {
        cJSON_Delete(list);
        cJSON_Delete(fallback);
        return false;
    }

    /* Only now is agent.think touched, so every failure above leaves it whole. */
    cJSON_DetachItemViaPointer(agent, think);
    cJSON_AddItemToArray(list, think);
    cJSON_AddItemToArray(list, fallback);
    /* CS: the key is not copied, so this cannot fail and lose agent.think. */
    cJSON_AddItemToObjectCS(agent, "think", list);
    return true;
}
