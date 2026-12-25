#!/usr/bin/env python3
"""Insert entry hooks into lifted C: at the start of `f_ADDR` add `if (HOOK(c)) return;` so the host can answer a
function that the game calls DIRECTLY (dispatch overrides only catch indirect calls). Idempotent; prints what it
patched. Re-lifting removes the hooks: run this again afterwards (the build does not).

Usage: add_entry_hooks.py <generated module dir> ADDR=HOOK [ADDR=HOOK ...]

FEAR 1 (GameClient):
  add_entry_hooks.py generated-modules/gameclient 1030A7C0=fear1_cmd_value_hook
    CBindMgr::GetExtremalCommandValue(commandId): the player's look/move code reads the analog Yaw (23) / Pitch (22)
    / Forward (2) / Strafe (5) commands through it; the hook supplies the Switch sticks so FEAR's own console gamepad
    model (GPadAim*: curve, edge acceleration, sensitivity, zoom scaling) turns the camera (shims/input/native_pad.cpp).
"""
import glob, sys

gen = sys.argv[1]
pairs = [a.split('=', 1) for a in sys.argv[2:]]
for f in sorted(glob.glob(gen + '/src/gen_*.c')):
    t = open(f, encoding='utf-8').read()
    changed = False
    for addr, hook in pairs:
        addr = addr.upper().rjust(8, '0')
        head = f'void f_{addr}(X86* c) {{\n'
        call = f'    if ({hook}(c)) return;\n'
        i = t.find(head)
        if i < 0:
            continue
        j = i + len(head)
        if t[j:j + len(call)] == call:
            continue
        t = t[:j] + call + t[j:]
        decl = f'int {hook}(X86* c);\n'
        if decl not in t:
            k = t.find('\n', t.find('#include "funcs.h"')) + 1
            t = t[:k] + decl + t[k:]
        changed = True
        print(f'{f}: entry hook {hook} in f_{addr}')
    if changed:
        open(f, 'w', encoding='utf-8', newline='\n').write(t)
