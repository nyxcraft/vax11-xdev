#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
ED="$BIN/vax11-editobj" AS="$BIN/vax11-as" RO="$BIN/vax11-readobj" DAS="$BIN/vax11-das"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

printf '\t.globl\t_a\n\t.text\n_a:\t.word\t0\n\tmovl\t$7,r0\n\tret\n' > "$tmp/s.s"
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1
before=$(cksum < "$tmp/s.o")

# ---- 1: a safe field, changed in place ----------------------------------
cp "$tmp/s.o" "$tmp/a.o"
"$ED" --entry 0x1234 "$tmp/a.o"
"$ED" --show "$tmp/a.o" | grep -q 'a_entry 0x00001234' \
	&& ok entry "a_entry changed" || bad entry "a_entry not changed"

# ---- 2: in place means the file did not move -----------------------------
[ "$(stat -c%s "$tmp/a.o")" = "$(stat -c%s "$tmp/s.o")" ] \
	&& ok inplace "the file is the same size; nothing was rewritten" \
	|| bad inplace "the size changed"

# ---- 3: 0407 <-> 0410 is a real field change and is allowed --------------
# Both put the text at offset 32, so this genuinely is one field.
cp "$tmp/s.o" "$tmp/b.o"
"$ED" --magic 0410 "$tmp/b.o" 2>/dev/null
"$ED" --show "$tmp/b.o" | grep -q 'a_magic 0410' \
	&& ok magic "0407 -> 0410 allowed; both start text at 32" \
	|| bad magic "the magic did not change"

# ---- 4: and the text is still where the header says ---------------------
"$DAS" -p "$tmp/s.o" 2>/dev/null | grep -E '^[[:space:]]+[0-9a-f]{8}:' > "$tmp/d1"
"$DAS" -p "$tmp/b.o" 2>/dev/null | grep -E '^[[:space:]]+[0-9a-f]{8}:' > "$tmp/d2"
cmp -s "$tmp/d1" "$tmp/d2" && ok consistent "same instructions after the magic change" \
			  || bad consistent "the text moved"

# ---- 5: 0413 is REFUSED, and the file is left alone ---------------------
# The whole reason this is not a flag on objcopy.  0413 starts its text at 1024
# where the others start at 32, so writing just the field would leave a header
# describing one layout and contents in the other -- and the result still reads
# as a valid object, which is what makes it dangerous rather than merely wrong.
cp "$tmp/s.o" "$tmp/c.o"
"$ED" --magic 0413 "$tmp/c.o" >/dev/null 2>&1
rc=$?
after=$(cksum < "$tmp/c.o")
{ [ "$rc" != 0 ] && [ "$after" = "$before" ]; } \
	&& ok refuse "0413 refused, and the file untouched" \
	|| bad refuse "rc=$rc, file changed=$([ "$after" = "$before" ] && echo no || echo yes)"

# ---- 6: a_stamp belongs to System III only ------------------------------
# In a BSD header those two bytes are the top half of the magic, so writing a
# stamp there would silently corrupt it.
"$ED" --stamp 0x99 "$tmp/a.o" >/dev/null 2>&1 \
	&& bad stamp "accepted a_stamp on a BSD object" \
	|| ok stamp "a_stamp refused on BSD, where those bytes are the magic"

python3 "$here/mksys3.py" "$tmp/s3.o"
"$ED" --stamp 0x99 "$tmp/s3.o" 2>/dev/null
"$ED" --show "$tmp/s3.o" | grep -q 'a_stamp 0x0099' \
	&& ok stamp-s3 "a_stamp set on a System III object" || bad stamp-s3 "not set"

# ---- 7: ELF fields, and the a.out/ELF flags do not cross ----------------
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	cp "$E" "$tmp/e.elf"; chmod u+w "$tmp/e.elf"
	"$ED" --machine 3 "$tmp/e.elf" 2>/dev/null
	m=$("$ED" --show "$tmp/e.elf" | grep -o 'e_machine [0-9]*')
	"$ED" --machine 75 "$tmp/e.elf" 2>/dev/null
	[ "$m" = "e_machine 3" ] && ok elf "e_machine written and read back" \
				 || bad elf "got [$m]"
	"$ED" --magic 0407 "$tmp/e.elf" >/dev/null 2>&1
	"$ED" --show "$tmp/e.elf" | grep -q 'elf32-vax' \
		&& ok elfguard "--magic on an ELF is reported, not applied" \
		|| bad elfguard "the ELF header was damaged"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
