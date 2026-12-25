#!/usr/bin/env python3
"""FEAR 1 repo: rename FEAR 2 names to FEAR 1 inside C/C++ string literals only.

    rename_fear_strings.py [--apply] [repo root]

Without --apply it prints every literal it would change, every FEAR 2 name left in a
literal that no rule covers, and FEAR 1 style names found in plain code (outside
literals and comments) so an earlier careless pass can be spotted. Comments,
identifiers, macros and #include lines are never touched.
"""
import bisect
import os
import re
import sys

EXTS = ('.c', '.cc', '.cpp', '.h', '.hpp', '.inc', '.mm', '.m')
DIRS = ('runtime', 'shims', 'platform', 'tests')

# Applied in order to the source text between the quotes (escapes as written).
RULES = [
    # FEAR 1 reads settings.cfg from its user folder (C:\Users\Public\Documents\Monolith Productions\FEAR).
    (re.compile(r'/C/Users/Player/Documents/WBGames/FEAR2/settings\.cfg'),
     '/C/Users/Public/Documents/Monolith Productions/FEAR/settings.cfg'),
    (re.compile(r'not available for FEAR2 yet'), 'not available for FEAR 1 yet'),
    (re.compile(r'FEAR 2 DX11 graphics test'), 'F.E.A.R. graphics test'),
    (re.compile(r'Copy the \\"FEAR 2\\" game folder'), 'Copy your F.E.A.R. game folder'),
    (re.compile(r'FEAR2_'), 'FEAR1_'),
    (re.compile(r'FEAR2Data'), 'FEAR1Data'),
    (re.compile(r'Fear2Recomp'), 'Fear1Recomp'),
    (re.compile(r'fear2_data'), 'fear1_data'),
    (re.compile(r'fear2([.\-])'), r'fear1\1'),
    (re.compile(r'^fear2$'), 'fear1'),
    (re.compile(r'FEAR 2\.'), 'F.E.A.R.'),
    (re.compile(r'FEAR 2'), 'F.E.A.R.'),
    (re.compile(r'\bFEAR2\b'), 'FEAR 1'),
    (re.compile(r'\bFear2\b'), 'Fear1'),
]
# tests/: environment keys only. Their path fixtures (save mapping, checkpoint paths) are updated by hand.
TEST_RULES = [r for r in RULES if r[0].pattern == 'FEAR2_']
LEFT = re.compile(r'fear ?2|fear-2', re.I)
DAMAGE = re.compile(r'FEAR1_|fear1[._-]|F\.E\.A\.R\.|Fear1Recomp|FEAR1Data')


def spans(src):
    """(kind, start, end): 'str' = body of a string literal, 'com' = comment, 'code' = the rest."""
    out, i, n, code = [], 0, len(src), 0

    def emit(kind, a, b, nxt):
        nonlocal code
        if a > code:
            out.append(('code', code, a))
        out.append((kind, a, b))
        code = nxt

    while i < n:
        c = src[i]
        if c == '#' and src[src.rfind('\n', 0, i) + 1:i].strip() == '' and \
                re.match(r'#\s*include\b', src[i:i + 40]):
            j = src.find('\n', i)
            i = n if j < 0 else j
            continue
        if src.startswith('//', i):
            j = src.find('\n', i)
            j = n if j < 0 else j
            emit('com', i, j, j)
            i = j
            continue
        if src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            emit('com', i, j, j)
            i = j
            continue
        if c.isalpha() or c == '_':
            j = i
            while j < n and (src[j].isalnum() or src[j] == '_'):
                j += 1
            if j < n and src[j] == '"' and src[i:j] in ('R', 'LR', 'uR', 'UR', 'u8R'):
                k = src.find('(', j)
                delim = src[j + 1:k]
                end = src.find(')' + delim + '"', k)
                end = n if end < 0 else end
                emit('str', k + 1, end, end)
                i = end + len(delim) + 2
                continue
            i = j
            continue
        if c.isdigit() or (c == '.' and i + 1 < n and src[i + 1].isdigit()):
            j = i + 1
            while j < n and (src[j].isalnum() or src[j] in "._'" or
                             (src[j] in '+-' and src[j - 1] in 'eEpP')):
                j += 1
            i = j
            continue
        if c in '"\'':
            j = i + 1
            while j < n and src[j] != c and src[j] != '\n':
                j += 2 if src[j] == '\\' else 1
            if c == '"' and not re.search(r'__has_include\s*\(\s*$', src[max(0, i - 40):i]):
                emit('str', i + 1, min(j, n), min(j, n))
            i = j + 1
            continue
        i += 1
    if code < n:
        out.append(('code', code, n))
    return out


def rename(body, rules):
    new = body
    for pat, rep in rules:
        new = pat.sub(rep, new)
    return new


def main():
    args = [a for a in sys.argv[1:] if a != '--apply']
    apply = '--apply' in sys.argv[1:]
    root = args[0] if args else '.'
    changed_files = changes = 0
    for d in DIRS:
        for dirpath, _, names in os.walk(os.path.join(root, d)):
            for name in sorted(names):
                if not name.endswith(EXTS):
                    continue
                path = os.path.join(dirpath, name)
                with open(path, encoding='utf-8', errors='surrogateescape', newline='') as f:
                    src = f.read()
                lines = [m.start() for m in re.finditer('\n', src)]
                line_of = lambda pos: bisect.bisect_right(lines, pos - 1) + 1
                rel = os.path.relpath(path, root).replace('\\', '/')
                rules = TEST_RULES if rel.startswith('tests/') else RULES
                edits = []
                for kind, a, b in spans(src):
                    text = src[a:b]
                    if kind == 'str':
                        new = rename(text, rules)
                        if new != text:
                            edits.append((a, b, new))
                            print(f'{rel}:{line_of(a)}: "{text}" -> "{new}"')
                        if LEFT.search(new):
                            print(f'LEFT {rel}:{line_of(a)}: "{new}"')
                    elif kind == 'code':
                        for m in DAMAGE.finditer(text):
                            p = a + m.start()
                            ls = src.rfind('\n', 0, p) + 1
                            le = src.find('\n', p)
                            print(f'CODE {rel}:{line_of(p)}: {src[ls:le if le >= 0 else len(src)].strip()}')
                if edits:
                    changed_files += 1
                    changes += len(edits)
                    if apply:
                        for a, b, new in reversed(edits):
                            src = src[:a] + new + src[b:]
                        with open(path, 'w', encoding='utf-8', errors='surrogateescape', newline='') as f:
                            f.write(src)
    print(f'{changes} literal(s) in {changed_files} file(s) {"renamed" if apply else "would change"}')


if __name__ == '__main__':
    main()
