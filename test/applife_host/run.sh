#!/usr/bin/env bash
# run.sh - host test of the app lifecycle request rules (src/kernel/applife.c):
# which sys_request_quit / sys_request_suspend calls the console accepts.
# Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Isrc/kernel -o "$T/test_applife" test/applife_host/test_applife.c src/kernel/applife.c
"$T/test_applife"
