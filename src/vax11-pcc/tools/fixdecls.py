#!/usr/bin/env python3
"""Retire K&R declarations: `extern foo();' and `private int foo();'.

Two fates.  If protos.h already declares the name, the old line is DELETED --
keeping it would be a second, weaker declaration of the same function, and the
weaker one is the kind that lets a pointer argument through as an int.

If it does not -- statics, which protos.h deliberately omits -- the line is
replaced by the real prototype, read from the definition in the same file.
"""
import re, sys, os

DECL = re.compile(r'^(\s*)((?:extern|private|static)\s+)?'
                  r'([A-Za-z_][A-Za-z0-9_ \t*]*?)\s*'
                  r'([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*\)\s*;\s*$')
DEF = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\((.*)\)\s*$')

protos = open(sys.argv[1]).read()

def defs_in(path):
    lines = open(path).readlines()
    out = {}
    for i, line in enumerate(lines):
        m = DEF.match(line.rstrip('\n'))
        if m and i + 1 < len(lines) and lines[i + 1].strip() == '{':
            out[m.group(1)] = m.group(2).strip() or 'void'
    return out

for path in sys.argv[2:]:
    here = defs_in(path)
    lines = open(path).readlines()
    out, ndel, nfix = [], 0, 0
    for line in lines:
        m = DECL.match(line.rstrip('\n'))
        if not m:
            out.append(line); continue
        indent, storage, rtype, name = m.group(1), m.group(2) or '', m.group(3), m.group(4)
        if re.search(r'[^A-Za-z0-9_]%s\s*\(' % re.escape(name), protos):
            ndel += 1                      # protos.h says it better
            continue
        if name in here:
            out.append('%s%s%s %s(%s);\n' % (indent, storage, rtype.strip(), name, here[name]))
            nfix += 1
        else:
            out.append(line)               # nothing to transcribe from
    open(path, 'w').writelines(out)
    if ndel or nfix:
        print("%-16s %d deleted, %d given real prototypes" % (path, ndel, nfix))
