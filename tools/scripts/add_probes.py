#!/usr/bin/env python3
"""Insert breadcrumb probes into lifted C (diagnostics): before the instruction comment `/* ADDR: ... */` add
`recomp_probe(c, 0xADDR);` which logs the guest registers synchronously. Idempotent; prints what it patched.
Usage: add_probes.py <generated dir> ADDR [ADDR ...]      (re-lifting removes the probes)
"""
import glob, re, sys
gen, addrs = sys.argv[1], [a.upper().rjust(8, '0') for a in sys.argv[2:]]
decl = 'void recomp_probe(X86* c, uint32_t addr);\n'
for f in sorted(glob.glob(gen + '/src/gen_*.c')):
    t = open(f, encoding='utf-8').read()
    changed = False
    for a in addrs:
        anchor = f'    /* {a}: '
        probe = f'    recomp_probe(c, 0x{a}u);\n'
        i = t.find(anchor)
        if i < 0 or t[max(0, i - len(probe)):i] == probe:
            continue
        t = t[:i] + probe + t[i:]
        changed = True
        print(f'{f}: probe at {a}')
    if changed:
        if decl not in t:
            j = t.find('\n', t.find('#include "funcs.h"')) + 1
            t = t[:j] + decl + t[j:]
        open(f, 'w', encoding='utf-8', newline='\n').write(t)
