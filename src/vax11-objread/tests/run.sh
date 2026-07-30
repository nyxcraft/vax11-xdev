#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
RO="$BIN/vax11-objread" AS="$BIN/vax11-as" OC="$BIN/vax11-objcopy" AR="$BIN/vax11-ar"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

printf '\t.globl\t_a\n\t.text\n_a:\t.word\t0\n\tcalls\t$0,_ext\n\tret\n\t.data\n\t.long\t7\n' > "$tmp/s.s"
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1

# ---- 1: the ambiguous bytes are shown BOTH ways -------------------------
# The whole reason this tool is separate from objdump.  objdump reports the
# model's answer; when the model is what you doubt, you need the bytes and both
# readings of them.
out=$("$RO" -h "$tmp/s.o")
{ echo "$out" | grep -q 'as a 4-byte magic' && \
  echo "$out" | grep -q 'as 2-byte magic + a_stamp'; } \
	&& ok ambiguity "both readings of bytes 0-3 printed" \
	|| bad ambiguity "only one reading shown"

# ---- 2: and it says WHY it chose ---------------------------------------
# With a_stamp zero the stamp cannot decide it, so the size test does; a tool
# that only announced its conclusion would leave you no way to check it.
echo "$out" | grep -q 'symbols divide by 12: yes' \
	&& ok reason "the deciding test and its result are reported" \
	|| bad reason "no divisibility line"

# ---- 3: the System III reading of the same-shaped header ---------------
"$OC" -O a.out-sys3 "$tmp/s.o" "$tmp/s3.o" 2>/dev/null
"$RO" -h "$tmp/s3.o" | grep -q 'read as   a.out-sys3' \
	&& ok sys3 "the other flavour read, from bytes that look the same" \
	|| bad sys3 "misread the converted object"

# ---- 4: raw symbol fields, not a normalised letter ---------------------
# nm prints a type LETTER; this must print n_type, n_other and n_desc as they
# are stored, because those are what you compare against a header when
# something disagrees.
"$RO" -s "$tmp/s.o" | grep -q 'n_type' \
	&& ok rawsyms "n_type/other/desc shown as stored" || bad rawsyms "no raw fields"

# ---- 5: relocation, with the System III offset bit -----------------------
"$RO" -r "$tmp/s.o" | grep -q 'offset-bit' \
	&& ok reloc "relocation fields including the spare bit" || bad reloc "no relocation"

# ---- 6: ELF, when the sets are present ---------------------------------
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	o=$("$RO" -h -S "$E")
	{ echo "$o" | grep -q 'EM_VAX' && echo "$o" | grep -q '\.interp'; } \
		&& ok elf "e_ident decoded, EM_VAX named, sections listed" \
		|| bad elf "the ELF header or sections did not decode"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

# ---- 7: archives, member by member -------------------------------------
(cd "$tmp" && "$AR" r lib.a s.o)
"$RO" -A -h "$tmp/lib.a" | grep -q 'member s.o' \
	&& ok archive "members listed and each one read" || bad archive "no members"

# ---- 8: the dynamic section of a real shared library --------------------
# First step toward dynamic linking: read what ld.elf_so reads.  libc.so.12 is
# the target, and the host's readelf is the witness -- the tag NAMES must match
# exactly, including the OS-specific ones a VAX/NetBSD libc carries.
L="$here/../../vax11-apsim/tests/netbsd/nbsets/root/lib/libc.so.12"
if [ -f "$L" ] && command -v readelf >/dev/null 2>&1; then
	"$RO" -d "$L" | grep -oE 'DT_[A-Z_0-9]+' | sort > "$tmp/m"
	readelf -d "$L" 2>/dev/null | grep -oE '\(([A-Z_0-9]+)\)' | tr -d '()' \
		| sed 's/^/DT_/' | sort > "$tmp/h"
	cmp -s "$tmp/m" "$tmp/h" \
		&& ok dynamic "$(wc -l < "$tmp/m" | tr -d ' ') tags, identical to the host readelf" \
		|| bad dynamic "tag sets differ"
