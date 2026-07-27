#!/usr/bin/env python3
"""Convert K&R function definitions to prototypes, conservatively.

Only touches a definition it fully understands: the parameter names in the
header must all be declared in the lines before the opening brace, and each
declarator must be one it can rewrite.  Anything else is left exactly as it
was and reported, so the residue is visible rather than silently mangled.

The declaration order in the ORIGINAL header is what the prototype must use --
K&R lets the declarations appear in any order, and getting that wrong compiles
fine and passes arguments in the wrong slots.
"""
import re, sys

DEF = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*([A-Za-z0-9_,\s]*?)\s*\)\s*$')
DEF_SAME = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*([A-Za-z0-9_,\s]*?)\s*\)\s*(.*?)\{\s*$')

def split_decl(text):
    """`register char *a, *b;` -> [('register char', '*a'), ('register char', '*b')]"""
    out = []
    for decl in [d.strip() for d in text.split(';') if d.strip()]:
        m = re.match(r'^((?:register\s+|unsigned\s+|struct\s+\w+\s*|union\s+\w+\s*|'
                     r'const\s+|static\s+|short\s+|long\s+|signed\s+)*'
                     r'(?:[A-Za-z_][A-Za-z0-9_]*)?)\s*(.*)$', decl)
        if not m:
            return None
        base, rest = m.group(1).strip(), m.group(2).strip()
        if not base:
            return None
        depth, cur, items = 0, '', []
        for ch in rest:
            if ch == '(': depth += 1
            elif ch == ')': depth -= 1
            if ch == ',' and depth == 0:
                items.append(cur.strip()); cur = ''
            else:
                cur += ch
        if cur.strip():
            items.append(cur.strip())
        for it in items:
            out.append((base, it))
    return out

def name_of(declarator):
    """The identifier being declared, in any declarator shape here.

    `(*f)()' is the one that matters: a function-pointer parameter.  A pattern
    that only looks for a name before `[' or `(' or at end-of-string misses it
    entirely, the parameter falls through to the implicit-int default, and
    `int (*f)()' silently becomes `int f' -- which compiles, and calls through
    an integer.
    """
    m = re.search(r'\(\s*\*+\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)', declarator)  # (*f)() or (*a)[N]
    if m:
        return m.group(1)
    m = re.search(r'([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[|\()', declarator) \
        or re.search(r'([A-Za-z_][A-Za-z0-9_]*)\s*$', declarator)
    return m.group(1) if m else None

def convert(lines):
    out, i, done, skipped = [], 0, 0, []
    while i < len(lines):
        line = lines[i].rstrip('\n')
        m = DEF.match(line) or DEF_SAME.match(line)
        if not m or m.group(1) in ('if', 'for', 'while', 'switch', 'return', 'sizeof'):
            out.append(lines[i]); i += 1; continue
        fname, params = m.group(1), m.group(2)

        # Already a prototype: `f(void)' or anything with a type in it.  The
        # converter is run more than once as files are worked through, and
        # without this it reads `void' as a parameter NAME and produces
        # `f(int void)'.  Idempotence is not optional for a tool like this.
        # A space BETWEEN parameters (`p, n') is K&R; a space WITHIN one
        # (`int n') is a type, so the definition is already converted.
        if (params.strip() == 'void' or '*' in params
                or any(' ' in q.strip() for q in params.split(','))):
            out.append(lines[i]); i += 1; continue

        pnames = [p.strip() for p in params.split(',') if p.strip()]
        # gather the declaration text up to the opening brace
        if m.re is DEF_SAME:
            # The brace is on THIS line, so the body starts at i+1 and j must
            # be i -- the loop below advances to j+1.  Setting j = i+1 here
            # swallows the first line of the body, which compiles whenever that
            # line happens to be a declaration and fails confusingly when it is
            # not.
            decls, j = m.group(3), i
        else:
            decls, j = '', i + 1
            while j < len(lines) and '{' not in lines[j]:
                decls += ' ' + lines[j].strip(); j += 1
            if j >= len(lines):
                out.append(lines[i]); i += 1; continue
            head, _, tail = lines[j].partition('{')
            decls += ' ' + head.strip()
            if tail.strip():
                skipped.append((fname, 'code after brace')); out.append(lines[i]); i += 1; continue
        if not pnames:
            out.append('%s(void)\n' % fname); out.append('{\n'); i = j + 1; done += 1; continue
        parsed = split_decl(decls)
        if parsed is None:
            skipped.append((fname, 'declaration not understood')); out.append(lines[i]); i += 1; continue
        # `register alignment, *poff;' is a storage class with NO type: both
        # declarators are implicit int.  The base parser cannot tell that from
        # `register OFFSZ *poff', so when the word it took for a type turns out
        # to be one of the parameters, the reading is wrong -- refuse rather
        # than emit `register alignment *poff', which is a different function.
        untyped = [b for b, _ in parsed
                   if b.split() and b.split()[-1] in pnames]

        if untyped:
            skipped.append((fname, 'storage class without a type: %r' % untyped[0]))
            out.append(lines[i]); i += 1; continue

        table = {}
        for base, decl in parsed:
            n = name_of(decl)
            if n: table[n] = (base, decl)
        # A parameter with no declaration is an int -- that is the K&R rule,
        # not a guess, and it is how most of these are written.  Only a
        # DECLARED name that is not a parameter means something was misread.
        for p_ in pnames:
            table.setdefault(p_, ('int', p_))

        if set(table) != set(pnames):
            skipped.append((fname, 'params %s vs declared %s' % (pnames, sorted(table))))
            out.append(lines[i]); i += 1; continue
        args = ', '.join('%s %s' % table[p] for p in pnames)   # ORIGINAL order
        out.append('%s(%s)\n' % (fname, args))
        out.append('{\n')
        i = j + 1; done += 1
    return out, done, skipped

path = sys.argv[1]
src = open(path).readlines()
new, done, skipped = convert(src)
open(path, 'w').writelines(new)
print("%s: converted %d" % (path, done))
for f, why in skipped:
    print("    left alone: %-16s %s" % (f, why))
