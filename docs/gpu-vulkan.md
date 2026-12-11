# Shared OS graphics foundation

The OS owns GPU buffer allocation, per-program handle tables, command-list
submission and completion fences, display planes, and teardown. Mesa V3DV and
the shader compiler are an optional application-side SDK library. The dashboard
renderer remains unchanged.

Each program has 16,384 reusable GPU buffer handles. The shared byte pool is
unchanged: handle exhaustion returns `PIN_E_NOSPC`, while physical allocation
failure returns `PIN_E_NOMEM`. Native vkQuake reached the former 4,096-handle
limit while its tracked allocations were still below the shared byte budget.
The global free-range table covers the alternating-page worst case for the
entire pool, so freeing thousands of small buffers does not lose fragmented
ranges. The host GPU suite exercises 16,384 simultaneous handles, 8,192 holes,
owner separation, reuse, quota/memory failure and complete pool reclamation.

Native Vulkan applications use the ordinary GPU/display ABI and PTH1 minor 4.
Foreground games, the shell and visible screensavers/modal apps can initialize
the worker service. Hidden programs, background ticks and miniapps cannot.
Only one worker session may own the two application worker cores at a time;
nested Vulkan clients require further per-session scheduling before migrating
the dashboard. The existing pgl dashboard has no worker session.

GPU submissions now validate top-level BCL/RCL ranges, tile allocations and BO
handles against the calling program. Legacy submissions may omit the handle
list, but their top-level addresses must still belong to the caller. This is
not hardware isolation: programs still run at EL2, share one GPU address space,
and embedded command packets are not fully validated. Unsupported submission
extensions/performance counters are rejected. Completed fence values alone
succeed. CL admission now returns before hardware completion. A locked state
machine advances binning then rendering on core 0, with real counter-based
completion and bounded hardware deadlines. The existing pgl client explicitly
waits for its fence and retains its rendering behavior.

The PTH4 gpu_submit_cl/gpu_poll functions are narrow worker-safe checkpoints:
they bind the caller's actual worker owner, validate its CL/BO ranges under a
resource lock, and never borrow the foreground global current-program pointer.
Full submission queues return AGAIN; polling is nonblocking. Ordinary ABI functions
remain main-only. BO release and snapshots drain pending hardware work before
memory can be reused. The CL engine has a separate short-held register lock;
neither its core-0 progress nor a worker's submit/poll requires a main pump.

Hardware faults currently force a SoC reboot before GPU-visible memory can be
freed: an in-place V3D reset has not been validated. Software device loss wakes
Mesa's CPU waiters and permits queued-payload cleanup. CSD compute uses the
same ordered engine and completes only after TMU and L2 cleanup. TFU remains
unserved.

### Bounded ordered GPU submissions

The GPU service accepts up to 32 copied CL/CSD descriptors, including the
executing job. Core 0 retires that job only after its real completion counter
and requested cache maintenance finish, then starts the next FIFO entry.
Execution remains serial across bin/render/compute; this does not implement
Linux's separate hardware-engine schedulers or completion interrupts.

Each program's local fences map through a bounded ring to global FIFO tickets.
Waiting for an earlier fence completes only that prefix, not later pending
jobs. A live ring entry is never overwritten; a full worker queue returns
`PIN_E_AGAIN`. Admission validates the original owner and copies descriptors
before returning. BO free still drains the whole FIFO before recycling GPU
memory under the resource lock, and fault recovery still reboots before DMA
memory can be released. This conservative lifetime rule replaces neither
per-BO references nor future cross-engine dependency tracking.

The native Mesa queue can submit an ordered batch ahead, then wait for its
final ticket before signaling Vulkan completion. CPU indirect dispatch reads
retain a separate preceding GPU drain. `/v1/perf` exposes `queue_depth`,
`queue_peak` and `queue_capacity`, counting the executing job. Host tests cover
FIFO/cache ordering, copied descriptors, full-queue rejection, ring wrap,
partial owner-isolated fences, faults and ticket overflow.

### Completion interrupts and cooperative worker waits

After the SMP hand-over, V3D's [BCM2711 SPI 74](https://github.com/torvalds/linux/blob/v6.12/arch/arm/boot/dts/broadcom/bcm2711.dtsi)
(GIC ID 106) stays on core 0. The IRQ entry services faults/overflow before
acknowledging observed status, and acknowledges before starting another job.
It never clears a newly reasserted overflow bit. The existing real counters
and ordered cache maintenance still decide fence completion. Core-0 polling
remains a backstop for cache readiness, deadlines and missed interrupts.
`irq_count` and `irq_retired` distinguish delivered IRQs and FIFO jobs retired
inside the handler; other completions can be observed first by a poll.

PTH1 minor 5 appends worker-only `gpu_wait`. A completion epoch and the worker
wait lock close the poll-to-park race. Retirement notifies registered GPU
sleepers after releasing L_GPU; no app pointer is retained by the GPU service.
Pause, resume and cancellation wake sleeping workers through the existing
lifecycle path. The native library uses this function when minor/size/pointer
checks allow it, retaining minor-4 polling on older kernels. The v1 ABI is
unchanged. Host tests cover timeout, completion-before-park, pause/cancel,
IRQ acknowledgement ordering and both SDK discovery sizes.

