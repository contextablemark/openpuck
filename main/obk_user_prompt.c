/*
 * The {{user}} sentence, apart from obk_user.c so host/prompt.sh can compile
 * it with a stubbed obk_user_get() and print exactly what the device sends.
 */
#include <stdio.h>

#include "obk_user.h"

void obk_user_describe(char *out, size_t cap)
{
    const char *who = obk_user_get();
    if (who[0] != '\0') {
        snprintf(out, cap,
                 "The person you're talking with is called %s; they told you so. "
                 "Use it now and then, the way a friend would, not in every reply.",
                 who);
    } else {
        snprintf(out, cap,
                 "You don't know the person's name yet. Don't ask for it; if they "
                 "tell you, remember it with set_user_name.");
    }
}
