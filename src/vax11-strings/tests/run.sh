#!/bin/sh
# vax11-strings regression suite.  Both a.out personalities and ELF, the
# section-vs-whole-file choice, the options, and archives.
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
# variable as though the program contained it as a string.
c=$("$ST" "$tmp/s.o" | grep -c findmebysymbolname)
[ "$c" = 0 ] && ok sections "the symbol name is not reported as a string" \
	     || bad sections "a symbol name leaked into the output"

# ---- 3: -a restores the whole-file scan ---------------------------------
c=$("$ST" -a "$tmp/s.o" | grep -c findmebysymbolname)
[ "$c" = 1 ] && ok all "-a finds it again, symbol table included" \
	     || bad all "-a did not reach the symbol table"

# ---- 3b: a bare '-' means -a, the way every Berkeley strings accepted it -
c=$("$ST" - "$tmp/s.o" | grep -c findmebysymbolname)
[ "$c" = 1 ] && ok dash "a bare - scans the whole file, like -a" \
	     || bad dash "bare - did not reach the symbol table"

# ---- 4: -d narrows to the data section ----------------------------------
"$ST" -d "$tmp/s.o" | grep -q 'hello from the data section' \
	&& ok data "-d still reports the data strings" || bad data "-d found nothing"

# ---- 5: -n respects the minimum length ----------------------------------
short=$("$ST" -n 40 "$tmp/s.o" | wc -l)
[ "$short" = 0 ] && ok minlen "-n 40 excludes both, since neither is that long" \
		 || bad minlen "-n 40 still reported $short"

# ---- 6: the bare -LEN spelling means the same as -n LEN -----------------
# strings(1) has always accepted -LEN as the minimum-length shorthand.
x=$("$ST" -n 40 -a "$tmp/s.o" | wc -l); y=$("$ST" -40 -a "$tmp/s.o" | wc -l)
[ "$x" = "$y" ] && ok minlen2 "-40 is the same as -n 40" || bad minlen2 "-40 [$y] != -n 40 [$x]"

# ---- 7: -o is octal offsets, the same as -t o ---------------------------
"$ST" -o -a "$tmp/s.o" > "$tmp/o"; "$ST" -t o -a "$tmp/s.o" > "$tmp/to"
cmp -s "$tmp/o" "$tmp/to" && ok octal "-o equals -t o (octal offsets)" \
			  || bad octal "-o and -t o differ"

# ---- 8: the other a.out personality ------------------------------------
# Converted rather than assumed equivalent: the two flavours disagree about
# where the symbol table starts, so a tool that guessed would either scan into
# the symbols or stop short of the end of the data.
"$OC" -O a.out-sys3 "$tmp/s.o" "$tmp/s3.o" 2>/dev/null
n=$("$ST" "$tmp/s3.o" | wc -l)
c=$("$ST" "$tmp/s3.o" | grep -c findmeby)
{ [ "$n" = 2 ] && [ "$c" = 0 ]; } \
	&& ok sys3 "System III object scanned correctly, symbols still excluded" \
	|| bad sys3 "$n lines, $c symbol leaks"

# ---- 9: archives are walked, member by member, and tagged file(member): -
(cd "$tmp" && "$AR" r lib.a s.o >/dev/null 2>&1)
"$ST" -f "$tmp/lib.a" | grep -q '(s.o): hello from the data' \
	&& ok archive "strings attributed to the member that holds them" \
	|| bad archive "the archive member was not tagged file(member):"

# ---- 10: the archive's own symbol directory is not reported -------------
# Same mistake as scanning a symbol table, one level up: ranlib's index is a
# list of names by construction.
(cd "$tmp" && "$BIN/vax11-ranlib" lib.a)
c=$("$ST" "$tmp/lib.a" | grep -c findmebysymbolname)
[ "$c" = 0 ] && ok symdir "ranlib's index is skipped, not dumped" \
	     || bad symdir "the symbol directory leaked $c names"

# ---- 11: ELF, held byte-for-byte to the host's own strings --------------
# ELF records SHF_ALLOC and SHT_NOBITS, so the loaded-section choice is read,
# not inferred, and .symtab/.strtab are excluded by that rule.  GNU strings
# reads the same file, so every mode can be checked against it rather than
# trusted: whole-file with offsets (-a -t x), the default which must equal the
# host's -d (loaded data sections), and the -f "file: string" tagging.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ] && command -v strings >/dev/null 2>&1; then
	eok=1
	"$ST" -a -t x "$E" | sort > "$tmp/m"; strings -a -t x "$E" | sort > "$tmp/g"
	cmp -s "$tmp/m" "$tmp/g" || { eok=0; echo "   -a -t x differs from host"; }
	"$ST" "$E" | sort > "$tmp/m"; strings -d "$E" | sort > "$tmp/g"
	cmp -s "$tmp/m" "$tmp/g" || { eok=0; echo "   default differs from host -d"; }
	"$ST" -a -f "$E" | sort > "$tmp/m"; strings -a -f "$E" | sort > "$tmp/g"
	cmp -s "$tmp/m" "$tmp/g" || { eok=0; echo "   -f differs from host"; }
	[ "$eok" = 1 ] && ok elf "whole-file, default(=-d) and -f identical to host strings" \
		       || bad elf "ELF output differs from host strings"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
