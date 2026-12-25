import re,glob,collections,sys
stubs={}
for f in glob.glob('generated/src/imports.c')+glob.glob('generated-modules/*/src/imports.c'):
    f=f.replace(chr(92),'/'); mod=f.split('/')[1] if 'modules' in f else 'exe'
    for m in re.finditer(r'void (imp_\w+)\(X86\* c\) \{ recomp_missing_import\(c, "([^"]+)", "([^"]*)", (\d+)',open(f).read()):
        stubs.setdefault(m.group(1),(m.group(2),m.group(3),set()))[2].add(mod)
defined=set()
for f in glob.glob('shims/**/*.cpp',recursive=True)+glob.glob('shims/**/*.inc',recursive=True)+glob.glob('shims/**/*.h',recursive=True)+glob.glob('runtime/src/*.cpp')+glob.glob('platform/**/*.cpp',recursive=True):
    t=open(f,encoding='utf-8',errors='ignore').read()
    for m in re.finditer(r'\b(STDCALL|CDECL)\((\w+),\s*(\w+)',t): defined.add(f'imp_{m.group(2)}_{m.group(3)}')
    for m in re.finditer(r'\bSTDCALL_ORD\((\w+),\s*(\d+)',t): defined.add(f'imp_{m.group(1)}_ord{m.group(2)}')
    for m in re.finditer(r'\b(imp_\w+)\b',t): defined.add(m.group(1))
miss=collections.defaultdict(list)
for sym,(dll,name,mods) in stubs.items():
    if sym not in defined: miss[dll].append((name,sorted(mods)))
tot=sum(len(v) for v in miss.values())
print('stubs',len(stubs),'missing',tot)
for dll,v in sorted(miss.items(),key=lambda x:-len(x[1])):
    print(f'== {dll} {len(v)}')
    if len(sys.argv)>1 or len(v)<=40:
        for n,m in sorted(v): print('   ',n,','.join(m))

# --- CRT aliasing check: msvcr71/msvcp71 -> msvcr80/msvcp80 ---
if '--crt' in sys.argv:
    for old,new in (('msvcr71','msvcr80'),('msvcp71','msvcp80')):
        have=[];need=[]
        for sym,(dll,name,mods) in stubs.items():
            if dll!=old+'.dll' or sym in defined: continue
            alt=sym.replace('imp_'+old+'_','imp_'+new+'_',1)
            (have if alt in defined else need).append(name)
        print(f'## {old}: {len(have)} aliasable, {len(need)} need new shims')
        for n in sorted(need): print('    ',n)
