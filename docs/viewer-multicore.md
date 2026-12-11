# Viewer ownership and multicore audit

Capture and encoding have different owners. Only the foreground reads HVS
RGB descriptors and app/guest/overlay pixels. A bounded capture slice obtains
fresh descriptors on its stack and drops every source pointer before returning.
The next slice can sample the next display frame; captures are not atomic
hardware scanout snapshots. Applications must synchronize their own concurrent
pixel writers, as for ordinary display presentation.

Once composition completes, the viewer owns immutable pixels in its permanent
1280x720-capacity buffer. Core3 only JPEG-encodes that private frame. Its mailbox
claim goes through smp_run_on; native app workers may own core3, so BUSY retains
the existing bounded local/network encode fallback. No preemption, wait for an
app worker, or source-buffer lifetime assumption is needed. The separate native
thread integration adds an atomic mailbox CAS (ee2eb7f); integrate it with this
change before enabling native worker submissions on production SMP builds.

The existing present hook uses spare time with a2ms vblank target margin and
one capture/MCU row of slack. Foreground ABI pause points, overlay loops and the
kernel idle loop service capture when presents stop or the starvation floor
applies. Network work cannot start/read a capture. Settings/session state are
serialized; close cannot reset an outstanding worker's encoder, and reopen
waits for completion. Composed/JPEG allocations remain bounded and retained.
Debug stats report posted JPEG jobs and busy-core fallback attempts.

HVS SAND128/YUV video has no implemented CPU readout in this path. It is omitted
explicitly; stale RGB framebuffer memory is never substituted behind it. RGB
application planes, guest, scrim, notices, pointer and debug overlays remain
capturable. A YUV-only screen yields a black viewer frame (or503 for a fresh
screenshot with no RGB layer). MoonStream/video-base visibility is therefore
not claimed. No decoder or unsupported hardware capture API was invented.

## Diagnostic screenshots

Fresh GET /v1/screenshot (including scale/plane/list options) runs through the
existing cancellation-safe foreground request queue on SMP network-core builds.
The network core receives only the completed private image and response. A2s
foreground timeout returns503; disconnected/timed-out requests retain their
own allocation until the worker retires, then free it. Allocation failure
returns503 rather than serving a raw live BO pointer. Pixel copies omit final
row padding, which is not required to exist after the last validated BO pixel.
Sources/output are bounded to4096x4096 and64MiB; the compositor has at most16
planes. No source pixels are read on the network core.

GET /v1/screenshot?cached=1 explicitly requests the most recent complete
viewer-owned RGB composition, copied into request-owned memory (at most3.6MiB).
It returns X-Capture-Stale:1 and X-Capture-Age-Ms. It can work during a deliberate
foreground hang if a complete private viewer frame exists. It returns503
before any viewer capture, during partial replacement, or if copying is busy
or allocation fails. Reopen invalidates the prior session's cache; close keeps
its last complete private image available. There is no unsafe live-BO opt-in.
The cache is a diagnostic fallback, not evidence that the current display has
been read successfully during a hang.

## Evidence and remaining hardware work

Native production viewer/JPEG tests check decoded image quality, alpha/order,
credits, input and sliced CPU budgets. The640px test delivered59 frames in120
simulated60Hz presents (29.5fps), with longest measured slices0.93–5.46ms inside
a5.667ms spare budget; starved captures delivered3 frames in3s. These are host
measurements, not Pi performance claims.

The real production viewer also runs with concurrent foreground, network and
asynchronous JPEG worker threads under ASan+UBSan. It repeatedly frees/replaces
the RGB source immediately after each capture callback, resizes, closes/reopens,
holds an outstanding worker through disconnect, contends with an app-owned core3,
and copies cached diagnostic images concurrently. Production foreground bridge
tests verify snapshot ownership transfer, disconnect after allocation and
capture still running at timeout. Production HVS/screenshot tests cover YUV
omission, RGB overlays, cached headers/failure, NET queue routing, tight padded
last rows, allocation failure and existing capture ordering/scaling.

Run: bash test/view/build.sh; bash test/view/run_lifetime.sh (clang, pthreads);
python test/capture_host/run.py; python test/smp_host/test_remote_work.py.
SANITIZE flags can enable host memory/undefined checks. AArch64 viewer/remote
compile with -Werror and SMP2/SPIN_CHECK; ABI/HVS/main objects also compile.
ThreadSanitizer cannot initialize on this WSL host (unexpected memory mapping);
no TSan-clean claim is made. Hardware still needs integrated tests for actual
640px dashboard throughput/frame impact, app teardown under a live viewer,
core3 busy fallback, stale diagnostic headers and RGB-only video limitations.
No hardware or release action was performed in this audit.
