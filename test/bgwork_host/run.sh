#!/bin/sh
# Background programs on the worker cores: host tests (docs/app-threads.md).
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
python3 test/bgwork_host/test_owner_net.py
${CC:-cc} -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread -Isrc/kernel \
    test/bgwork_host/test_media_lock.c src/kernel/media.c src/kernel/os_settings.c src/lib/json.c -o "$work/media_lock"
"$work/media_lock"
python3 test/bgwork_host/test_preempt.py
python3 test/bgwork_host/test_bgloop.py
${CC:-cc} -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread -DFGRELAY_HOST -Isrc/kernel \
    test/bgwork_host/test_fgrelay.c src/kernel/fgrelay.c -o "$work/fgrelay"
"$work/fgrelay"
