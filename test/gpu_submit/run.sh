#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel test/gpu_submit/test.c -o "$work/check"
"$work/check"
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel test/gpu_submit/test_async.c -o "$work/async"
"$work/async"
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-misleading-indentation -fsanitize=address,undefined -Isrc/kernel test/gpu_submit/test_compute.c -o "$work/compute"
"$work/compute"
${CC:-cc} -std=c11 -O1 -g -fno-pie -no-pie -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel test/gpu_submit/test_queue.c -o "$work/queue"
"$work/queue"
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel test/gpu_submit/test_phase_stats.c -o "$work/phases"
"$work/phases"
python3 test/gpu_submit/test_perf_json.py
python3 test/gpu_submit/test_irq.py
python3 test/gpu_submit/test_worker_abi.py
python3 test/gpu_submit/test_bo_capacity.py

${CC:-cc} -std=c11 -O1 -g -fno-pie -no-pie -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel test/gpu_submit/test_pipeline.c -o "$work/pipeline"
"$work/pipeline"

python3 test/gpu_submit/test_overflow.py
python3 test/gpu_submit/test_job_stats.py
python3 test/gpu_submit/test_bcl_chain.py
python3 test/gpu_submit/test_pool_arenas.py
