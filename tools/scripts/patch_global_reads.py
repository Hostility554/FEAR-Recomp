#!/usr/bin/env python3
"""Route lifted reads of a fixed guest address through a host function: in the generated C, every
`const uint32_t eaN = 0xADDRu;` block's `rd32(eaN)` becomes `FUNC(rd32(eaN))`. Use it when the game rewrites a
variable every frame and only the reader's view should change. Idempotent; prints what it patched. Re-lifting
removes the patches: run this again afterwards (the build does not).

Usage: patch_global_reads.py <generated dir> ADDR=FUNC [ADDR=FUNC ...]

F.E.A.R. 1 (FEAR.exe):
  patch_global_reads.py generated 56D5A4=fear1_soft_shadows
    Light_ShadowBlur (soft shadows). The game sets it every frame from the Advanced Graphics option; the renderer
    reads it at 0x4F9137 / 0x4F915B / 0x516900 / 0x5169D2. Soft shadows render the scene unlit on this port, so
    shims/d3d9/bridge.cpp answers 0 unless FEAR1_SOFT_SHADOWS=1.
"""
import glob
import re
import sys

gen = sys.argv[1]
pairs = [a.split('=', 1) for a in sys.argv[2:]]
for f in sorted(glob.glob(gen + '/src/gen_*.c')):
    t = open(f, encoding='utf-8').read()
    changed = 0
    for addr, func in pairs:
        addr = addr.upper().lstrip('0X').rjust(1, '0')
        # The lookbehind skips reads already wrapped in FUNC, so the script can run twice.
        pat = re.compile(r'(const uint32_t (ea\d+) = 0x0*' + addr + r'u;\n(?:[^\n]*\n){0,2}?[^\n]*?)(?<!' +
                         re.escape(func) + r'\()rd32\(\2\)')

        def sub(m):
            return m.group(1) + f'{func}(rd32({m.group(2)}))'
        t, n = pat.subn(sub, t)
        if n:
            decl = f'uint32_t {func}(uint32_t value);\n'
            if decl not in t:
                k = t.find('\n', t.find('#include "funcs.h"')) + 1
                t = t[:k] + decl + t[k:]
            changed += n
            print(f'{f}: {n} read(s) of 0x{addr} -> {func}')
    if changed:
        open(f, 'w', encoding='utf-8', newline='\n').write(t)
