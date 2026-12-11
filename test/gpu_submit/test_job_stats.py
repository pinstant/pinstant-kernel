"""Job diagnostics through the production FIFO; validates the emitted JSON."""
from pathlib import Path
import json,os,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
 exe=Path(tmp)/'jobs'
 subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O1','-g','-fno-pie','-no-pie','-Wall','-Wextra','-Werror',
  '-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(root/'test/gpu_submit/test_job_stats.c'),'-o',str(exe)],check=True)
 lines=subprocess.check_output([str(exe)],text=True).splitlines()
assert len(lines)==2
summary,trace=map(json.loads,lines)
assert summary['ok'] and trace['ok'] and summary['now_us']==trace['now_us']
assert len(summary['classes'])==40 and all(len(c)==15 for c in summary['classes'])
assert len({c[0] for c in summary['classes']})==40
assert len(trace['trace'])==128 and all(len(t)==15 for t in trace['trace'])
tickets=[t[0] for t in trace['trace']];assert tickets==sorted(tickets) and len(set(tickets))==128
assert set(summary['csd_behind_cl'])=={'disjoint_us','common_only_us','specific_us','jobs'}
assert summary['retired']==summary['admitted']
print('GPU job diagnostics PASS: lane gates by BO sharing, bin/render/compute/clean attribution, idle split, ring wrap, class replacement, bounded valid JSON')
