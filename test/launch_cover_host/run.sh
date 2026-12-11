#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -Isrc/kernel -Dfree=tracked_free -c src/kernel/launch_cover.c -o "$work/cover.o"
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -Isrc/kernel test/launch_cover_host/test_cover.c "$work/cover.o" -o "$work/test"
"$work/test"
