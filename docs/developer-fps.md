# Developer FPS badge

Replaced by the **performance overlay**, an OS setting available with or
without developer mode: see [performance-overlay.md](performance-overlay.md).

While no overlay level has been chosen, a console with developer mode on
still shows the FPS badge at the top right, as before. The level and corner
are then set in the mini-dash's Settings tab. Developer mode itself is
unchanged.

Host checks:

```sh
python3 test/perf_overlay_host/run.py
python3 test/capture_host/run.py
```
