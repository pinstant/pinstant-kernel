#!/usr/bin/env python3
"""Native host checks for storage transaction foundations. No live device I/O."""
import pathlib
import subprocess
import tempfile
import shutil
import os
import shlex
ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = shlex.split(os.environ.get('CC', 'clang'))
EXTRA = shlex.split(os.environ.get('STORAGE_TEST_CFLAGS', ''))
with tempfile.TemporaryDirectory(prefix='pinstant-storage-') as tmp:
    work = pathlib.Path(tmp)
    for test, source in [('test_transaction', 'sdmigrate'), ('test_blkq', 'blkq')]:
        exe = work / (test + '.exe')
        subprocess.run([*CC, *EXTRA, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-D_CRT_SECURE_NO_WARNINGS', '-I', str(ROOT / 'src/kernel'),
                        str(ROOT / 'test/storage_migration_host' / (test + '.c')),
                        str(ROOT / 'src/kernel' / (source + '.c')), '-o', str(exe)], check=True)
        subprocess.run([str(exe), str(work)], check=True)
    k = work / 'k'; k.mkdir()
    for name in ['emmc2.c', 'emmc2.h']:
        shutil.copyfile(ROOT / 'src/kernel' / name, k / name)
    (k / 'kernel.h').write_text('''#include <stdint.h>
#include <stddef.h>
extern uint64_t host_ticks;
static inline uint64_t read_cntpct(void) { return host_ticks; }
static inline uint32_t read_cntfrq(void) { return 1000000; }
''')
    (k / 'io.h').write_text('#define PERIPHERAL_BASE 0u\n')
    (k / 'dbg.h').write_text('')
    (k / 'mb.h').write_text('''#include <stdint.h>
static uint32_t mbox[64];
#define MBOX_REQUEST 0
#define MBOX_TAG_LAST 0
#define MBOX_CH_PROP 8
static inline int mbox_call(int channel) { (void)channel; return 1; }
static inline uint32_t mbox_get_clock(int id) { (void)id; return 100000000; }
static inline int mbox_set_clock(int id, uint32_t hz) { (void)id; (void)hz; return 0; }
''')
    exe = work / 'emmc_async.exe'
    subprocess.run([*CC, *EXTRA, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-function', '-D_CRT_SECURE_NO_WARNINGS', '-I', str(work),
                    str(ROOT / 'test/storage_migration_host/test_emmc_async.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    exe = work / 'fatfs.exe'
    subprocess.run([*CC, *EXTRA, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-D_CRT_SECURE_NO_WARNINGS', '-DSTORAGE_HOST', '-DSDMIGRATE_SYS_SECTORS=131072', '-DSDMIGRATE_SYS_CLUSTER=512', '-DSDMIGRATE_DATA_CLUSTER=512', '-DSDMIGRATE_MIN_GAMES_SECTORS=32768', '-I', str(ROOT / 'src/kernel'), '-I', str(ROOT / 'src/fatfs'), str(ROOT / 'test/storage_migration_host/test_fatfs.c'), *[str(ROOT / 'src' / p) for p in ['kernel/sdmigrate.c', 'kernel/sdmigrate_fatfs.c', 'kernel/sdpart.c', 'fatfs/ff.c', 'fatfs/ffunicode.c']], '-o', str(exe)], check=True)
    subprocess.run([str(exe), str(work)], check=True)
