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

## Worker sets: every program at once

Every program may have workers at the same time: the game, the dashboard, a
screensaver or modal app, a microapp in front. Each program that makes a
thread call from its main context gets its own worker set (`struct owner` in
appthreads.c, up to `APPTHREADS_OWNERS` = 6 at once). A set holds that
program's pause/cancel state, main TLS, core request, main-call dispatch and
loading job. Background microapps (bgsched.c, timer-preempted ticks) are still
refused (PIN_E_ACCES).

- **Who may call.** The main context of the program in front, or of a game
  running under the dashboard (liverun.c) during its slices. Workers act for
  the program that created them. A program can only join, wake or wait on its
  own workers and words; `wake_word` never reaches another program's waiters.
- **Pool and cap.** The 16 contexts (`PIN_THREAD_MAX_WORKERS`) are a console
  pool. One program may hold at most `APPTHREADS_PER_PROGRAM` = 12, which is
  what `query` reports in `max_workers`. A 13th create, or a create when the
  pool is empty, returns PIN_E_BUSY. Context indices stay 1..16, so per-context
  arrays sized by `PIN_THREAD_MAX_WORKERS` remain valid.
- **Pause, park and exit are per program.** `appthreads_pause(p)` parks only
  p's workers, and the 2 s acknowledgment deadline is p's alone. Examples:
  - the overlay over a game parks the game's workers;
  - the dashboard parked behind a game parks the dashboard's workers;
  - the watcher pauses only the program it watches.
  `appthreads_stop(p)` (teardown, exit, unpark) cancels and retires p's
  workers, then frees the set. Other programs' workers carry on throughout.
- **Live-run.** A game kept running under the dashboard keeps its workers
  running. Home on a game with workers now goes to the dashboard when
  `liverun_can`. Otherwise the mini-dash opens, as before.
- **Suspend: quiesce, then freeze.** Worker contexts are never frozen.
  - **Without opt-in:** a program with a live set can't be suspended.
    `appthreads_suspendable` is false, and every suspend gate (mini-dash,
    Home, `pin_request_suspend`, safe stop, invites, `suspend_room`) refuses
    or drops the request.
  - **With opt-in:** the program opts in with a `create` whose flags are
    `PIN_THREAD_DESC_QUIESCE | 1` (SDK `pin_threads_quiesce`, capability
    `PIN_THREAD_QUIESCE`). Then SUSPENDING goes out as usual with one more
    second of grace.
  - **At the freeze** (`prog_pause_point`), the loader waits until
    `appthreads_quiesced(p)`: no worker running or unjoined, no main call,
    no loading job. Then `appthreads_stop(p)` drops the idle set and the
    program freezes (RAM, card snapshot or live-run settle), as any program
    does.
  - **On resume:** the program gets RESUMED and builds a new set.
  - **Workers still alive at the deadline:** the loader logs "did not stop
    its workers for SUSPENDING in time", calls the suspend off, and pushes
    RESUMED so the program restarts what it stopped.
- **Scheduler (appthreads_platform.c).** There is one run queue for cores 2
  and 3. A ready worker is claimed with a CAS by whichever core's scheduler
  takes it, so it can move between cores at its yields.
  - **Order.** The front program's workers go first, then a live-run game's,
    then the rest. A worker that has waited 20 ms runs next whatever its
    class, so others slow down but never stop.
  - **Core 2** is every program's worker core.
  - **Core 3** runs workers only for a program that asked for the shared core
    (`pin_threads_shared_core`), only while core 2 is busy, and never while
    the foreground thread (the dashboard) is on core 3. The dashboard's frame
    loop therefore never waits for a worker. A game in front on core 1 lends
    core 3. A worker already on core 3 when the dashboard hops back delays
    the hop by at most its own run to the next yield.
  - **State switch.** Switching between programs needs no address-space
    change: there is one EL2 address space. The context's registers,
    FPCR/FPSR and explicit TLS pointer are per context already.
- **No preemption; a watchdog instead.** Scheduling stays cooperative, so
  workers switch at yields, waits, joins and request submits. A `workers`
  step on core 0's chore loop logs any worker that has run more than 1 s
  without yielding (`appthreads_longest_run_us()` keeps the record).
  Cores 2 and 3 do have a slice timer (CNTHP, 20 ms), but it stops only
  background programs' loops, never a worker (`APPTHREADS_PREEMPT_WORKERS`
  0 in appthreads_platform.c; 1 would stop workers the same way, only in
  their own code). A worker that never yields therefore also delays the
  background loops on core 2, music players included; the watchdog line
  names it.
- **Worker requests (WRQ1)** sit on top: docs/worker-requests.md.

## Background programs on core 2

Background microapps (bgsched.c) no longer run in slices on the foreground
core. Each resident instance's main is a context of the same scheduler on
core 2 (contexts 17..24, `APPTHREADS_BG`). It starts at the program's entry
and stays in `bg_loop` once it calls `micro_background(tick)`.

- **Ticks.** A tick runs every 10 frames. It runs again a frame later if it
  returned "more", and never while the program is parked. Base budget
  overruns (CPU time over 2 ms) still park it after five in a row. Under an
  overlay, a screensaver or a guest, only music players and players waiting
  on a media command tick, as before.
- **Order.** The front program's workers go first, then a live-run game's,
  then background loops, with the same 20 ms ageing.
  - **Deadline boost:** a background program with a stream playing runs in
    the front's class.
  - **Underruns:** if one of its streams underruns (`ax_owner_underruns`),
    its period halves, down to 2 frames. It returns to 10 frames when it
    stops playing.
- **Kernel calls.** Calls from the loop are owner-explicit (`P()`):
  - network, mixer, media session and Social state run where they are
    called, under their own locks;
  - foreground-only calls are relayed to the foreground thread (fgrelay.c);
  - `sys_exit` ends the loop.
- **Teardown.** The foreground (`bg_housekeeping` at presents) tears down a
  loop that ended (exit, or a fault: the loop ends and the console carries
  on), and stops one that has not registered after 2 s of CPU.
  `appthreads_bg_stop` takes a loop off core 2 before its memory goes.
- **Perf.** `/v1/perf` `bg` keeps cpu_ms, ticks, slices, starved, overruns and
  max_us per program, and adds core, late, underruns, boosted and period_ms.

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
and runnable-context publication, require a visible running foreground program (or
a live-run game's main), and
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
