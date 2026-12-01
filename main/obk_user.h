/*
 * The person's own name, remembered on the device (CONFIG_OPENBOT_USER_NAME).
 *
 * The voice agent cannot reach OpenBot for who it is talking to, so the puck
 * keeps the one fact it needs to be friendly: what to call them. Same shape and
 * the same rules as agent_name.h, which does this for the agent's own name,
 * except that there is no factory default. Until the person says, it is unknown.
 *
 * It reaches the model three ways: {{user}} in prompt/obk-user.md (a sentence
 * from obk_user_describe), and the set_user_name / forget_user_name functions
 * that obk_user_add_functions adds to Settings.
 *
 * Only the WebSocket task calls into this, both to build Settings and to answer
 * the functions, so there is no lock.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

struct cJSON;

/* Longest name accepted, NUL included. Short for the reason AGENT_NAME_MAX is:
 * it comes from speech and is interpolated into the system prompt. */
#define OBK_USER_MAX 32

/* The saved name, or "" when the person has not given one. Never NULL. Reads
 * NVS on the first call. */
const char *obk_user_get(void);

/* The {{user}} sentence: the name and how to use it, or that it is not known
 * yet. The expand_fn shape agent_prompt.c's table takes. */
void obk_user_describe(char *out, size_t cap);

/* Appends set_user_name and forget_user_name to a Settings functions array.
 * On a failed allocation the array is left as it was. */
void obk_user_add_functions(struct cJSON *functions);

/*
 * Answers set_user_name or forget_user_name. `fn` is the FunctionCallRequest
 * entry, arguments still a JSON string. The reply for the model goes in `out`.
 * False, with `out` untouched, if `name` is neither.
 */
bool obk_user_tool(const char *name, const struct cJSON *fn, char *out, size_t cap);
