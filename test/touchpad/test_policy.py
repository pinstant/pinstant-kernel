"""Run the production foreground touch-policy cache with loader/storage stubs."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'src/kernel/touchpad.c').read_text()
start = source.index('static uint32_t front_touch_policy;')
end = source.index('static void deliver(', start)
pre = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { char touchpad[8]; } game_info_t;
static const char *front;
static uint32_t generation;
static int lookups, takes, failed;
static int loader_front(const char **id) { *id=front; return front ? 0 : -1; }
static uint32_t games_generation(void) { return generation; }
static int games_find(const char *id) { assert(*id); lookups++; return 0; }
static int games_internal(int i, game_info_t *out, int a, int b, int c) {
 (void)i;(void)a;(void)b;(void)c;
 snprintf(out->touchpad,sizeof out->touchpad,"%s",takes ? "app" : "mouse"); return failed;
}
'''
post = r'''
int main(void) {
 touchpad_foreground_frame(); assert(!front_takes_touch() && !lookups);
 front="game"; takes=1; touchpad_foreground_frame();
 assert(front_takes_touch() && lookups==1);
 for(int i=0;i<10000;i++) assert(front_takes_touch());
 assert(lookups==1); /* Bluetooth-side read never enters loader/storage. */
 touchpad_foreground_frame(); assert(lookups==1);
 takes=0; generation++; touchpad_foreground_frame();
 assert(!front_takes_touch() && lookups==2);
 takes=1; failed=1; generation++; touchpad_foreground_frame();
 assert(!front_takes_touch());
 failed=0; front="other"; touchpad_foreground_frame(); assert(front_takes_touch());
 front=0; touchpad_foreground_frame(); assert(!front_takes_touch());
 puts("touch policy: foreground changes, metadata invalidation, failure and lock-free reads passed");
}
'''
with tempfile.TemporaryDirectory(prefix='touch-policy-') as folder:
    c = Path(folder) / 'test.c'
    exe = Path(folder) / 'test.exe'
    c.write_text(pre + source[start:end] + post)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
