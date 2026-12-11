# Resident media ABI regression

`CC=clang bash test/media/run.sh` runs the real media implementation and compiles
production excerpts from `bgsched.c` and `abi.c`. Table construction uses distinct
sentinels for every full ABI slot, checking UDP120..122, audio127..140,
media141..145 and group149 while video/migration/player remain denied.

The same harness runs production resident registration, exact current-owner tick
stack validation and media wrappers against real `media.c`: delayed queue send,
LRU churn, command/metadata/art copy, foreign/null/overflow/end-boundary pointers,
parked/dead/init/wrong-owner calls, cleanup and capacity refusal. Original
program-only range validation remains in place for unrelated ABIs.

Linux sanitizer variant:

```
RESIDENT_TEST_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie -g" python3 test/media/test_resident_abi.py
```

The separate media test covers all-inboxes-pinned refusal, pending-message
retention and stale command removal when the exact resident exits. New inbox
exhaustion returns PIN_E_NOMEM rather than pretending registration succeeded.

DLNA's existing stack-local command, payload and media-info values now fall in
the explicitly owned tick stack, so no app buffer workaround is needed. The
app's initial main-stack inbox poll remains in its ordinary program allocation.
Hardware track GET, decoding and audible output still require the integrated
kernel retest; these host tests make no playback-quality claim.
