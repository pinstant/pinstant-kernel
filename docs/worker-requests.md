# Worker requests (WRQ1)

Worker threads (PTH1, `app-threads.md`) may not call the ordinary ABI: the
net stack, FatFs and card I/O were written for one caller at a time. Before
WRQ1 the only way out was `main_call`, which runs the work on the owner's
main thread at its next pump. WRQ1 lets a worker post the call itself; the
kernel carries it out on core 0 and posts the answer back. The worker sleeps
meanwhile; the main thread is not involved.

Public header: `src/kernel/pin_req.h` (the SDK's `<pinstant/pin_req.h>` adds
helpers). A side table through `get_abi(PIN_REQ_ABI, size)`, like PXF1 or
HNT1: no ordinary ABI entries and no struct in the frozen OS 7 ABI changed.
NULL on a kernel without worker threads.

## The calls

| op | arguments | result / output |
|---|---|---|
| FILE_OPEN | root, PIN_O_* flags, path | a request file handle |
| FILE_CLOSE | handle | 0 |
| FILE_READ | handle, len (<= 64 KB) | bytes read, the bytes |
| FILE_WRITE | handle, data, len (<= 64 KB) | bytes written |
| FILE_SEEK | handle, offset, whence | new position |
| FILE_STAT | root, path | 0, `struct pin_stat` |
| DIR_READ | handle (opened with PIN_O_DIRECTORY) | 1 / 0 at the end, `struct pin_dirent` |
| NET_RESOLVE | host name | 1, IPv4 (waits up to timeout, default 10 s) |
| NET_CONNECT | IPv4, port | socket handle (connecting) |
| NET_STATE | socket | PIN_NET_S_*; waits while connecting |
| NET_SEND | socket, data, len | bytes taken; waits while the send buffer is full |
| NET_RECV | socket, len | bytes, PIN_E_EOF; waits while nothing has arrived |
| NET_CLOSE | socket, abort flag | 0 |
| TIME_UTC | | PIN_TIME_* quality, int64 us since 1970 |
| RANDOM | len (<= 4096) | the hardware RNG's bytes |

"Waits" means the kernel keeps a would-block answer for up to
`timeout_us` and answers early on progress, error or end; 0 answers at once.
So a worker blocked on a socket costs core 0 one cheap retry every 250 us
and costs its core nothing (the worker sleeps).

Worker API: `submit` (a ticket), `wait` (sleep until ready, a lifecycle
checkpoint), `finish` (copy the output out, free the ticket), `cancel`.
Up to 16 tickets per program, 32 on the console.

## Where they run

Core 0's chore loop, as the `wreq` step (`smp.c`), for both files and
sockets:

- **Net:** lwIP/nsock already run on core 0 (`net` chore, `SMP_CHORES`), and
  `net_abi.c` serialises on `L_NET`. Requests call the same `netabi_*`
  functions with the program as the handle owner, so their sockets are the
  program's (the main thread can use them and vice versa) and
  `netabi_release` closes them at exit.
- **Files:** FatFs public calls take `L_FS` and are already used from core 0
  (`snapdel`, `artcache`), including card and USB-drive I/O. Paths go
  through the same sandbox as `fs_open` (`mkpath`, via `abi_req_path`), with
  the owner's permissions and roots. Request files live in their own table,
  not the program's `fds` (which only its main thread touches).
- Locks are only **tried**: an install slice can hold `L_FS` for 8 ms, and
  core 0 must not stall audio and net for it. A busy lock moves the op to
  the next pass. Reads and writes move 16 KB per pass.

Not offered: writes to `stores.json` (they need the protected pre-write
snapshot, a main-thread job: PIN_E_ACCES), UDP, and programs with only the
`multiplayer` permission (their store-host checks stay on the main thread).

## Lifetime and safety

- **No pointers into the program are kept.** Submit copies the path or host
  name and the bytes to write or send into a kernel slot (bounce buffer from
  the kernel heap); the output stays there until `finish` copies it out, on
  the worker's own context, after a range check against its program. Core 0
  never touches program memory, so a paused, frozen or exiting program can't
  leave it a dangling pointer (the libpinsys http clock crash, f53620a, was
  that pattern).
- **Pause:** `wait` calls the PTH1 checkpoint every time round, and sleeps at
  most 2 ms between checks even if a wake-up is lost, so the 2 s pause
  acknowledgment never trips. Requests keep running on core 0 during a
  pause; the answers wait.
- **A worker ends** (returns, exits or is cancelled): `worker_exit` calls
  `wreq_context_gone`. Its finished answers are freed, its pending ones are
  orphaned and core 0 drops them (a pending name lookup is cancelled).
- **The program exits or is suspended** (`abi_teardown`): `wreq_owner_gone`
  frees all its slots, waits for an op core 0 is carrying out for it right
  now (one op, bounded, never waiting on the foreground), then closes its
  request files. This runs before `netabi_release`, which closes its sockets
  and lookups.

## Fairness and cost

- Idle cost: one atomic load per chore pass.
- At most 400 us of ops per pass (one op always runs), round robin over the
  slots, so one busy program can't starve another and audio, GPU poll and
  net keep their turn.
- Per-op times show in `/v1/perf` as the `wreq` step (`max_us`, `avg_us`)
  next to the other chores.

## Tests

```
sh test/wreq_host/run.sh
CFLAGS="-O1 -g -fsanitize=address,undefined" sh test/wreq_host/run.sh
```

Eight workers of two programs, chunked reads, string/data copy at submit,
would-block deadlines and early completion, the per-program cap, cancel and
lookup drop, worker exit, teardown during an op, the pass budget and the idle
pass. The ops themselves (`wreq_sys.c`) are the kernel's existing net and
FatFs paths; they are exercised on the Pi.
