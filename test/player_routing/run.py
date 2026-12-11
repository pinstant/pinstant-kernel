"""Build production routing with a pre-change SDK source/object reference.
SDK_REFERENCE must contain include/ and input.c from SDK dc8c528 or earlier.
An existing PRECOMPILED_INPUT object can instead preserve a binary fixture.
"""
import os, pathlib, shlex, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[2]
ref = pathlib.Path(os.environ['SDK_REFERENCE']).resolve()
cc = shlex.split(os.environ.get('CC', 'clang'))
flags = ['-O1', '-g', '-Wall', '-Wextra', '-Werror'] + shlex.split(os.environ.get('SANITIZE', ''))
def run(args):
    subprocess.run(cc + flags + args, cwd=root, check=True)
with tempfile.TemporaryDirectory(prefix='player-routing-') as tmp:
    obj = os.environ.get('PRECOMPILED_INPUT', str(pathlib.Path(tmp) / 'old-input.o'))
    if 'PRECOMPILED_INPUT' not in os.environ:
        run(['-I'+str(ref/'include'), '-c', str(ref/'input.c'), '-o', obj])
    exe = str(pathlib.Path(tmp) / ('routing.exe' if os.name == 'nt' else 'routing'))
    run(['-I'+str(ref/'include'), '-Isrc/kernel', 'test/player_routing/test.c',
         'src/kernel/legacy_input.c', 'src/kernel/inputdev.c', 'src/kernel/padmedia.c', obj, '-o', exe])
    subprocess.run([exe], check=True)
