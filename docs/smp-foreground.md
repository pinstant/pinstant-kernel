# Two foreground cores: the foreground lock

Status: the lock, the generated system-call stubs, the turn-taking policy
and the hop of the foreground thread to core 3 are in the tree. The hop is
compiled in only with `EXTRA_CFLAGS=-DUSE_FG_CORE3=1` and has never been
booted. Nothing takes the lock yet: `fg_go_live()` is not called, and no
program is handed the stub table. Design: section 9 of the live-dash
design notes.

## Cores

| Core | Runs |
|---|---|
| 0 | kernel chores (network, files, USB, sound), under the subsystem locks |
| 1 | the game's main context. Games only. |
| 2 | the game's worker contexts |
| 3 | a run list: the system context (dashboard, screensaver, modal app, microapp) and worker contexts; whoever owns the program in front goes first |

## One foreground thread, two cores (steps a and b)

Until a game and the dashboard run at the same time, only one foreground
program executes at any moment. So the first steps keep one foreground
thread of control and move it: `smp_fg_hop(core)` (smp.c) takes the calling
thread to core 1 or core 3. `loader_run_prog` hops to core 1 for a game and
to core 3 for anything else, and back when the program is done; `cur`, the
call rings, the watcher, the mini-dash and the pause points keep their
single-foreground meaning.

A hop is the boot hand-over again. With interrupts masked the source core
saves, and the destination restores: HCR_EL2 and CNTVOFF_EL2, FPCR/FPSR,
TPIDR_EL0/EL1, the three foreground timers as armed (CNTP the watcher,
CNTHP the slices, CNTV the audio refill unless core 0 has it), their PPIs,
the targets of every enabled peripheral interrupt that is not a core 0
chore, the thread's fault stack (`exc_sp`), the foreground end of the two
call rings, and `spin_fg_core`. The arriving core drops its TLB first. A
hop is refused (the thread stays) while it holds a subsystem lock; the
foreground lock is given up and retaken around it.

Core 3 runs the worker loop permanently once the first hop has started it;
each pass it takes the thread if one has arrived and runs it until it hops
away. While the thread is on core 3 the workers of that core wait, so in
these steps the system side's own workers are placed on core 2. Sharing
core 3 between the thread and workers is the turn-taking below, which
arrives with the step that needs it (a game running while the dashboard is
in front).

Every "am I on the foreground core" test in the kernel asks
`smp_on_fg_core()`; none compares with 1.

Counters: `smp_fg_json` (core, hops, longest hop, refused).

Known unknowns until it runs on the Pi: anything else per-core that the
foreground thread set up after boot on core 1 and that is not in the list
above (a system register, a per-core cache of something); interrupts
enabled later by drivers; the cost of a hop.

## Lock order

    L_FG -> L_NET -> L_FS -> L_USB -> L_AUD -> L_GRES -> L_GPU -> L_MBOX -> L_HEAP -> L_LOG

`L_FG` (`fg.h`) covers everything a system call touches that has no lock
of its own: the program table, the loader, planes and HVS lists, input,
the mini-dash, settings. The rest are as in [smp.md](smp.md).

Rules for `L_FG`:

1. It is taken only through `fg_enter()` / `fg_try_enter()`, and it is
   first. Taking it while holding any other lock is an order violation
   (`SPIN_CHECK` builds count it in `spin_violations`).
2. Every slot of the system-call table is entered through a generated
   stub: `fg_enter`, the real function, `fg_leave`.
3. It is re-entrant per core, so a callback into the program made from
   inside a call may call in again.
4. It is never held across a wait or a context switch.
   `fg_wait_begin()` gives it up whole and returns the depth;
   `fg_wait_end(depth)` takes it back when that context runs again.
5. Core 0's chores never take it. An interrupt handler that needs
   foreground state uses `fg_try_enter()` and comes back later if it
   fails.
6. A context is only preempted while it runs its own program's code, so a
   context that is not running never holds this or any other kernel lock.

Misuse that can be refused is refused and counted in every build
(`fg_stats.violations`): leaving without holding it, ending a wait while
holding it.

## The stubs

`tools/gen_abi_stubs.py` reads `struct pin_abi` and writes
`src/kernel/abi_stubs.S` and `abi_stubs.h`: one three-instruction stub per
slot (all 151: the 98 the kernel's header names and the 53 appended ones),
and a common part that saves x0-x8 and v0-v7, takes the lock, calls
`abi_fg_real[slot]`, and releases the lock keeping x0, x1 and v0. The table
`abi_fg_table()` returns has the layout of the ordinary one; only the
pointers differ.

A slot cannot be added without a stub:

- `abi.c` will not compile if `ABI_FG_SLOTS` differs from the table's slot
  count;
- `gen_abi_stubs.py --check` fails if the generated files are not what the
  header produces, if the SDK's header (when present beside this
  repository) disagrees on a slot, or if a slot could not go through a
  stub (more than eight arguments, variadic, a struct by value);
- `test/fg_host/test_stubs.py` checks one stub per slot, in order, each
  naming its own slot.

`sys_exit` does not return through its stub: the loader drops the lock
when it tears the context down (to be done with the loader step).

## Core 3 takes turns

Core 3 runs a list of contexts: the system context and the worker contexts
placed there: a game's, once it asked for the shared core
(`pin_threads_shared_core`, a `create` with `PIN_THREAD_DESC_CORES`;
`appthreads_worker_cores`), and a screensaver's or app's always. A game
that has not asked has all its workers on core 2. The system side's
workers also use core 2 whenever no game's workers are there. `runq.c` is the policy, with no registers or timers in it:

- an entry is high when the program that owns it is in front, low
  otherwise; a ready high entry runs before any low one;
- low entries run whenever the high ones wait (a dashboard at 60 Hz waits
  for most of every frame), and are interrupted when a high entry's wait
  ends;
- low priority is never a pause: ready for 20 ms without a turn, a low
  entry gets 1 ms. A frozen game's workers are not on the list at all;
- equals take turns in order and are not preempted.

With a game in front and the dashboard parked, the list is the game's
workers there and nothing else.

Not wired in yet: the loop in `appthreads_platform.c` still schedules
core 3.

## Tests

`test/fg_host/run.sh`: the stub checks above, then two threads standing
for cores 1 and 3 enter, nest, wait and try-enter 200,000 times each around
state that only the lock protects; no overlap, no lost update, no
violation.

`test/runq_host/run.sh`: the policy on a simulated core with a made-up
clock: workers alone, a 60 Hz dashboard over a worker that never yields
(no late frame, no wake delay), a dashboard that never waits (the floor),
a full list, a change of front, an event wake.
