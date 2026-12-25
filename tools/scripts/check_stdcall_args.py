#!/usr/bin/env python3
"""Compare each stdcall shim's argument count (STDCALL(dll, name, N)) with the pushes the game makes at its call
sites. A shim that pops the wrong number shifts the guest esp: the caller then restores the wrong saved registers
and crashes later (FEAR 1: SendMessageTimeoutA declared 8, real 7). Heuristic: count the pushes clustered right
before each `call [iat]` / `call reg` (reg loaded from the IAT), stopping at calls, pops, esp arithmetic and labels.
Usage: check_stdcall_args.py [repo]
"""
import collections, glob, re, sys
root = sys.argv[1] if len(sys.argv) > 1 else '.'
nargs = {}
for f in glob.glob(root + '/shims/**/*.*', recursive=True):
    if not f.endswith(('.cpp', '.inc', '.h')): continue
    for m in re.finditer(r'\bSTDCALL\((\w+),\s*(\w+),\s*(\d+)\)', open(f, encoding='utf-8', errors='ignore').read()):
        nargs[f'imp_{m.group(1)}_{m.group(2)}'] = int(m.group(3))
imp_re = re.compile(r'\{0x([0-9A-F]+)u, "([^"]+)", "([^"]*)", (\d+), (imp_\w+)\}')
line_re = re.compile(r'/\* ([0-9A-F]{8}): (.*?) \*/|^(L_[0-9A-F]{8}):;|^void (f_[0-9A-F]{8})\(')
stats = collections.defaultdict(collections.Counter)
examples = {}
for gen in [root + '/generated'] + sorted(glob.glob(root + '/generated-modules/*')):
    imports = {}
    for f in glob.glob(gen + '/src/imports.c'):
        for m in imp_re.finditer(open(f, encoding='utf-8').read()):
            imports[int(m.group(1), 16)] = (m.group(5), f'{m.group(2)}!{m.group(3)}')
    for f in sorted(glob.glob(gen + '/src/gen_*.c')):
        insns = []
        for line in open(f, encoding='utf-8', errors='ignore'):
            m = line_re.search(line)
            if not m: continue
            if m.group(1): insns.append((m.group(1), m.group(2)))
            else: insns.append((None, 'BOUNDARY'))
        regload = {}
        for i, (addr, text) in enumerate(insns):
            if addr is None:
                regload.clear(); continue
            m = re.match(r'mov (e[a-d]x|e[sd]i|ebp), \[0x([0-9A-F]{8})\]$', text)
            if m:
                regload[m.group(1)] = int(m.group(2), 16); continue
            m = re.match(r'mov (e[a-d]x|e[sd]i|ebp), ', text) or re.match(r'pop (e[a-d]x|e[sd]i|ebp)', text)
            if m: regload.pop(m.group(1), None)
            slot = None
            m = re.match(r'call \[0x([0-9A-F]{8})\]$', text)
            if m: slot = int(m.group(1), 16)
            m2 = re.match(r'call (e[a-d]x|e[sd]i|ebp)$', text)
            if m2 and m2.group(1) in regload: slot = regload[m2.group(1)]
            if slot is None or slot not in imports: continue
            sym, name = imports[slot]
            if sym not in nargs: continue
            pushes = 0
            for j in range(i - 1, max(-1, i - 40), -1):
                a2, t2 = insns[j]
                if a2 is None or t2.startswith(('call', 'pop', 'ret', 'jmp', 'add esp', 'sub esp', 'leave')): break
                if t2.startswith('push'): pushes += 1
            stats[(sym, name)][pushes] += 1
            examples.setdefault((sym, name, pushes), addr)
bad = 0
for (sym, name), cnt in sorted(stats.items()):
    want = nargs[sym]
    if cnt.get(want, 0) == 0 or (cnt.most_common(1)[0][0] != want):
        bad += 1
        dist = ', '.join(f'{k} pushes x{v} (e.g. {examples[(sym, name, k)]})' for k, v in sorted(cnt.items()))
        print(f'{name:45} shim pops {want}: {dist}')
print(f'{len(stats)} stdcall shims checked, {bad} suspicious')
