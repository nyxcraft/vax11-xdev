#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
RO="$BIN/vax11-readobj" AS="$BIN/vax11-as" OC="$BIN/vax11-objcopy" AR="$BIN/vax11-ar"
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

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
