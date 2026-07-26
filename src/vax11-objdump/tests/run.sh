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

# ---- 6: -d hands the work to vax11-das ---------------------------------
"$OD" -d "$tmp/s.o" | grep -q 'Disassembly of section' \
	&& ok disasm "-d produced a disassembly" || bad disasm "-d produced nothing"

# ---- 7: the two das modes DECODE the same, and differ only in layout ----
# This is the whole reason objdump has no decoder of its own.  If -O ever
# changed what was decoded rather than how it prints, there would be two
# answers and no way to notice; so both listings are stripped down to their
# instruction text and required to be identical.
DAS="$BIN/vax11-das"
"$DAS" -p "$tmp/s.o" | sed -n 's/^\t[0-9a-f]\{8\}: [0-9a-f ]*  //p' > "$tmp/plain"
"$DAS" -O "$tmp/s.o" | sed -n 's/^ *[0-9a-f]*:\t[0-9a-f ]*\t//p'  > "$tmp/objd"
if cmp -s "$tmp/plain" "$tmp/objd" && [ -s "$tmp/plain" ]; then
	ok modes "both das modes decode identically; only the layout differs"
else
	bad modes "the modes disagree about the instructions"
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
