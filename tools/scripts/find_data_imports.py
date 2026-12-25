#!/usr/bin/env python3
"""Find imports that lifted code reads as DATA (mov reg,[iat] then dereference) instead of calling.

Every IAT slot holds a dispatch key (no real memory behind it), so `mov eax,[iat]; mov eax,[eax]` faults silently on
hardware. Such imports need a real guest cell (runtime/src/loader.cpp data_import_value). FEAR 2 had _adjust_fdiv,
__argc/__argv and _acmdln. Usage: find_data_imports.py [repo]
"""
import glob, re, sys, collections
root = sys.argv[1] if len(sys.argv) > 1 else '.'
imp_re = re.compile(r'\{0x([0-9A-F]+)u, "([^"]+)", "([^"]*)", (\d+), (imp_\w+)\}')
cmt_re = re.compile(r'/\* ([0-9A-F]{8}): (.*?) \*/')
for gen in [root + '/generated'] + sorted(glob.glob(root + '/generated-modules/*')):
    imports = {}
    for f in glob.glob(gen + '/src/imports.c'):
        for m in imp_re.finditer(open(f, encoding='utf-8').read()):
            imports[int(m.group(1), 16)] = (m.group(2), m.group(3) or '#' + m.group(4))
    if not imports: continue
    hits = collections.defaultdict(list)
    for f in sorted(glob.glob(gen + '/src/gen_*.c')):
        insns = cmt_re.findall(open(f, encoding='utf-8', errors='ignore').read())
        for i, (addr, text) in enumerate(insns):
            m = re.match(r'mov (e[a-d]x|e[sd]i|ebp), \[0x([0-9A-F]{8})\]$', text)
            if not m: continue
            slot = int(m.group(2), 16)
            if slot not in imports: continue
            reg = m.group(1)
            follow = [t for _, t in insns[i + 1:i + 6]]
            called = any(re.search(r'\bcall %s\b' % reg, t) for t in follow)
            deref = any(re.search(r'\[%s(\+[^\]]*)?\]' % reg, t) for t in follow)
            if deref and not called:
                hits[slot].append((addr, text, follow[:3]))
    name = __import__('os').path.basename(gen.rstrip('/'))
    for slot, uses in sorted(hits.items()):
        dll, fn = imports[slot]
        print(f'{name:18} {dll}!{fn}  ({len(uses)} site(s)), e.g. {uses[0][0]}: {uses[0][1]} ; {" ; ".join(uses[0][2])}')
