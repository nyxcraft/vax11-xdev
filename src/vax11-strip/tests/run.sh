#!/bin/sh
# vax11-strip regression suite.
here=$(cd "$(dirname "$0")" && pwd)
BIN="$here/../../../bin"
ST="$BIN/vax11-strip" NM="$BIN/vax11-nm" AS="$BIN/vax11-as" DAS="$BIN/vax11-das"
fail=0
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

cat > "$tmp/s.s" <<'EOF'
	.globl	_alpha
	.text
_alpha:	.word	0
	movl	$7,r0
	ret
local:	.word	0
	ret
	.data
	.globl	_shared
_shared: .long	42
EOF
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1
before=$(stat -c%s "$tmp/s.o")

# ---- 1: everything goes, and the file shrinks ---------------------------
cp "$tmp/s.o" "$tmp/a.o"; "$ST" "$tmp/a.o"
n=$("$NM" "$tmp/a.o" 2>/dev/null | wc -l)
after=$(stat -c%s "$tmp/a.o")
{ [ "$n" = 0 ] && [ "$after" -lt "$before" ]; } \
	&& ok strip "symbols gone, $before -> $after bytes" \
	|| bad strip "$n symbols left, $before -> $after bytes"

# ---- 2: the header must AGREE with the file ------------------------------
# This is the failure that matters: a stripped file whose a_syms still claims
# the old size sends every reader past the end.  Checked by decoding the header
# here and requiring a_syms, a_trsize and a_drsize to be zero AND the file to
# be exactly text+data long.
python3 - "$tmp/a.o" <<'PY' && ok header "a_syms/a_trsize/a_drsize zeroed, size exact" || bad header "header disagrees with the file"
import struct, sys, os
d = open(sys.argv[1], 'rb').read()
mag, text, data, bss, syms, entry, tr, dr = struct.unpack_from('<IIIIIIII', d, 0)
assert mag in (0o407, 0o410, 0o413), oct(mag)
assert syms == 0 and tr == 0 and dr == 0, (syms, tr, dr)
want = (1024 if mag == 0o413 else 32) + text + data
assert len(d) == want, (len(d), want)
PY

# ---- 3: the text is untouched -------------------------------------------
# Compared through the disassembler, so a shifted or truncated text shows up as
# different CODE rather than as a different byte count.  Only the instruction
# lines are compared: das also prints a symbol count and labels addresses from
# the symbol table, and both of those are supposed to change -- that is what
# stripping is.  Comparing the whole output would fail on success.
"$DAS" "$tmp/s.o" 2>/dev/null | grep -E '^\s+[0-9a-f]{8}:' > "$tmp/before.txt"
"$DAS" "$tmp/a.o" 2>/dev/null | grep -E '^\s+[0-9a-f]{8}:' > "$tmp/after.txt"
if cmp -s "$tmp/before.txt" "$tmp/after.txt" && [ -s "$tmp/before.txt" ]; then
	ok text "every instruction identical; only the labels went"
else
	bad text "the disassembled text changed"
fi

# ---- 4: -x keeps the globals and drops the locals ------------------------
cp "$tmp/s.o" "$tmp/b.o"; "$ST" -x "$tmp/b.o"
got=$("$NM" "$tmp/b.o" | tr -s ' ' | awk '{print $NF}' | tr '\n' ' ')
[ "$got" = "_alpha _shared " ] \
	&& ok keepglobals "-x kept the globals, dropped the local" || bad keepglobals "[$got]"

# ---- 5: the rebuilt string table is self-consistent ----------------------
# -x rewrites the table, so every surviving entry's index has to be renumbered.
# An entry still pointing into the OLD table usually lands on a valid string,
# just the wrong one, so this checks the names came out right rather than that
# they merely came out.
python3 - "$tmp/b.o" <<'PY' && ok strtab "indices renumbered into the rebuilt table" || bad strtab "the string table is inconsistent"
import struct, sys
d = open(sys.argv[1], 'rb').read()
mag, text, data, bss, syms, entry, tr, dr = struct.unpack_from('<IIIIIIII', d, 0)
symoff = (1024 if mag == 0o413 else 32) + text + data
stroff = symoff + syms
strsz = struct.unpack_from('<I', d, stroff)[0]
assert stroff + strsz == len(d), (stroff, strsz, len(d))
names = []
for i in range(syms // 12):
    strx = struct.unpack_from('<I', d, symoff + i*12)[0]
    assert 4 <= strx < strsz, strx
    names.append(d[stroff+strx:d.index(b'\0', stroff+strx)].decode())
assert sorted(names) == ['_alpha', '_shared'], names
PY

# ---- 6: System III objects strip too ------------------------------------
# Its entries carry the name inside them, so there is no table to renumber --
# a different path through the same code.
python3 "$here/mksys3.py" "$tmp/sys3.o"
"$ST" "$tmp/sys3.o"
n=$("$NM" "$tmp/sys3.o" 2>/dev/null | wc -l)
[ "$n" = 0 ] && ok sys3 "the inline-name personality strips as well" || bad sys3 "$n symbols left"

# ---- 7: stripping twice is harmless -------------------------------------
cp "$tmp/a.o" "$tmp/c.o"; "$ST" "$tmp/c.o"
cmp -s "$tmp/a.o" "$tmp/c.o" && ok twice "an already-stripped file is left alone" \
			     || bad twice "the file changed on a second strip"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit $fail
