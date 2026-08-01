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

# ---- 6b: -d spawns das without a shell, so the filename is never a command
# das runs via fork/execlp with an argv, not popen(sh -c ...).  A pathname
# holding quotes and shell metacharacters must be opened literally, never
# interpreted -- a malicious object *filename* was otherwise enough to run code.
evil="x';touch PWNED;echo '.o"		# a slash-free name; PWNED would land in tmp
if ( cd "$tmp" && cp s.o "$evil" \
     && "$OD" -d "$evil" | grep -q 'Disassembly of section' && [ ! -e PWNED ] ); then
	ok inject "a quoted/metacharacter filename is opened, not executed"
else
	bad inject "the filename reached a shell (or the object did not decode)"
fi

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

# ---- 8: ELF -- header, sections and symbols are dumped, not skipped ------
# Every other reader here handles ELF; objdump dumps it too, in its own style.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	o=$("$OD" -f -h -t "$E")
	{ echo "$o" | grep -q 'type      2  (EXEC)' && echo "$o" | grep -q 'EM_VAX' \
	  && echo "$o" | grep -qE '\.text .*CODE' && echo "$o" | grep -q '.dynsym'; } \
		&& ok elf "ELF header, sections (with flags) and symbols dumped" \
		|| bad elf "the ELF dump is incomplete"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

# ---- 9: ELF relocation -- shown by no other tool -- matches host readelf -
# The offset and type of every record must match readelf exactly, and the
# symbols must come back by name.
if [ -f "$E" ] && command -v readelf >/dev/null 2>&1; then
	"$OD" -r "$E" | awk '/^  [0-9a-f]{8}  R_VAX/{print $1, $2}' > "$tmp/mr"
	readelf -rW "$E" 2>/dev/null | awk '/^[0-9a-f]{8} /{print $1, $3}' > "$tmp/hr"
	{ cmp -s "$tmp/mr" "$tmp/hr" && [ -s "$tmp/mr" ]; } \
		&& ok elfreloc "$(wc -l <"$tmp/mr" | tr -d ' ') records, offsets and types identical to readelf" \
		|| bad elfreloc "the relocation dump differs from readelf"
	"$OD" -r "$E" | grep -qE 'R_VAX_JMP_SLOT +setvbuf' \
		&& ok elfrelsym "a JMP_SLOT record is resolved to its symbol name" \
		|| bad elfrelsym "the relocation symbol was not resolved"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elfreloc
fi

# ---- 10: -d on an ELF says so, rather than a raw das failure ------------
if [ -f "$E" ]; then
	"$OD" -d "$E" 2>&1 | grep -q 'das is a.out only' \
		&& ok elfdis "-d on ELF gives a clear a.out-only note" \
		|| bad elfdis "no clear note for -d on an ELF"
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
