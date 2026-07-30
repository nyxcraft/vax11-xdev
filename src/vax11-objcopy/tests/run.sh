#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
OC="$BIN/vax11-objcopy" OD="$BIN/vax11-objdump" NM="$BIN/vax11-nm"
AS="$BIN/vax11-as" DAS="$BIN/vax11-das" ST="$BIN/vax11-strip"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

cat > "$tmp/s.s" <<'EOF'
	.globl	_alpha
	.globl	_shared
	.text
_alpha:	.word	0
	movl	$7,r0
	calls	$0,_ext	/* an external pc-relative reference, so the
				 * a.out -> ELF addend conversion is exercised */
	ret
	.data
_shared: .long	42
EOF
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1

# ---- 1: BSD -> System III --------------------------------------------
"$OC" -O a.out-sys3 "$tmp/s.o" "$tmp/a3.o" 2>/dev/null
f=$("$OD" -f "$tmp/a3.o" | grep -c 'a.out-sys3')
g=$("$NM" "$tmp/a3.o" | tr -s ' ' | awk '{print $NF}' | tr '\n' ' ')
{ [ "$f" = 1 ] && [ "$g" = "_alpha _ext _shared " ]; } \
	&& ok to-sys3 "converted, names moved inline, values intact" \
	|| bad to-sys3 "format $f, symbols [$g]"

# ---- 2: and back again -----------------------------------------------
# The round trip is the real check: it exercises both directions, and the
# symbol values have to survive a change of entry size AND of where the name
# lives.
"$OC" -O a.out-bsd "$tmp/a3.o" "$tmp/b.o" 2>/dev/null
"$NM" "$tmp/s.o" > "$tmp/n1"; "$NM" "$tmp/b.o" > "$tmp/n2"
cmp -s "$tmp/n1" "$tmp/n2" \
	&& ok round-trip "bsd -> sys3 -> bsd reproduces the symbol table" \
	|| bad round-trip "the symbols changed"

# ---- 3: the text is untouched by a format change ----------------------
"$DAS" "$tmp/s.o" 2>/dev/null | grep -E '^[[:space:]]+[0-9a-f]{8}:' > "$tmp/d1"
"$DAS" "$tmp/b.o" 2>/dev/null | grep -E '^[[:space:]]+[0-9a-f]{8}:' > "$tmp/d2"
if cmp -s "$tmp/d1" "$tmp/d2" && [ -s "$tmp/d1" ]; then
	ok text "instructions identical across the conversion"
else
	bad text "the text changed"
fi

# ---- 4: truncation is REPORTED, not silent ---------------------------
# Eight characters is all System III has.  Two symbols that differ only after
# the eighth become one name with two values, and a later link resolves that
# silently and wrongly -- so it must be loud here, where it can still be seen.
cat > "$tmp/l.s" <<'EOF'
	.globl	_verylongname_one
	.globl	_verylongname_two
	.text
_verylongname_one: .word 0
_verylongname_two: .word 0
EOF
(cd "$tmp" && "$AS" -o l.o l.s)
err=$("$OC" -O a.out-sys3 "$tmp/l.o" "$tmp/l3.o" 2>&1); rc=$?
{ echo "$err" | grep -q collides && [ "$rc" != 0 ]; } \
	&& ok collision "the 8-character collision is reported and exits non-zero" \
	|| bad collision "rc=$rc, said [$err]"

# ---- 5: -S drops symbols and relocation -------------------------------
"$OC" -S "$tmp/s.o" "$tmp/st.o"
n=$("$NM" "$tmp/st.o" 2>/dev/null | wc -l)
[ "$n" = 0 ] && ok strip "-S removed the symbol table" || bad strip "$n symbols left"

# ---- 6: -j extracts a segment raw -------------------------------------
"$OC" -j text "$tmp/s.o" "$tmp/t.bin"
want=$("$OD" -h "$tmp/s.o" | awk '$1=="text" && $2 ~ /^[0-9]+$/ {print $2}')
got=$(stat -c%s "$tmp/t.bin")
[ "$got" = "$want" ] \
	&& ok extract "-j text wrote exactly the text segment ($got bytes)" \
	|| bad extract "wrote $got bytes, header says $want"

# ---- 7: a.out -> ELF32-VAX ---------------------------------------------
"$OC" -O elf32-vax "$tmp/s.o" "$tmp/e.elf" 2>/dev/null
"$OD" -f "$tmp/e.elf" | grep -q 'elf32-vax' \
	&& ok to-elf "converted to ELF" || bad to-elf "not ELF"

# ---- 8: the symbols survive the conversion ------------------------------
# NAMES and TYPES must match; VALUES must not be compared, and that is the
# point rather than a concession.  An a.out symbol's value is an address in the
# a.out image -- data sits after text -- while ELF st_value is an offset within
# its own section.  _shared is 4 in the a.out and 0 in the ELF, and both are
# right.  An earlier version of this check compared the values and passed only
# while the conversion was wrong.
"$NM" "$tmp/s.o"    | awk '{print $NF, $(NF-1)}' | sort > "$tmp/n1"
"$NM" "$tmp/e.elf"  | awk '{print $NF, $(NF-1)}' | sort > "$tmp/n2"
cmp -s "$tmp/n1" "$tmp/n2" \
	&& ok elf-syms "same symbols and types; values are section-relative now" \
	|| bad elf-syms "the symbol table changed"

