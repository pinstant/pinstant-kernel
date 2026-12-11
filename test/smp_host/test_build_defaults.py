"""Exercise the production build defaults and explicit overrides with clang."""
from pathlib import Path
import os, shlex, subprocess
root = Path(__file__).resolve().parents[2]
s = (root / 'build.sh').read_text()
a = s.index('CONFIG_FLAGS=""')
b = s.index('\n# Storage', a)
script = 'set -euo pipefail\nCFLAGS=""\n' + s[a:b] + '\nprintf "%s" "$CFLAGS"\n'
cases = [({}, {'USE_SMP':'2', 'SMP_CHORES':'71', 'USE_BT':'1', 'SPIN_CHECK':'1'}),
         ({'USE_SMP':'0','SMP_CHORES':'1','USE_BT':'0','SPIN_CHECK':'0'}, {'USE_SMP':'0','SMP_CHORES':'1','USE_BT':'0'}),
         ({'EXTRA_CFLAGS':'-DUSE_SMP=0 -DSMP_CHORES=0 -DUSE_BT=0 -USPIN_CHECK'}, {'USE_SMP':'0','SMP_CHORES':'0','USE_BT':'0'}),
         ({'EXTRA_CFLAGS':'-D USE_SMP=0 -D SMP_CHORES=3 -D USE_BT=0 -U SPIN_CHECK'}, {'USE_SMP':'0','SMP_CHORES':'3','USE_BT':'0'}),
         ({'EXTRA_CFLAGS':'-DUSE_SMP=1 -DUSE_APP_THREADS=1'}, {'USE_SMP':'1','SMP_CHORES':'71','USE_BT':'1','SPIN_CHECK':'1','USE_APP_THREADS':'1'})]
for custom, expected in cases:
    env = {k:v for k,v in os.environ.items() if k not in ('USE_SMP','SMP_CHORES','USE_BT','SPIN_CHECK','EXTRA_CFLAGS')}
    env.update(custom)
    flags = subprocess.check_output(['bash','-c',script], env=env, text=True).splitlines()[-1]
    result = subprocess.check_output([os.environ.get('CC','clang'),'-Werror',*shlex.split(flags),'-dM','-E','-x','c','-'], input='', text=True)
    macros = dict(line[len('#define '):].split(' ',1) for line in result.splitlines() if line.startswith('#define ') and ' ' in line[len('#define '):])
    for key, value in expected.items():
        assert macros.get(key)==value, (custom,key,macros.get(key))
    if 'SPIN_CHECK' not in expected: assert 'SPIN_CHECK' not in macros
    if 'USE_APP_THREADS' not in expected: assert 'USE_APP_THREADS' not in macros
assert '$CONFIG_FLAGS ${EXTRA_CFLAGS:-}' in s[s.index('\nCOMMON='):]
print('production defaults: SMP2/mask71/BT/spin, single-core/mask/off overrides, EXTRA_CFLAGS and app-thread opt-in passed')
