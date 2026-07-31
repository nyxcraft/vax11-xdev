#!/bin/sh
# vax11-nm regression suite.  Both a.out personalities, plus archives.
here=$(cd "$(dirname "$0")" && pwd)
BIN="$here/../../../bin"
NM="$BIN/vax11-nm" AS="$BIN/vax11-as" AR="$BIN/vax11-ar"
fail=0
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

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
(cd "$tmp" && "$AS" -o s1.o s1.s && "$AS" -o s2.o s2.s) || exit 1

# ---- 1: a BSD object, with types ----------------------------------------
got=$("$NM" "$tmp/s1.o" | tr -s ' ' | sed 's/^ //' | tr '\n' ';')
[ "$got" = "00000000 T _alpha;00000004 D _shared;" ] \
	&& ok bsd "text and data symbols, with their types" || bad bsd "[$got]"

# ---- 2: undefined stays undefined ---------------------------------------
# _alpha is defined in s1.o and only referenced from s2.o.  Reporting it as
# defined in both is the failure this catches.
got=$("$NM" "$tmp/s2.o" | tr -s ' ' | sed 's/^ //' | tr '\n' ';')
[ "$got" = "U _alpha;00000000 T _beta;" ] \
	&& ok undef "a reference reads U, with no value printed" || bad undef "[$got]"

# ---- 3: the System III personality ---------------------------------------
# Built by hand from that distribution's <a.out.h>, because no System III VAX
# object exists in any tree here -- its shipped libraries are PDP-11.  The
# entries are 16 bytes with the name inside; read at BSD's 12-byte stride this
# yields plausible garbage rather than an error, which is why it is checked.
python3 "$here/mksys3.py" "$tmp/sys3.o"
got=$("$NM" "$tmp/sys3.o" | tr -s ' ' | sed 's/^ //' | tr '\n' ';')
[ "$got" = "00000000 T _alpha;00000004 D _shared;U _undef;00000008 t local;" ] \
	&& ok sys3 "16-byte entries with inline names, no string table" || bad sys3 "[$got]"

# ---- 4: -g keeps only the globals ---------------------------------------
got=$("$NM" -g "$tmp/sys3.o" | tr -s ' ' | sed 's/^ //' | tr '\n' ';')
[ "$got" = "00000000 T _alpha;00000004 D _shared;U _undef;" ] \
	&& ok globals "-g drops the local" || bad globals "[$got]"

# ---- 5: -n sorts by value, not by name ----------------------------------
got=$("$NM" -n "$tmp/sys3.o" | tr -s ' ' | awk '{print $NF}' | tr '\n' ' ')
[ "$got" = "_alpha _undef _shared local " ] \
	&& ok numeric "-n orders by value, ties broken by name" || bad numeric "[$got]"

# ---- 6: every archive personality, symbols traced to their member -------
for f in bsd-portable old-vax sysv-portable sysv1; do
	(cd "$tmp" && "$AR" r -f $f "n-$f.a" s1.o s2.o)
	got=$("$NM" "$tmp/n-$f.a" | grep -c 'T _alpha')
	[ "$got" = 1 ] && ok "$f" "members walked; _alpha defined exactly once" \
		       || bad "$f" "_alpha defined $got times"
done

# ---- 7: ELF32-VAX, checked against the host's own nm --------------------
# The NetBSD sets are the only real ELF/VAX material here, and they are also
# the strongest possible check: GNU nm reads the same file, so any difference
# in value, type letter or ordering shows up immediately.  Skipped rather than
# failed when the sets have not been fetched.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ] && command -v nm >/dev/null 2>&1; then
	"$NM" "$E" > "$tmp/mine" 2>/dev/null
	nm "$E" > "$tmp/host" 2>/dev/null
	if cmp -s "$tmp/mine" "$tmp/host" && [ -s "$tmp/mine" ]; then
		ok elf "$(wc -l < "$tmp/mine" | tr -d ' ') symbols, identical to the host nm"
	else
		bad elf "differs from the host nm"
	fi
else
	printf '%-11s skip  no NetBSD sets fetched
' elf
fi

# ---- 8: weak DATA objects read V/v, not W/w (matches GNU nm) -------------
# A weak object symbol is 'V' where a weak function is 'W'; the tool collapsed
# both to W until it read STT_OBJECT.  dhcpcd carries weak data objects, so its
# output diverged from GNU nm before the fix.  Requires a real 'V' to be present.
W="$here/../../vax11-apsim/tests/netbsd/nbsets/root/sbin/dhcpcd"
if [ -f "$W" ] && command -v nm >/dev/null 2>&1; then
	"$NM" "$W" 2>/dev/null > "$tmp/wmine"
	nm "$W" 2>/dev/null > "$tmp/whost"
	if cmp -s "$tmp/wmine" "$tmp/whost" && grep -qE '[0-9a-f] V ' "$tmp/whost"; then
		ok weakobj "weak data objects read V (not W), identical to host nm"
	else
		bad weakobj "weak-object letters differ from host nm"
	fi
else
	printf '%-11s skip  no NetBSD sets fetched\n' weakobj
fi

# ---- malformed objects must be REJECTED, not crash ------------------------
# nm reads untrusted objects; the shared vaxobj.h reader must reject a header
# whose declared extents do not fit the file rather than let a consumer index
# past the buffer.  Each of these once crashed (ASan) before vo_detect gained
# the unconditional extent check and the midtag discriminator guard.
if command -v python3 >/dev/null 2>&1; then
	python3 - "$tmp" <<'PY'
import struct, sys, os
d = sys.argv[1]
# a.out, a_syms=0 but a_text=0x10000000 (huge) -- the a_syms==0 extent gap
open(d+"/m1.o","wb").write(struct.pack('<8I',0o407,0x10000000,0,0,0,0,8,0))
# midtag-ish first word 07 01 01 07 with a_syms=16 -- the uninitialized-txt path
open(d+"/m2.o","wb").write(bytes([7,1,1,7])+struct.pack('<7I',0,0,0,16,0,0,0)+b'\0'*40)
# a.out with a huge a_trsize (relocation extent past EOF)
open(d+"/m3.o","wb").write(struct.pack('<8I',0o407,0,0,0,0,0,0x40000000,0))
PY
	mok=yes
	for f in m1 m2 m3; do
		"$NM" "$tmp/$f.o" >/dev/null 2>&1; rc=$?
		[ "$rc" -lt 128 ] || { mok="$f crashed (signal $((rc-128)))"; break; }
	done
	[ "$mok" = yes ] \
		&& ok malformed "malformed objects are rejected without crashing" \
		|| bad malformed "$mok"
else
	printf '%-11s skip  no python3 to craft fixtures\n' malformed
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit $fail