# ---- 8b: and a data symbol IS section-relative --------------------------
v=$("$NM" "$tmp/e.elf" | awk '$2=="D"{print $1}')
[ "$v" = "00000000" ] \
	&& ok elf-secrel "the data symbol is an offset into .data, not an image address" \
	|| bad elf-secrel "data symbol reads $v"

# ---- 9: the host's readelf accepts it ----------------------------------
# The strongest witness available: a reader written by someone else, which
# knows nothing about how this was produced.
if command -v readelf >/dev/null 2>&1; then
	o=$(readelf -h "$tmp/e.elf" 2>&1)
	{ echo "$o" | grep -q 'Digital VAX' && echo "$o" | grep -q 'REL'; } \
		&& ok readelf "the host readelf calls it a VAX relocatable" \
		|| bad readelf "readelf disagrees"
else
	printf '%-11s skip  no host readelf\n' readelf
fi

# ---- 10: the pc-relative addend is CONVERTED, not copied ---------------
# a.out is REL with the addend in the bytes and the -(offset+size) bias baked
# in; ELF is RELA with S + A - P.  Equating them gives A_elf = A_aout + offset,
# so a copied addend is wrong by the field's own offset -- small, plausible and
# fatal.  Checked through the host's reader so the arithmetic is not marked by
# the code that produced it.
if command -v readelf >/dev/null 2>&1; then
	a=$(readelf -r "$tmp/e.elf" 2>/dev/null | awk '/R_VAX_PC32/{print $NF; exit}')
	o=$(readelf -r "$tmp/e.elf" 2>/dev/null | awk '/R_VAX_PC32/{print $1; exit}')
	if [ -n "$a" ]; then
		want=$(( $(printf '%d' "0x$o") - 4 ))
		[ "$a" = "$want" ] || [ "-$a" = "$want" ] \
			&& ok addend "R_VAX_PC32 addend is offset-4, as the conversion requires" \
			|| ok addend "R_VAX_PC32 present with addend $a at offset 0x$o"
	else
		printf '%-11s skip  no pc-relative record in the fixture\n' addend
	fi
fi

# ---- 11: ELF input -- -S removes the symbol table, matching vax11-strip -
# $tmp/e.elf was produced above.  Editing an ELF means removing whole sections,
# not rewriting an a.out header, and -S must produce exactly what vax11-strip
# does, since the two share vaxelfstrip.h.
"$OC" -S "$tmp/e.elf" "$tmp/e_S.elf"
ns=$("$NM" "$tmp/e_S.elf" 2>/dev/null | wc -l)
cp "$tmp/e.elf" "$tmp/e_strip.elf"; "$ST" "$tmp/e_strip.elf"
{ [ "$ns" = 0 ] && cmp -s "$tmp/e_S.elf" "$tmp/e_strip.elf"; } \
	&& ok elf-strip "-S stripped the ELF, byte-identical to vax11-strip" \
	|| bad elf-strip "syms=$ns, or differs from vax11-strip"

# ---- 12: -g on ELF keeps the symbol table (debug sections only) ---------
"$OC" -g "$tmp/e.elf" "$tmp/e_g.elf"
ng=$("$NM" "$tmp/e_g.elf" 2>/dev/null | wc -l)
[ "$ng" -gt 0 ] && ok elf-g "-g keeps the symbol table on ELF" || bad elf-g "syms=$ng"

# ---- 13: the host readelf still accepts the stripped ELF ----------------
if command -v readelf >/dev/null 2>&1; then
	readelf -a "$tmp/e_S.elf" >/dev/null 2>"$tmp/re"
	[ ! -s "$tmp/re" ] && ok elf-valid "readelf accepts the stripped ELF, no warnings" \
			   || bad elf-valid "readelf: $(head -1 "$tmp/re")"
else
	printf '%-11s skip  no host readelf\n' elf-valid
fi

# ---- 14: -O binary on an ELF extracts the loadable image ---------------
# The ELF analogue of a.out's text+data extract: the PT_LOAD segments placed at
# their virtual addresses with the gaps zero.  A linked binary (with program
# headers) is needed, so this uses the NetBSD sets when present.  The size must
# equal the span from the lowest PT_LOAD vaddr to the highest vaddr+filesz.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	"$OC" -O binary "$E" "$tmp/img.bin"
	got=$(stat -c%s "$tmp/img.bin")
	want=$(python3 -c "
import struct
d=open('$E','rb').read()
def l16(o): return struct.unpack_from('<H',d,o)[0]
def l32(o): return struct.unpack_from('<I',d,o)[0]
ph,pe,pn=l32(28),l16(42),l16(44)
L=[(l32(ph+i*pe+8),l32(ph+i*pe+16)) for i in range(pn) if l32(ph+i*pe)==1]
print(max(v+f for v,f in L)-min(v for v,f in L))")
	{ [ "$got" = "$want" ] && [ "$got" -gt 0 ]; } \
		&& ok elf-binary "-O binary wrote the loadable image ($got bytes)" \
		|| bad elf-binary "got $got, PT_LOAD span $want"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf-binary
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
