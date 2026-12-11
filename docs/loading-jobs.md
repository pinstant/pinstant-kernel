# OS-managed loading jobs and launch artwork

The native worker branch implements a separate LJB1 loading-job extension
(`PIN_LOADING_ABI = 0x4c4a4231`). The ordinary ABI 1 table is unchanged. Mesa and
its shader compiler remain in the SDK/application; the OS owns job identity,
worker scheduling, input, progress presentation and teardown. The dashboard
continues to use pgl.

## Launch presentation

Before loading or restoring a game, the kernel displays its widescreen `hero`
art fullscreen, with its transparent `logo` contained at the top left. Card art
is the fallback; missing images use a neutral background and the game title.
The kernel decodes a bounded, caller-owned copy, so this does not accumulate
registry image caches. The 1280 x 720 cover scales to the display. Its 3.5 MiB
scanout backing is reserved in low physical `.fbmem` memory for the boot lifetime;
the ordinary OS heap starts above the HVS plane's 1 GiB address limit.

The cover stays visible through setup and shader compilation. Its active ownership is
retired only after the first game frame latches. Failed or cancelled launches
return through the normal teardown path. The system loading card is 600 x 220,
bottom right, with separate title, wrapped stage, cancellation hint and bar.
It appears after 150 ms and redraws at most 20 times per second; Home and the
screensaver suppress it. Ordinary notifications keep their existing layout.

## SDK setup helper

After creating the Vulkan instance/device on main, call `pin_vk_run_setup`
from main with a `pin_loading_desc`, callback and argument. The callback runs
with native TLS and a 1 MiB stack. Main joins through OS pause points and
services main-context driver requests. The helper attaches the actual worker,
waits for retirement, finishes the job and returns the callback result.
Firmware without LJB1 returns `PIN_E_NOSYS`; callers must choose a bounded
legacy fallback or report unsupported setup.

The callback can call `pin_vk_setup_progress(ctx, stage, progress)` and
`pin_vk_setup_cancelled(ctx)`. Progress is -1 for opaque work or 0..1000 for
measured units. Cancellation uses `PIN_LOADING_CANCELLED` (-1000), separate
from ordinary OS errors. Esc or controller B requests cancellation only when
`PIN_LOADING_CANCELABLE` is set. A Vulkan compilation already running may
finish before cancellation is observed. The callback cleans up its partial
resources; the helper does not forcibly kill compiler threads.

The native libc releases its allocator lock before invoking a private worker
checkpoint, throttled to every 2 ms. This allows allocation-heavy compilation
to cooperate without pumping foreground state on workers. Pure CPU loops
must explicitly yield. After five seconds without worker lifecycle activity,
the card stops animating and reports a nonresponding worker; animation is not
proof of compiler progress.

## Ownership and persistence

Main begins and attaches a job, workers may update/query it, and main finishes
only after the attached worker retires. Strings are copied, sizes and progress
are checked, handles include generations, and owner teardown invalidates them.
Only one running job is allowed per foreground worker session.

Minesweeper persists a Vulkan pipeline cache in its own SAVE directory with a
2 MiB payload limit, length/checksum envelope and Vulkan header checks for
vendor, device and cache UUID. The native UUID incorporates the pinned driver
and patch build. Writes use a temporary file, sync and atomic replacement;
invalid, stale or oversized caches are discarded and rebuilt.

## Verification

Sanitized host checks cover setup TLS, join/retirement, explicit cancellation
and failure propagation; the OS worker suite covers stale handles, owner
teardown and finish gating. The launch-cover suite exercises real composition,
alpha filtering and display backing lifetime. Real-driver host Minesweeper
checks cold, warm, corrupt, stale and oversized caches over 525 frames with
zero validation errors. Hardware acceptance and any outstanding failures are
recorded separately; these host results do not establish Pi failure recovery.