The SDK native presentation helper waits for a Vulkan fence before showing a
linear BGRA allocation through display_commit. Double-buffering permits the
previous scanout allocation to be reused after the next display latch. The
OS detaches a departing owner's planes and retires workers before reclaiming
its image and buffers. Screensaver wake restores the pgl dashboard's frame.

Validation: test/gpu_submit/run.sh covers ownership, malformed ranges/handle
lists, overflow and the legacy render-only path. test/appthreads_host/run.sh
covers visible-slot eligibility, hidden-slot rejection, concurrent core claims,
worker lifecycle/main dispatch and terminal watchdog behavior. Actual Vulkan
Pipes hardware evidence is maintained in the companion kni-pinstant reports.

### Completion latency (2026-12-08)

The OS now advances immediately ready execution/cache-clean phases in one
bounded poll. It stops as soon as hardware is still pending; it does not spin
for a completion or signal before either cache-clean stage has finished.
The compute host fixture covers immediate cleanup, independently delayed TMU
and L2 cleanup, pending dispatches and fault recovery through this actual path.
The complete GPU sanitizer suite and standalone SMP build pass.

Native vkQuake's 1080p fixed-scene profile exposed significant completion-wait
overhead from its driver's 1,000 µs sleep interval. On this kernel, changing
only that client interval to 100 µs improved the measured scene from 11.40 to
14.12 fps; restoring 1,000 µs returned it to 11.31 fps. These are inclusive
software wait timings, not hardware timestamp queries. The interval tuning
lives in the companion native driver/engine, not in the ordinary kernel ABI.
Do not attribute that whole gain to bounded phase retirement alone.

The deployed image is `build-vulkan-poll-ready/kernel8.img`, build
`Dec 8 2026 07:29:56`, SHA-256
`eeb197be8db48fa12841b9d4f6e8ef74bbce647f91f66f546e6caf63e1d4abfb`.
The account-viewer base and the dashboard renderer are preserved.
Detailed samples are in the companion `reports/vkquake-perf-pi.json`.

### Read-only GPU stage diagnostics

`GET /v1/perf` optionally includes `gpu`: current firmware-reported V3D clock,
AXI configuration/max-length field, raw ERR_STAT/MMU fault registers, admitted/completed
tickets and CL/CSD job counts. `observed_us` accumulates idle, bin, render,
compute, TMU-clean and L2-clean intervals from the first GPU job. Subtract two
snapshots and divide by their `sample_us` difference to analyze a steady window.
These are software-observed phase intervals, including time until completion
is polled; they are not hardware timestamp queries or proof of uninterrupted
GPU execution. They must not be added to application wait totals.

The endpoint does not kick or poll the engine. It copies GPU state under its
short register lock, and performs the clock mailbox request separately with
local IRQs masked. The existing top-level `throttled` field supplies firmware
SoC throttle flags. A missing `gpu` member means an older kernel; `up:false`
means no available V3D provider. The endpoint remains additive to the existing
remote protocol and changes no application ABI. `err_stat` is raw register
data, not a count of errors: bit 12 (`vcd_idle`) is an idle status indicator.
The bit name follows the [Linux V3D register header](https://cos.googlesource.com/third_party/kernel/+/refs/heads/contrib/main-R101-cos-5.15-spr-emr-support-2/drivers/gpu/drm/v3d/v3d_regs.h)
(`V3D_ERR_VCDI`); the raw value is retained for diagnosis.

`test/gpu_submit/run.sh` covers phase attribution, nondestructive snapshots,
long-uptime clock conversion and the actual diagnostic JSON formatter's lock
ordering and buffer sizes. The GPU monotonic conversion divides before scaling
so the architectural counter does not overflow after several days of uptime.

### Dependency-safe bin/render pipeline

`PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP` advertises optional CL flag
`PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT`. A producer may set it only when binning
has no dependency on earlier jobs. Legacy flags retain serial execution.
The bounded FIFO can run the next CL's BIN alongside the current RENDER;
it never passes a CSD job, a geometry dependency or a pending cache clean.
Rendering and public completion fences remain ordered, including cache work.

Overflow pages belong to their CL ticket through render completion. Two live
owners share the existing pool; an exhausted pool stalls the new binner until
the older renderer releases pages. No live page is recycled early. IRQ status
is not cleared when starting a second lane. Fatal faults still quiesce DMA.

Supplementary `active_lanes` bits are BIN=1, RENDER=2, CSD=4, CLEAN=8.
`bin_prefetches` and `bin_render_overlap_us` describe software-observed overlap;
the original exclusive `observed_us` counters retain their sum semantics.
These are not hardware timestamps. CSD remains serial in this first stage.
The production scheduler tests cover both completion orders, dependencies,
cache gates, timeouts, ring wrap, overflow exhaustion and deferred refill.

PTH1 minor 6 appends worker-safe `gpu_submit_csd` (capability
`PIN_THREAD_GPU_CSD`). It shares CL's owner-local completion ring, resource
validation and cooperative lifecycle checkpoint. A full ring or hardware queue
returns `PIN_E_AGAIN` without publishing a fence or blocking the OS core.
The main-only v1 entry retains blocking admission through the same validator.
This avoids main dispatch per compute job; it does not enable CSD/render
overlap or weaken compute/cache dependencies. The table grows to 17 functions
(152 bytes), preserving the existing 144-byte minor-5 and 136-byte minor-4
prefixes. Native Vulkan requests those fallback sizes explicitly.
