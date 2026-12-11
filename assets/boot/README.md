# New supplied boot animation (1080p derivative)

`user-boot.gif` is the original user-supplied second clip, exactly 30 coalesced
640×360 frames at 100 ms each (3.000 s). Source SHA and original RGB frame
hashes are in manifest.json. The animation resolves to its own glowing bolt;
the master wordmark and tagline fade in below it during the final second,
without covering it with the old square icon. The pre-initialization surface
stays dark until synchronized playback begins, rather than holding white.

Offline restoration uses [Real-ESRGAN x2 ONNX](https://huggingface.co/SceneWorks/real-esrgan-onnx)
(BSD-3-Clause, pinned SHA256 7115ba92e8a1bfa63d68558ef006ef3d91273a068d321b1439f8bb1c9179002c).
A bounded 65% blend with the Lanczos original limits hallucination/gradient
changes. Then Lanczos resampling produces 1920×1080. No new motion, generated
frames or neural runtime on Pi. The original 3-second PCM cue is unchanged.

Rebuild offline (Pillow, numpy, onnxruntime, zstandard):

    python tools/upscale_boot_motion.py assets/boot/user-boot.gif MODEL.onnx RESTORED_DIR
    python tools/make_boot_motion.py --frames RESTORED_DIR

Every frame is independently checksummed zstd of horizontal per-channel
modular differences in BGRX with 6-bit quantization; decoded colors are
expanded to 8-bit, error ≤3 code values relative to the restored frame.
Native 1920×1080 is copied without runtime scaling. Independent frames preserve
absolute timing if a storage stall causes a skipped frame. The generated
compressed asset is committed; no model or restored source PNGs required for
a normal kernel build. Source PNGs and preview are archived separately.

`python test/boot_motion_host/run.py` verifies source hashes, all30 restored
frame hashes, actual C native output before fade, timing, no framebuffer/audio,
reentrant gate, recovery, debug suppression and SD safe points. The existing
firmware framebuffer retirement test protects against a stale boot frame
reappearing during dashboard use. Actual Pi timing is measured in boot logs.
