#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
AL="$BIN/vax11-addr2line" AS="$BIN/vax11-as"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

python3 "$here/mkstabs.py" "$tmp/stab.o"

# ---- 1: the enclosing function, from the symbol table -------------------
# The nearest preceding text symbol, which needs no debug info at all -- which
# is why -f works on every format and the line number does not.
got=$("$AL" -f -e "$tmp/stab.o" 0x4 | head -1)
[ "$got" = "_main" ] && ok func "0x4 lands inside _main" || bad func "got [$got]"

# ---- 2: and the NEXT function, not the first one ------------------------
# A search that kept the first match rather than the greatest would answer
# _main here too, and look right until the second function was asked for.
got=$("$AL" -f -e "$tmp/stab.o" 0x1c | head -1)
[ "$got" = "_helper" ] && ok func2 "0x1c lands inside _helper, not _main" \
			|| bad func2 "got [$got]"

# ---- 3: the source line, from N_SLINE ------------------------------------
got=$("$AL" -e "$tmp/stab.o" 0x8)
[ "$got" = "hello.c:11" ] && ok line "0x8 is hello.c line 11" || bad line "got [$got]"

# ---- 4: an address BETWEEN two line entries takes the earlier one --------
# 0xc is past line 11's address and before line 12's, so it belongs to 11.
got=$("$AL" -e "$tmp/stab.o" 0xc)
[ "$got" = "hello.c:11" ] && ok between "an address mid-statement reports the line it is in" \
			  || bad between "got [$got]"

# ---- 5: the file comes from N_SO, not from the object's name -------------
"$AL" -e "$tmp/stab.o" 0x10 | grep -q '^hello\.c:' \
	&& ok file "the source name is read from N_SO" || bad file "wrong file"

# ---- 6: no debug info is answered honestly ------------------------------
printf '\t.globl\t_x\n\t.text\n_x:\t.word\t0\n\tret\n' > "$tmp/p.s"
(cd "$tmp" && "$AS" -o p.o p.s)
got=$("$AL" -f -e "$tmp/p.o" 0x0 | tr '\n' ' ')
[ "$got" = "_x ??:0 " ] \
	&& ok nodebug "function found, line reported as unknown" || bad nodebug "[$got]"

# ---- 7: ELF gets the function too, from STT_FUNC ------------------------
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ]; then
	a=$("$BIN/vax11-nm" "$E" | awk '$2=="T"{print $1; exit}')
	n=$("$BIN/vax11-nm" "$E" | awk '$2=="T"{print $3; exit}')
	got=$("$AL" -f -e "$E" "0x$a" | head -1)
	[ "$got" = "$n" ] && ok elf "text-symbol attribution agrees with nm ($n)" \
			  || bad elf "at 0x$a got [$got], nm says [$n]"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

# ---- 8: a NOTYPE text symbol (_init/_fini) is attributed, not skipped ---
# NetBSD's _init and _fini are hand-written crt code marked STT_NOTYPE, not
# STT_FUNC.  A FUNC-only lookup skipped them and blamed the previous function
# for an address inside them; treating any symbol in an executable section as
# text -- exactly nm's view -- fixes it.
if [ -f "$E" ] && command -v readelf >/dev/null 2>&1; then
	fa=$(readelf -sW "$E" 2>/dev/null | awk '$4=="NOTYPE" && $8=="_fini"{print $2; exit}')
	if [ -n "$fa" ]; then
		got=$("$AL" -f -e "$E" "0x$fa" | head -1)
		[ "$got" = "_fini" ] \
			&& ok notype "an address in _fini (STT_NOTYPE) attributes to _fini" \
			|| bad notype "at _fini 0x$fa got [$got]"
	else
		printf '%-11s skip  no NOTYPE _fini in the fixture\n' notype
	fi
else
	printf '%-11s skip  no NetBSD sets fetched\n' notype
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
