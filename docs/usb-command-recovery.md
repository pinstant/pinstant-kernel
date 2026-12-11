# xHCI command timeout containment and boot recovery

Recurring warmboot logs show `usb: enable slot failed -1` for root port1,
high-speed3, route00000/depth0, with zero keyboards. `-1` is the host's 500ms
command wait timeout, distinct from controller completion codes (`-CC-100`).
This proves missing timely command completion, not its underlying hardware cause.

Command Completion Events now match the entire 64-bit submitted Command TRB DMA
pointer. An unrelated/late completion cannot set another command's result; nested
submissions are rejected. A timed-out command poisons its command ring, preventing
new submissions or address reuse until a completed controller reset retires it.
Timeout diagnostics record type/TRB address, USBSTS, CRCR, event-head ownership
and unmatched command count. They never log USB input reports.
DMA payload reads are ordered after event ownership, and initialized DMA rings
are published before starting the controller.

At boot only, a command timeout before **any** host device or context is live
allows one full xHC stop/reset/reinitialize/rescan. The gate checks both ndev
and every device slot, so a partially allocated context also prevents recovery.
The reset path waits for initial HCRST/CNR readiness before operational writes,
requires HCHalted before asserting HCRST, then waits for HCRST and CNR to clear.
Only after all proofs may it rewind the private controller DMA allocation mark,
reset command/event indices, and initialize fresh rings/DCBAA/scratchpads. This
avoids exhausting the 256KiB DMA pool by allocating a second scratchpad set.
Halt/reset/start failures stop recovery; a second command timeout is logged and
never retried again. No runtime controller reset or general hotplug retry occurs.
Existing device transfer handling is otherwise unchanged.

The readiness and Command TRB Pointer requirements follow Intel's
[xHCI1.2b specification](https://cdrdv2-public.intel.com/625472/625472_xHCI_Rev1_2b.pdf),
sections4.6.1,5.4.1/5.4.2 and6.4.2.2. These are correctness fixes; hardware
recovery and the cause of the original timeout remain to be verified separately.

`python3 test/input_devices/test_xhci_command.py` extracts the production command,
ring, reset and boot functions and runs them with a scripted register/event/DMA
backend under ASan/UBSan. It checks 64-bit pointer mismatches, duplicate/late
events, nested producers, completion errors, ring wrap, poison/no-reuse, DMA
preservation on initial readiness/halt/reset/CNR failure, index reset after
success, exactly one boot attempt, failure at each handshake/start stage and
refusal when host devices/contexts exist. No hardware access is made.

The runtime command ring remains poisoned after a timeout with live devices;
safe command-abort/endpoint recovery is a separate followup. Existing endpoint
recovery callers that ignore command failure warrant a separate lifetime audit.
This patch does not claim arbitrary runtime USB recovery.
