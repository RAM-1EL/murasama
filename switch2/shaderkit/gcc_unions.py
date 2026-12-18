#!/usr/bin/env python3
"""XenosRecomp's shader_recompiler.cpp for GCC (devkitA64 has no clang): a copy, the original is not changed.

It reads instruction words through local anonymous unions holding anonymous structs (MSVC/clang with -fms-extensions);
GCC refuses an anonymous struct that is not inside a named type. Each such union gets a type and a variable name, and
its members are macros for the variable's members until the end of the enclosing block, so every access still goes
through the union (as type punning through a union must, for GCC).

    gcc_unions.py <shader_recompiler.cpp> <out.cpp>
"""
import re
import sys

src, dst = sys.argv[1:3]
lines = open(src, encoding='utf-8').read().split('\n')


def braces(line):
    """Opened minus closed braces of a line, outside string and character literals and // comments."""
    n, i, q = 0, 0, None
    while i < len(line):
        c = line[i]
        if q:
            if c == '\\':
                i += 1
            elif c == q:
                q = None
        elif c in '"\'':
            q = c
        elif line.startswith('//', i):
            break
        elif c == '{':
            n += 1
        elif c == '}':
            n -= 1
        i += 1
    return n


def close_of(start):
    """The line closing the block whose '{' is on line start."""
    d = 0
    for k in range(start, len(lines)):
        d += braces(lines[k])
        if k > start and d <= 0 or k == start and d == 0 and '{' in lines[k] and '}' in lines[k]:
            return k
    raise SystemExit('gcc_unions: unbalanced braces')


count = 0
i = 0
while i < len(lines) - 1:
    if lines[i].strip() == 'union' and lines[i + 1].strip() == '{':
        close = close_of(i + 1)
        body = lines[i + 2:close]
        if not any(l.strip() == 'struct' for l in body):
            i += 1
            continue
        names = re.findall(r'\b(\w+)(?:\[\d+\])?;', '\n'.join(body))
        # The enclosing block: the nearest line above with an unclosed '{'.
        depth, j = 0, i - 1
        while j >= 0:
            depth += braces(lines[j])
            if depth > 0:
                break
            j -= 1
        end = close_of(j)
        count += 1
        var = f'skUnion{count}'
        indent = lines[i][:len(lines[i]) - len(lines[i].lstrip())]
        assert lines[close].strip() == '};', lines[close]
        lines[i] = f'{indent}union SkUnion{count}'
        lines[close] = f'{indent}}} {var};'
        # An outer union of the same function may use the same names: saved before, put back after.
        lines[end:end] = [x for n in names for x in (f'#undef {n}', f'#pragma pop_macro("{n}")')]
        lines[close + 1:close + 1] = [f'#define {n} {var}.{n}' for n in names]
        lines[i:i] = [x for n in names for x in (f'#pragma push_macro("{n}")', f'#undef {n}')]
        i = close + 1 + 2 * len(names)
    i += 1
open(dst, 'w', encoding='utf-8').write('\n'.join(lines))
print(f'gcc_unions: {count} unions named', file=sys.stderr)
