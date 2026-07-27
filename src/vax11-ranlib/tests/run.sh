#!/bin/sh
# vax11-ranlib regression suite.  The archives and their members are built
# here, from real VAX objects assembled by vax11-as, so the symbols indexed are
# symbols an actual toolchain produced.
here=$(cd "$(dirname "$0")" && pwd)
BIN="$here/../../../bin"
AR="$BIN/vax11-ar" RL="$BIN/vax11-ranlib" AS="$BIN/vax11-as"

# Pin the clock for the whole suite.  ranlib stamps the symbol directory with
# the current time, so two runs that straddle a second boundary differ for a
# reason none of these tests is trying to measure -- which is what made the
# idempotency check fail about one run in three.
SOURCE_DATE_EPOCH=1000000000; export SOURCE_DATE_EPOCH
fail=0
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

ok()  { printf '%-12s ok    %s\n' "$1" "$2"; }
bad() { printf '%-12s FAIL  %s\n' "$1" "$2"; fail=1; }

cat > "$tmp/s1.s" <<'EOF'
	.globl	_alpha
	.globl	_shared
	.text
_alpha:	.word	0
	ret
	.data
_shared: .long	42
EOF
cat > "$tmp/s2.s" <<'EOF'
	.globl	_beta
	.text
_beta:	.word	0
	calls	$0,_alpha
	ret
EOF
(cd "$tmp" && "$AS" -o s1.o s1.s && "$AS" -o s2.o s2.s) || { echo "assembly failed"; exit 1; }

for f in bsd-portable sysv-portable old-vax sysv1 bsd-extended; do
	(cd "$tmp" && "$AR" r -f $f "$f.a" s1.o s2.o)
done

# ---- 1: three definitions, and only three -------------------------------
# _alpha is DEFINED in s1.o and REFERENCED in s2.o.  A reference indexed as a
# definition would make ld pull in a member that cannot satisfy the symbol, so
# the count is the check: 3, not 4.
n=$("$RL" -t "$tmp/bsd-portable.a" | sed 's/.*, \([0-9]*\) symbol.*/\1/')
[ "$n" = 3 ] && ok symbols "3 definitions found; the undefined reference not counted" \
	     || bad symbols "indexed $n symbols, want 3"

# ---- 2: every format gets a directory, and the members survive ----------
for f in bsd-portable sysv-portable old-vax sysv1 bsd-extended; do
	"$RL" "$tmp/$f.a"
	got=$("$AR" t "$tmp/$f.a" | tr '\n' ' ')
	[ "$got" = "s1.o s2.o " ] && ok "$f" "indexed; members intact and directory hidden" \
				  || bad "$f" "lists [$got]"
done

# ---- 3: running it twice changes nothing --------------------------------
# The directory has to be REPLACED, not prepended again.  An accumulating
# ranlib still produces a working archive the first few times, so this is the
# check that catches it.
allsame=yes
for f in bsd-portable sysv-portable old-vax sysv1 bsd-extended; do
	cp "$tmp/$f.a" "$tmp/$f.again"
	"$RL" "$tmp/$f.again"
	cmp -s "$tmp/$f.a" "$tmp/$f.again" || allsame=no
done
[ "$allsame" = yes ] && ok idempotent "a second run reproduces the file byte for byte" \
		     || bad idempotent "the archive changed on a second run"

