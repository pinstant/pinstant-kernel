# Native application threading

PTH1 minor 3 adds explicit main_call dispatch at offset 112, preserving all
earlier extension prefixes and ordinary ABI v1. Worker requests are serialized
on the foreground main context at cooperative pumps/waits/joins. They preserve
real 64-bit callback results and retire on cancellation. Callbacks use main
TLS/errno, must keep arguments alive, and must not exit/suspend or wait on
dependent workers. Nested dispatch returns BUSY. This supports native GPU
transport without allowing workers to race the OS foreground globals directly.
Host sanitizer contracts cover 3,200 concurrent calls, callback identity,
reentrancy, pause/cancel and restart. Hardware evidence is recorded separately.

Threading is available automatically in SMP stage-2 builds (USE_SMP>=2). A
separate USE_APP_THREADS=1 feature flag is no longer required. A game creates
threads only when it needs them; existing games do not start workers implicitly.
USE_APP_THREADS=0 remains an explicit diagnostic backout. The separate boot probe
is still test-only and must never be enabled in a normal release.

Visible foreground games, shells and screensavers/modal apps may initialize
PTH1; hidden programs, miniapps and background ticks are rejected. There is
currently one active worker owner at a time, so nesting Vulkan clients while
the shell itself owns a worker session remains unsupported. See gpu-vulkan.md.

The provider supports up to 16 cooperative worker contexts sharing the two spare
application cores, alongside the foreground context. Each context has its own
caller-owned aligned heap stack, generation handle, explicit TLS pointer and
floating-point control/status state. It yields to its core's scheduler at thread
checkpoints. A blocked word wait is skipped until a wake, deadline or lifecycle
notification makes it runnable. Empty schedulers use WFE with the EL2 event
stream, so timeout checks resume within roughly 152 us at 54 MHz.

The scheduler jobs start lazily when a game first creates a context. They remain
OS-owned and idle after the last context exits, retaining no live app memory.
Completion is published only after leaving the app stack. Join timeouts do not
reclaim stacks. The foreground game context currently creates and joins workers;
worker-side spawn/join and instruction-level preemption remain future work.

PTH1 is discovered separately through boot.get_abi, without growing the ordinary
v1 table or filling unrelated unimplemented ABI slots. Minor 1 appends a raw
monotonic clock at offset 96, preserving the entire minor-0 prefix. Capabilities
report multiplexing, explicit TLS and cooperative scheduling, rather than the
old one-worker-per-core model. Old kernels return NULL for unavailable tables.

Minor 2 appends context_index at offset 104 for SDK/runtime-local caches. It
returns a dense logical context slot, paired with current()'s generation handle
to distinguish slot reuse. Reading the main context index does not start a thread
session. The SDK's separate pinthread library uses this to provide allocation and
errno support without taking the app's explicit TLS pointer. All earlier table
prefixes remain unchanged.

The wait registration lock masks local IRQs. Compare/register, wake and native
sleep publication share the lock to avoid lost wakes. Pause generations prevent
stale acknowledgments during rapid pause/resume. Pause/resume/cancel notifications
wake blocked contexts so they can participate in lifecycle synchronization.
Teardown waits for every worker to leave its stack before image/heap reclamation.
Snapshot suspend remains refused for a thread session, including after joins.
A missed cooperative checkpoint or worker fault still causes emergency reset;
this limitation is exposed in the contract and is not a claim of fault isolation.

Workers may use PTH1, atomics, owned memory and the SDK pin_thread_sync.h mutex
and condition helpers. Allocation and errno are additionally supported after
pin_thread_libc_init on the main context before worker creation. The sync helpers use no libc or ordinary ABI services and
always reacquire a condition wait's mutex, including on timeout. Their condition
sequence saturates rather than wrapping into a missed notification. Ordinary
libpin calls, stdio/shared file handles, GPU queues and other ABI services are
not yet worker-safe. Compiler-generated ELF TLS remains unsupported. Kernel
TPIDR registers are not repurposed.

Build and test:

```
USE_SMP=2 QUAKE=0 OUT=build-threads ./build.sh
CFLAGS="-O1 -g -fsanitize=address,undefined" bash test/appthreads_host/run.sh
```

If needed, set OBJCOPY_TOOL=aarch64-linux-gnu-objcopy. The normal build's SMP
policy is unchanged: SMP=0 kernels cannot provide multicore workers. This branch
enables threading automatically when that core-management prerequisite is met.

The optional APP_THREADS_PROBE_BOOT=1 candidate runs the installed private
org.pinstant.native-thread-probe once after card readiness. It is a recovery-screen
test build, not a normal firmware release. The companion kni-pinstant v3 probe
runs eight contexts across two worker cores and checks stack/TLS placement,
FPCR/FPSR, mutexes, condition waits, atomic work, joins and live-waiter teardown.

Historical hardware result: the original two-context bootstrap passed on the Pi,
including 20,000 atomic increments, joins and teardown. The normal current and
fallback kernels were restored and byte-for-byte verified. That earlier result
does not validate the new multiplexing scheduler; its result is recorded
separately in kni-pinstant reports/native-thread-scheduler.json.

The multiplexing run subsequently passed on the Pi: eight contexts across the
two worker cores, separate stacks/TLS, FPCR/FPSR preservation, real deadline
wakes, 80,000 atomic increments, 80,000 mutex-protected increments, condition
wait/broadcast, joins and live-waiter teardown. No threading-enable flag was
passed to this candidate. Its normal current/fallback kernels were restored and
byte-for-byte verified after the test.

Post-proof integration guards additionally mask IRQs between RUNNING publication
and runnable-context publication, require a visible running foreground game, and
latch terminal watchdog resets against concurrent normal feeds. The extracted
production bodies pass host sanitizer tests, including 20,000 concurrent core
claims and reset/feed race injection. The report distinguishes their build from
the exact source revision used by the successful hardware run.

The common lifecycle host fixture now covers all 16 contexts, slot exhaustion,
TLS, joins/timeouts/stale handles, stack overlap/lifetime, explicit exit,
cancellation, 10,000 wait/wake handshakes and 1,000 pause/resume cycles. ASan/UBSan
and watcher/lifecycle/SMP regressions pass. Host pthread tests do not validate
native ARM context switching. Local WSL ThreadSanitizer cannot start (unexpected
memory mapping); no TSan pass is claimed.

The PTH1 minor-2 follow-up passed on the Pi with the real SDK allocator and
generation-local errno provider: eight worker contexts over two cores, 16,000
atomic/protected increments, aligned allocation, context reuse with errno zero,
empty heap after joins, FPCR/FPSR/deadlines and teardown with a live waiter.
This run also covers the publication/foreground/reset guards above. Exact source
and binary identities are in kni-pinstant reports/native-thread-libc.json. The
normal firmware was restored and verified after the test; the diagnostic is not
a firmware release or evidence of a complete CLR/Mesa thread backend.
