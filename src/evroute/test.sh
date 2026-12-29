#!/bin/sh
# Host unit tests for evroute_core and the hook (no car, no QNX toolchain needed).
set -e
cd "$(dirname "$0")"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/test_evroute.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
FLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"
cc -std=c99 $FLAGS -o "$tmp/core" test_evroute_core.c evroute_core.c
"$tmp/core"
cc -std=gnu99 $FLAGS -o "$tmp/hook" test_evroute_hook.c evroute_core.c
cd "$tmp" && ./hook