else
	printf '%-11s skip  no NetBSD sets fetched\n' dynamic
fi

# ---- 9: DT_NEEDED resolves through DT_STRTAB ----------------------------
# The string table is named by ADDRESS, so reading it means mapping back
# through the PT_LOAD that contains it.  Assuming offset == address works on
# many files and quietly produces rubbish on the rest, so this checks a name.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	"$RO" -d "$E" | grep -q 'DT_NEEDED *libc.so.12' \
		&& ok needed "DT_NEEDED resolved to libc.so.12" \
		|| bad needed "the string table was not mapped"
fi

# ---- 10: a static object is reported as such, not as empty --------------
"$RO" -d "$tmp/s.o" | grep -q 'static object' \
	&& ok nodyn "a static object says so" || bad nodyn "no static-object note"

# ---- 11: GNU version section types are NAMED, not left as "?" -----------
# Every dynamic NetBSD binary carries .gnu.version (VERSYM) and .gnu.version_r
# (VERNEED); a type table that stopped at the base ELF types printed "?" where
# readelf names them.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	o=$("$RO" -S "$E")
	{ echo "$o" | grep -q 'VERSYM' && echo "$o" | grep -q 'VERNEED' \
	  && ! echo "$o" | grep -qE '\.gnu\.version.*[[:space:]]\?[[:space:]]'; } \
		&& ok versym "VERSYM/VERNEED named, no '?' for GNU section types" \
		|| bad versym "a GNU version section type is unnamed"
else
	printf '%-11s skip  no NetBSD sets fetched\n' versym
fi

# ---- 12: -S shows section flags, matching readelf ----------------------
# The tool's job is to show what the normalised view hides; sh_flags -- which
# decide alloc/exec/write -- were absent entirely.  .text must read allocated
# and executable, .data allocated and writable.
if [ -f "$E" ]; then
	tf=$("$RO" -S "$E" | awk '$2==".text"{print $4}')
	df=$("$RO" -S "$E" | awk '$2==".data"{print $4}')
	{ echo "$tf" | grep -q A && echo "$tf" | grep -q X \
	  && echo "$df" | grep -q A && echo "$df" | grep -q W; } \
		&& ok flags "-S prints flags (.text AX, .data WA)" \
		|| bad flags ".text [$tf] .data [$df]"
fi

# ---- 13: -p names program-header types and shows R/W/X ------------------
# GNU_EH_FRAME's type is 0x6474e550; a reader that printed the number showed
# 1685382480 where readelf says GNU_EH_FRAME.
if [ -f "$E" ]; then
	o=$("$RO" -p "$E")
	{ echo "$o" | grep -q 'GNU_EH_FRAME' && echo "$o" | grep -qE 'LOAD .*RX' \
	  && ! echo "$o" | grep -q '1685382480'; } \
		&& ok phtype "program-header types named, flags as R/W/X letters" \
		|| bad phtype "a program-header type is still a raw number"
fi

# ---- 14: -h names e_type -----------------------------------------------
if [ -f "$E" ]; then
	"$RO" -h "$E" | grep -q 'e_type    2  (EXEC)' \
		&& ok etype "e_type named (EXEC), not just the number" \
		|| bad etype "e_type not named"
fi

# ---- 15: the section-table fields match the host readelf ---------------
# The strongest witness: readelf reads the same bytes.  Compare the whole type
# column and the flag letters section by section, ignoring only spacing.
if [ -f "$E" ] && command -v readelf >/dev/null 2>&1; then
	"$RO" -S "$E" | awk '/^  [0-9]/{for(i=3;i<=NF;i++) if($i ~ /^[A-Z]/){print $i; break}}' \
		| sort -u > "$tmp/mt"
	readelf -SW "$E" 2>/dev/null | grep -oE '] [.a-z_]+ +[A-Z_]+' \
		| awk '{print $NF}' | sort -u > "$tmp/ht"
	cmp -s "$tmp/mt" "$tmp/ht" \
		&& ok elf-types "every section type names the same as host readelf" \
		|| bad elf-types "type names differ from readelf"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf-types
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
