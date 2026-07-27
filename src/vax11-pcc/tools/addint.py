#!/usr/bin/env python3
"""Give every function definition an explicit return type.

A definition is now `name(prototype params)' on its own line followed by `{'.
Where the preceding line already carries a type -- `NODE *' and `char *' are
written that way throughout -- it is left alone.  Everything else defaulted to
int under K&R rules and is written as int, which is a statement of what the
code already does, not a change to it.
"""
import re, sys

DEF = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\((.*)\)\s*$')
KEYWORD = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'else', 'do'}
# a preceding line that is already the return type of this definition
TYPE_LINE = re.compile(r'^\s*(register\s+|static\s+|extern\s+)*'
                       r'(unsigned|struct\s+\w+|union\s+\w+|[A-Za-z_]\w*)\s*\**\s*$')

def main(path):
    lines = open(path).readlines()
    out, i, n = [], 0, 0
    while i < len(lines):
        m = DEF.match(lines[i].rstrip('\n'))
        nextline = lines[i + 1] if i + 1 < len(lines) else ''
        if (m and m.group(1) not in KEYWORD and nextline.strip() == '{'):
            prev = ''
            for k in range(len(out) - 1, -1, -1):
                if out[k].strip():
                    prev = out[k].rstrip('\n'); break
            if not TYPE_LINE.match(prev):
                out.append('int\n'); n += 1
        out.append(lines[i]); i += 1
    open(path, 'w').writelines(out)
    print("%s: %d return types made explicit" % (path, n))

main(sys.argv[1])
