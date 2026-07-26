#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
OD="$BIN/vax11-objdump" AS="$BIN/vax11-as" AR="$BIN/vax11-ar"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

printf '\t.globl\t_alpha\n\t.text\n_alpha:\t.word\t0\n\tcalls\t$0,_ext\n\tret\n' > "$tmp/s.s"
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1

# ---- 1: the header, decoded --------------------------------------------
"$OD" -f "$tmp/s.o" | grep -q 'OMAGIC' \
	&& ok header "magic named, not just printed" || bad header "no magic line"

# ---- 2: a_stamp is a System III field and must not be invented for BSD --
# BSD's magic is four bytes wide, so those two bytes are the top half of it.
# Printing a stamp for a BSD object would be reporting a field that is not
# there, which is the whole trap this tool exists to avoid.
if "$OD" -f "$tmp/s.o" | grep -q stamp; then
	bad stamp "reported a_stamp for a BSD object"
else
	ok stamp "no a_stamp claimed for BSD"
fi
python3 "$here/mksys3.py" "$tmp/sys3.o"
"$OD" -f "$tmp/sys3.o" | grep -q 'stamp     0x1234' \
	&& ok stamp-s3 "a_stamp shown for System III, with its value" \
	|| bad stamp-s3 "the stamp was not reported"

# ---- 3: the stride is reported, because it is the difference ------------
"$OD" -t "$tmp/s.o"    | grep -q '12 bytes each' && \
"$OD" -t "$tmp/sys3.o" | grep -q '16 bytes each' \
	&& ok stride "12-byte and 16-byte symbol tables both named" \
	|| bad stride "the entry size was misreported"

# ---- 4: relocation, resolved to symbol names ---------------------------
# _ext is referenced but never defined, so the call must show as an external
# relocation naming it -- a relocation printed as a bare ordinal would be
# correct but useless, and one resolved to the WRONG name is worse.
"$OD" -r "$tmp/s.o" | grep -q 'extern _ext' \
	&& ok reloc "external relocation resolved to its symbol" \
	|| bad reloc "_ext not named in the relocation dump"

# ---- 5: archives are walked --------------------------------------------
(cd "$tmp" && "$AR" r lib.a s.o)
"$OD" -a "$tmp/lib.a" | grep -q 's.o' \
	&& ok archive "member headers listed" || bad archive "no members shown"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
