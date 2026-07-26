#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
ST="$BIN/vax11-strings" AS="$BIN/vax11-as" AR="$BIN/vax11-ar" OC="$BIN/vax11-objcopy"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

cat > "$tmp/s.s" <<'EOF'
	.globl	_findmebysymbolname
	.text
_findmebysymbolname: .word 0
	ret
	.data
	.globl	_msg
_msg:	.asciz	"hello from the data section"
	.asciz	"another string here"
EOF
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1

# ---- 1: the real strings come out ---------------------------------------
n=$("$ST" "$tmp/s.o" | wc -l)
[ "$n" = 2 ] && ok strings "both data strings found, and nothing else" \
	     || bad strings "reported $n lines, want 2"

# ---- 2: and the SYMBOL TABLE does not -----------------------------------
# This is the whole difference from a byte scan.  An object's symbol table is a
# dense block of printable names, so a plain scan reports every function and
# variable as though the program contained it as a string.  On a small object
# they can outnumber the real strings.
c=$("$ST" "$tmp/s.o" | grep -c findmebysymbolname)
[ "$c" = 0 ] && ok sections "the symbol name is not reported as a string" \
	     || bad sections "a symbol name leaked into the output"

# ---- 3: -a restores the whole-file scan ---------------------------------
# The old behaviour has to stay reachable: it is what you want when the header
# is damaged or the format is one this tool does not know.
c=$("$ST" -a "$tmp/s.o" | grep -c findmebysymbolname)
[ "$c" = 1 ] && ok all "-a finds it again, symbol table included" \
	     || bad all "-a did not reach the symbol table"

# ---- 4: -d narrows to the data section ----------------------------------
"$ST" -d "$tmp/s.o" | grep -q 'hello from the data section' \
	&& ok data "-d still reports the data strings" || bad data "-d found nothing"

# ---- 5: -n respects the minimum length ----------------------------------
short=$("$ST" -n 40 "$tmp/s.o" | wc -l)
[ "$short" = 0 ] && ok minlen "-n 40 excludes both, since neither is that long" \
		 || bad minlen "-n 40 still reported $short"

# ---- 6: the other a.out personality ------------------------------------
# Converted rather than assumed equivalent: the two flavours disagree about
# where the symbol table starts, so a tool that guessed would either scan into
# the symbols or stop short of the end of the data.
"$OC" -O a.out-sys3 "$tmp/s.o" "$tmp/s3.o" 2>/dev/null
n=$("$ST" "$tmp/s3.o" | wc -l)
c=$("$ST" "$tmp/s3.o" | grep -c findmeby)
{ [ "$n" = 2 ] && [ "$c" = 0 ]; } \
	&& ok sys3 "System III object scanned correctly, symbols still excluded" \
	|| bad sys3 "$n lines, $c symbol leaks"

# ---- 7: archives are walked, member by member ---------------------------
(cd "$tmp" && "$AR" r lib.a s.o)
"$ST" -f "$tmp/lib.a" | grep -q 's.o.*data.*hello' \
	&& ok archive "strings attributed to the member that holds them" \
	|| bad archive "the archive member was not reported"

# ---- 8: the archive's own symbol directory is not reported --------------
# Same mistake as scanning a symbol table, one level up: ranlib's index is a
# list of names by construction.
(cd "$tmp" && "$BIN/vax11-ranlib" lib.a)
c=$("$ST" "$tmp/lib.a" | grep -c findmebysymbolname)
[ "$c" = 0 ] && ok symdir "ranlib's index is skipped, not dumped" \
	     || bad symdir "the symbol directory leaked $c names"

# ---- 9: ELF sections, chosen by what the file says is loaded ------------
# ELF records SHF_ALLOC and SHT_NOBITS, so the choice is read rather than
# inferred -- and .symtab/.strtab are excluded by that rule rather than by
# name.  The check is that the whole-file scan finds strictly more.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	a=$("$ST" "$E" | wc -l); b=$("$ST" -a "$E" | wc -l)
	c=$("$ST" -f "$E" | awk -F: '{print $2}' | sort -u | grep -c '^\.symtab$')
	if [ "$a" -lt "$b" ] && [ "$c" = 0 ]; then
		ok elf "$a from allocated sections, $b whole-file; .symtab excluded"
	else
		bad elf "$a vs $b, symtab hits $c"
	fi
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
