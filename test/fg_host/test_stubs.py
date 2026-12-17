#!/usr/bin/env python3
"""The generated stubs against the contract: one stub per slot of the table,
in order, each naming its own slot, and a pointer to each in abi_fg_stubs."""
import re, sys, pathlib
root = pathlib.Path(__file__).resolve().parents[2]
s = (root / 'src/kernel/abi_stubs.S').read_text().replace('\r\n', '\n')
h = (root / 'src/kernel/abi_stubs.h').read_text()
abi = (root / 'src/kernel/abi.c').read_text(encoding='utf-8', errors='replace')
n = int(re.search(r'#define ABI_FG_SLOTS (\d+)', h).group(1))
ext = int(re.search(r'#define\s+ABI_V1_EXT\s+(\d+)', abi).group(1))
base = int(re.search(r'PIN_ABI_SIZE_1_0 == 16 \+ 8 \* (\d+)', abi).group(1))
fails = []
if n != base + ext: fails.append(f'{n} stubs, the table has {base} + {ext} slots')
stubs = re.findall(r'^abi_stub_(\d+):\n    mov x16, #(\d+)\n    b abi_stub_common$', s, flags=re.M)
if [int(a) for a, _ in stubs] != list(range(n)): fails.append('stubs are not 0..n-1 in order')
if any(a != b for a, b in stubs): fails.append('a stub names another slot')
quads = re.findall(r'^    \.quad abi_stub_(\d+)$', s, flags=re.M)
if [int(q) for q in quads] != list(range(n)): fails.append('abi_fg_stubs is not the stubs in table order')
for need in ('bl fg_enter', 'bl fg_leave', 'ldr x17, [x17, x16, lsl #3]', 'blr x17'):
    if need not in s: fails.append(f'the common stub lacks "{need}"')
# the argument registers saved before fg_enter are the ones restored before the call
saved = re.findall(r'stp (\w+), (\w+), \[sp, #(\d+)\]', s.split('bl fg_enter')[0])
restored = re.findall(r'ldp (\w+), (\w+), \[sp, #(\d+)\]', s.split('bl fg_enter')[1].split('blr x17')[0])
if saved != restored or len(saved) != 9: fails.append('saved and restored argument registers differ')
for f in fails: print('FAIL', f)
print(f'abi stubs: {n} slots, one stub each, in table order' if not fails else 'abi stubs: FAILED')
sys.exit(1 if fails else 0)