# ---- 4: the BSD directory really points at the members ------------------
# Decoded here rather than through our own reader, so the check is independent
# of the code that wrote it: byte count, entries, and each offset landing on a
# member header whose name is the one that defines the symbol.
python3 - "$tmp/bsd-portable.a" <<'PY' && ok bsd-layout "offsets land on the defining member's header" || bad bsd-layout "the directory does not decode"
import struct, sys
d = open(sys.argv[1], 'rb').read()
assert d[:8] == b'!<arch>\n'
assert d[8:8+9] == b'__.SYMDEF', d[8:8+16]
size = int(d[8+48:8+58].split()[0])
b = d[68:68+size]
tab = struct.unpack_from('<I', b, 0)[0]
assert tab % 8 == 0 and tab // 8 == 3, tab
strsz = struct.unpack_from('<I', b, 4+tab)[0]
strs = b[8+tab:8+tab+strsz]
want = {'_alpha': 's1.o', '_shared': 's1.o', '_beta': 's2.o'}
for i in range(tab//8):
    strx, off = struct.unpack_from('<II', b, 4+i*8)
    nm = strs[strx:strs.index(b'\0', strx)].decode()
    mem = d[off:off+16].rstrip(b' ').decode()
    assert want[nm] == mem, (nm, mem)
PY

# ---- 5: System V counts ENTRIES, big-endian, where BSD counted BYTES ----
python3 - "$tmp/sysv-portable.a" <<'PY' && ok sysv-layout "big-endian entry count, offsets on member headers" || bad sysv-layout "the directory does not decode"
import struct, sys
d = open(sys.argv[1], 'rb').read()
assert d[8:8+1] == b'/' and d[8+1:8+2] == b' ', d[8:8+16]
size = int(d[8+48:8+58].split()[0])
b = d[68:68+size]
n = struct.unpack_from('>I', b, 0)[0]
assert n == 3, n
names = b[4+n*4:].split(b'\0')
want = {'_alpha': 's1.o', '_shared': 's1.o', '_beta': 's2.o'}
for i in range(n):
    off = struct.unpack_from('>I', b, 4+i*4)[0]
    mem = d[off:off+16].rstrip(b' ').rstrip(b'/').decode()
    assert want[names[i].decode()] == mem, (names[i], mem)
PY

# ---- 6: sysv1 keeps its directory in the archive header, headerless -----
python3 - "$tmp/sysv1.a" <<'PY' && ok sysv1-layout "ar_syms delimits a headerless directory" || bad sysv1-layout "the directory does not decode"
import struct, sys
d = open(sys.argv[1], 'rb').read()
assert d[:4] == b'<ar>'
syms = struct.unpack_from('>I', d, 24)[0]
assert syms == 3 * 12, syms
want = {'_alpha': 's1.o', '_shared': 's1.o', '_beta': 's2.o'}
for i in range(syms // 12):
    e = d[28+i*12:28+(i+1)*12]
    nm = e[:8].rstrip(b' ').decode()
    off = struct.unpack_from('>I', e, 8)[0]
    mem = d[off:off+16].rstrip(b'\0').decode()
    assert want[nm] == mem, (nm, mem, off)
PY

# ---- 7: an archive with nothing to index is still valid -----------------
printf 'not an object\n' > "$tmp/plain.txt"
(cd "$tmp" && "$AR" r empty.a plain.txt && "$RL" empty.a)
got=$("$AR" t "$tmp/empty.a" | tr '\n' ' ')
[ "$got" = "plain.txt " ] && ok empty "a non-object member indexes to nothing, harmlessly" \
			  || bad empty "lists [$got]"

# ---- SOURCE_DATE_EPOCH really is what pins it ---------------------------
# Proves the mechanism rather than just benefiting from it: same epoch twice
# must be byte-identical, and a different epoch must actually change the file.
# Without the second half, a ranlib that ignored the variable entirely would
# still pass the idempotency check whenever the clock happened to cooperate.
cp "$tmp/bsd-portable.a" "$tmp/e1.a"; cp "$tmp/bsd-portable.a" "$tmp/e2.a"
cp "$tmp/bsd-portable.a" "$tmp/e3.a"
SOURCE_DATE_EPOCH=1000000000 "$RL" "$tmp/e1.a"
SOURCE_DATE_EPOCH=1000000000 "$RL" "$tmp/e2.a"
SOURCE_DATE_EPOCH=1400000000 "$RL" "$tmp/e3.a"
cmp -s "$tmp/e1.a" "$tmp/e2.a" && ! cmp -s "$tmp/e1.a" "$tmp/e3.a" \
	&& ok epoch "the stamp follows SOURCE_DATE_EPOCH, and nothing else moves" \
	|| bad epoch "the epoch does not control the directory date"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit $fail
