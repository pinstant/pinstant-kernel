#!/usr/bin/env python3
"""A failed runner must preserve the caller's workspace and clean its child."""
import os
from pathlib import Path
import subprocess
import tempfile

runner = Path(__file__).with_name('run.sh').resolve()
with tempfile.TemporaryDirectory(prefix='updater-parent-') as temporary:
    parent = Path(temporary)
    sentinel = parent / 'caller-owned.txt'
    sentinel.write_text('preserve this data')
    env = os.environ.copy()
    env.update(W=str(parent), SRC=str(parent / 'missing-source'))
    result = subprocess.run(['bash', str(runner)], env=env, capture_output=True, text=True)
    assert result.returncode != 0
    assert sentinel.read_text() == 'preserve this data'
    assert list(parent.iterdir()) == [sentinel], 'runner leaked temporary child'
print('failure cleanup: caller-owned directory preserved; unique temporary child removed')
