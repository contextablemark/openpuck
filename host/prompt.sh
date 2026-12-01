#!/bin/sh
# Print the assembled system prompt, no device involved.
#
#   ./prompt.sh                 the prompt as this build's sdkconfig would send it
#   ./prompt.sh --resumed       what a session reopened by a voice change sends
#   ./prompt.sh --spanish       ... with a Spanish voice, for the {{language}} line
#   ./prompt.sh --openbot       the OpenBot persona build (CONFIG_OPENBOT_PERSONA=1)  # openbot-puck hook
#   ./prompt.sh --user          with CONFIG_OPENBOT_USER_NAME=1, name unknown; --user-known, name given  # openbot-puck hook
#
# Everything here compiles main/agent_prompt.c itself, so what it prints is what
# the device assembles.
set -e
cd "$(dirname "$0")"

ARGS=""
CFLAGS_EXTRA=""  # openbot-puck hook
EXTRA_SRCS=""  # openbot-puck hook
for arg in "$@"; do
    case "$arg" in
        --resumed|--spanish)  ARGS="$ARGS $arg" ;;
        --openbot)  CFLAGS_EXTRA="$CFLAGS_EXTRA -DCONFIG_OPENBOT_PERSONA=1" ;;  # openbot-puck hook
        --user|--user-known)  # openbot-puck hook: CONFIG_OPENBOT_USER_NAME=1; --user-known as if they gave a name
            CFLAGS_EXTRA="$CFLAGS_EXTRA -DCONFIG_OPENBOT_USER_NAME=1"; EXTRA_SRCS="../main/obk_user_prompt.c"  # openbot-puck hook
            [ "$arg" = --user-known ] && ARGS="$ARGS $arg" ;;  # openbot-puck hook
        *) echo "unknown option: $arg" >&2; exit 2 ;;
    esac
done

mkdir -p build
python3 prompt_blobs.py ../main/prompt > build/prompt_blobs.S

# Compiled from a copy, because a quoted include resolves against the including
# FILE's directory before any -I: left in main/, agent_prompt.c would pull in the
# real faces.h and with it cJSON. Copied fresh every run, so it cannot drift.
cp ../main/agent_prompt.c build/agent_prompt.c
# openbot-puck hook: $CFLAGS_EXTRA carries -DCONFIG_OPENBOT_PERSONA=1 for --openbot
cc -O2 -std=gnu11 -Wall -Wextra $CFLAGS_EXTRA -Iprompt_stubs -I../main \
   -o build/prompt_dump prompt_dump.c build/agent_prompt.c build/prompt_blobs.S $EXTRA_SRCS  # openbot-puck hook: $EXTRA_SRCS
exec ./build/prompt_dump $ARGS
