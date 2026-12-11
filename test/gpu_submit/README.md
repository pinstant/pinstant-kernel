# Graphics and compute admission/completion checks

Run `bash test/gpu_submit/run.sh` on Linux/WSL. The suite compiles the actual
owner validator and shared graphics/compute state machine with sanitizers, and
extracts the actual ABI bodies for the worker ownership fixture.

Compute uses the existing ABI 1 `gpu_submit_csd` slot. Only V3D 4.2 direct
dispatch packets with owned code/uniform BO ranges and handles are accepted.
Syncobj, extension, perfmon and reserved fields are rejected. This is admission
validation, not a sandbox for arbitrary shader addresses.

CL and CSD share one ordered engine and ticket sequence. Tests model distinct
bin/render/compute counters, eight-bit wrap, busy admission, deadlines, MMU
faults and quiesce-before-free. A CSD completion enters TMU write-combiner clean
then L2T clean; the fence stays pending through both. Flagged CL submissions use
the same cache maintenance. Hardware timeouts use a callback-free watchdog reset
because DMA must stop before GPU memory can be recycled.

These are deterministic host tests. Actual shader results are tested separately
by kni-pinstant's Vulkan compute diagnostic on the Pi.
