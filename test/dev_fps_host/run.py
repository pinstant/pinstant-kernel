"""The developer FPS badge became the performance overlay: run its suite.

Kept so the documented command (python3 test/dev_fps_host/run.py) still works.
"""
from pathlib import Path
import subprocess, sys
subprocess.run([sys.executable, str(Path(__file__).resolve().parents[1] / 'perf_overlay_host' / 'run.py'), *sys.argv[1:]], check=True)
