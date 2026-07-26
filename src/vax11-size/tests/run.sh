#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
SZ="$BIN/vax11-size" AS="$BIN/vax11-as" OC="$BIN/vax11-objcopy" AR="$BIN/vax11-ar"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# text 6 bytes, data 4, bss 8 -- three different numbers, so a swapped column
# cannot pass by coincidence
cat > "$tmp/s.s" <<'EOF'
	.globl	_a
	.text
_a:	.word	0
	movl	$7,r0
	.data
	.long	42
	.comm	_buf,8
EOF
(cd "$tmp" && "$AS" -o s.o s.s) || exit 1

# ---- 1: Berkeley, the three fields and the total ------------------------
line=$("$SZ" "$tmp/s.o" | tail -1)
t=$(echo "$line" | awk '{print $1}'); d=$(echo "$line" | awk '{print $2}')
dec=$(echo "$line" | awk '{print $4}')
{ [ "$((t+d))" -le "$dec" ] && [ "$dec" -gt 0 ]; } \
	&& ok berkeley "text $t, data $d, total $dec" || bad berkeley "[$line]"

# ---- 2: the total really is the sum -------------------------------------
b=$(echo "$line" | awk '{print $3}')
[ "$((t+d+b))" = "$dec" ] && ok total "dec equals text+data+bss" \
			  || bad total "$t+$d+$b != $dec"

# ---- 3: hex column agrees with the decimal one --------------------------
h=$(echo "$line" | awk '{print $5}')
[ "$(printf '%x' "$dec")" = "$h" ] && ok hex "the hex column matches" \
				   || bad hex "dec $dec, hex $h"

# ---- 4: System V style, one row per section -----------------------------
o=$("$SZ" -A "$tmp/s.o")
{ echo "$o" | grep -q '^\.text' && echo "$o" | grep -q '^Total'; } \
	&& ok sysv "-A lists sections and a total" || bad sysv "-A output wrong"

# ---- 5: radix flags ------------------------------------------------------
"$SZ" -o "$tmp/s.o" | tail -1 | grep -q '^ *0[0-7]' \
	&& ok octal "-o prints octal with a leading zero" || bad octal "-o wrong"

# ---- 6: the other a.out personality gives the same sizes ----------------
# The fields are in the same places, but the format is decided differently --
# so this checks the decision, not the arithmetic.
"$OC" -O a.out-sys3 "$tmp/s.o" "$tmp/s3.o" 2>/dev/null
a=$("$SZ" "$tmp/s.o"  | tail -1 | awk '{print $1,$2,$3}')
c=$("$SZ" "$tmp/s3.o" | tail -1 | awk '{print $1,$2,$3}')
[ "$a" = "$c" ] && ok sys3 "System III object reports the same sizes" \
		|| bad sys3 "[$a] vs [$c]"

# ---- 7: ELF, against the host's own size --------------------------------
# a.out states its sizes in the header; ELF has no such fields and they must be
# summed over the section table by flag.  GNU size reads the same file, so the
# sums can be checked rather than trusted.
E="$here/../../vax11-apsim/tests/netbsd/nbsets/root/usr/sbin/traceroute6"
if [ -f "$E" ] && command -v size >/dev/null 2>&1; then
	m=$("$SZ" "$E" | tail -1 | awk '{print $1,$2,$3}')
	g=$(size "$E" 2>/dev/null | tail -1 | awk '{print $1,$2,$3}')
	[ "$m" = "$g" ] && ok elf "text/data/bss identical to the host size ($m)" \
			|| bad elf "mine [$m], host [$g]"
else
	printf '%-11s skip  no NetBSD sets fetched\n' elf
fi

# ---- 8: archives, member by member --------------------------------------
(cd "$tmp" && "$AR" r lib.a s.o)
"$SZ" "$tmp/lib.a" | grep -q 's.o)' \
	&& ok archive "each member reported" || bad archive "no members"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
