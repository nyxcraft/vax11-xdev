#!/bin/sh
# vax11-ar regression suite.  Self-contained: every archive is built here, so
# nothing depends on a vintage tree being present.  The host's ar(1) is used as
# an INDEPENDENT witness where it can be -- it writes the System V form with a
# "//" string table for long names, which is a format vax11-ar reads but does
# not write, so agreement there is worth more than agreement with ourselves.
here=$(cd "$(dirname "$0")" && pwd)
AR="$here/../../../bin/vax11-ar"
fail=0
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

ok()   { printf '%-10s ok    %s\n' "$1" "$2"; }
bad()  { printf '%-10s FAIL  %s\n' "$1" "$2"; fail=1; }

# three members, one with an odd length so the even-offset padding is exercised
printf 'alpha contents\n'      > "$tmp/one.o"       # 15 bytes, odd
printf 'beta\n'                > "$tmp/two.o"       # 5 bytes, odd
printf 'gamma gamma gamma\n'   > "$tmp/three.o"     # 18 bytes, even

# ---- 1: write and re-read the portable format ------------------------------
(cd "$tmp" && "$AR" r lib1.a one.o two.o three.o)
got=$("$AR" t "$tmp/lib1.a" | tr '\n' ' ')
if [ "$got" = "one.o two.o three.o " ]; then
	ok portable "written, and read back in order"
else
	bad portable "listed [$got]"
fi

# ---- 2: the format is DETECTED, not remembered -----------------------------
got=$("$AR" -i "$tmp/lib1.a" | sed 's/.*: //')
[ "$got" = bsd-portable ] && ok detect "portable identified from its magic" \
			  || bad detect "identified as [$got]"

# ---- 3: extraction returns the bytes that went in --------------------------
mkdir -p "$tmp/x" && (cd "$tmp/x" && "$AR" x ../lib1.a)
if cmp -s "$tmp/one.o" "$tmp/x/one.o" && cmp -s "$tmp/two.o" "$tmp/x/two.o" \
   && cmp -s "$tmp/three.o" "$tmp/x/three.o"; then
	ok extract "all three members byte-identical after a round trip"
else
	bad extract "a member changed"
fi

# ---- 4: the odd-length member did not shift the one after it ---------------
# one.o and two.o are both odd, so two padding bytes are in play; if either is
# mishandled three.o comes out short or offset.
n=$("$AR" p "$tmp/lib1.a" three.o | wc -c)
[ "$n" = 18 ] && ok padding "odd-length members padded without shifting the next" \
	      || bad padding "three.o read back as $n bytes, want 18"

# ---- 5: the old VAX format, written and read -------------------------------
(cd "$tmp" && "$AR" r -f old lib2.a one.o two.o three.o)
got=$("$AR" -i "$tmp/lib2.a" | sed 's/.*: //')
lst=$("$AR" t "$tmp/lib2.a" | tr '\n' ' ')
if [ "$got" = old-vax ] && [ "$lst" = "one.o two.o three.o " ]; then
	ok oldvax "0177545 magic, 32-byte binary headers"
else
	bad oldvax "identified [$got], listed [$lst]"
fi

# ---- 6: the old format's header really is the padded 32-byte struct --------
# 4-byte magic, then the name at 0, date at 16, mode at 24, size at 28.  A
# reader that assumed the unpadded 26-byte PDP-11 struct would still "work" on
# archives it wrote itself, so this checks the BYTES, not the round trip.
sz=$(od -An -tu4 -j32 -N4 "$tmp/lib2.a" | tr -d ' ')
md=$(od -An -to4 -j28 -N4 "$tmp/lib2.a" | tr -d ' ')
if [ "$sz" = 15 ]; then
	ok oldbytes "size at offset 28 of the header, name padded to a longword"
else
	bad oldbytes "size field read $sz, want 15 (mode was $md)"
fi

# ---- 7: read what the host's ar wrote --------------------------------------
# GNU ar uses the System V layout, and a name over 15 characters forces the
# "//" string table -- the path this tool has to resolve.
if command -v ar >/dev/null 2>&1; then
	cp "$tmp/one.o" "$tmp/a-very-long-member-name.o"
	(cd "$tmp" && ar rc host.a a-very-long-member-name.o two.o 2>/dev/null)
	got=$("$AR" t "$tmp/host.a" | tr '\n' ' ')
	fmt=$("$AR" -i "$tmp/host.a" | sed 's/.*: //')
	if [ "$got" = "a-very-long-member-name.o two.o " ]; then
		ok hostar "long names resolved out of the string table ($fmt)"
	else
		bad hostar "listed [$got] from a $fmt archive"
	fi
else
	printf '%-10s skip  no host ar(1) to cross-check against\n' hostar
fi

# ---- 8: a file that is not an archive is refused, not guessed at -----------
printf 'not an archive at all\n' > "$tmp/junk"
if "$AR" t "$tmp/junk" >/dev/null 2>&1; then
	bad reject "accepted a non-archive"
else
	ok reject "a non-archive is refused rather than misread"
fi

# ---- 8b: the pre-VAX old magics are named, not read or called garbage ------
printf '\155\377\0\0\0\0' > "$tmp/v6.a"          # 0177555, 6th-Edition
printf '\145\377name.o\0\0' > "$tmp/pdp.a"       # 0177545 as a 2-byte magic
if "$AR" t "$tmp/v6.a" 2>&1 | grep -q '6th-Edition' \
   && "$AR" t "$tmp/pdp.a" 2>&1 | grep -q 'PDP-11'; then
	ok oldmagics "0177555 named as 6th-Edition, 2-byte 0177545 as PDP-11"
else
	bad oldmagics "an old magic was misread"
fi

# ---- 9: bsd-extended round-trips through the host ar -----------------------
# A long name (odd) with odd-length data made an odd total that the old writer
# padded on the DATA parity, shifting every following member by a byte.  Build
# one with mixed parities and let GNU ar (which reads #1/) confirm the layout.
cp "$tmp/one.o" "$tmp/a-long-member-name-past-sixteen.o"   # 33-char name, 15B data
"$AR" r -f bsd-extended "$tmp/ext.a" "$tmp/one.o" \
	"$tmp/a-long-member-name-past-sixteen.o" "$tmp/two.o" "$tmp/three.o"
vg=$("$AR" t "$tmp/ext.a" | tr '\n' ' ')
hg=$(ar t "$tmp/ext.a" 2>/dev/null | tr '\n' ' ')
want="one.o a-long-member-name-past-sixteen.o two.o three.o "
if [ "$vg" = "$want" ] && [ "$hg" = "$want" ]; then
	ok bsdext "#1/ long names, host ar agrees, no member shifted"
else
	bad bsdext "vax11 [$vg] host [$hg]"
fi

# ---- 10: d (delete) removes a member and re-copies the rest byte-for-byte ---
cp "$tmp/lib1.a" "$tmp/del.a"
"$AR" d "$tmp/del.a" two.o
got=$("$AR" t "$tmp/del.a" | tr '\n' ' ')
mkdir -p "$tmp/dx" && (cd "$tmp/dx" && "$AR" x ../del.a)
if [ "$got" = "one.o three.o " ] && cmp -s "$tmp/one.o" "$tmp/dx/one.o" \
   && cmp -s "$tmp/three.o" "$tmp/dx/three.o" && [ ! -e "$tmp/dx/two.o" ]; then
	ok delete "member removed, survivors byte-identical"
else
	bad delete "listed [$got]"
fi

# ---- 11: q (quick append) puts a member on the end, host ar agrees ---------
cp "$tmp/lib1.a" "$tmp/q.a"
"$AR" q "$tmp/q.a" "$tmp/two.o"
got=$("$AR" t "$tmp/q.a" | tr '\n' ' ')
[ "$got" = "one.o two.o three.o two.o " ] \
	&& ok qappend "appended to the end without touching the rest" \
	|| bad qappend "listed [$got]"

# ---- 12: o restores the extracted file's modification time -----------------
touch -t 200102030405 "$tmp/dated.o"
"$AR" r "$tmp/ts.a" "$tmp/dated.o"
rm -f "$tmp/dated.o"
mkdir -p "$tmp/ox" && (cd "$tmp/ox" && "$AR" xo ../ts.a)
yr=$(date -r "$tmp/ox/dated.o" +%Y 2>/dev/null)
[ "$yr" = 2001 ] && ok preserve "x with o gave the member's mtime back (2001)" \
		 || bad preserve "extracted year $yr, want 2001"

# ---- 13: d and q on a sysv archive rebuild the "//"/"/" front-matter -------
# A long member name forces the "//" string table, so a d/q that did not
# rebuild it would leave a corrupt archive the host ar could not read.
cp "$tmp/one.o" "$tmp/a-long-sysv-member-name.o"
"$AR" r -f sysv-portable "$tmp/sv.a" "$tmp/one.o" \
	"$tmp/a-long-sysv-member-name.o" "$tmp/two.o" "$tmp/three.o"
"$AR" d "$tmp/sv.a" two.o
"$AR" q "$tmp/sv.a" "$tmp/three.o"            # dup three.o at the end
vg=$("$AR" t "$tmp/sv.a" | tr '\n' ' ')
hg=$(ar t "$tmp/sv.a" 2>/dev/null | tr '\n' ' ')
want="one.o a-long-sysv-member-name.o three.o three.o "
if [ "$vg" = "$want" ] && [ "$hg" = "$want" ]; then
	ok sysvedit "sysv d/q rebuilt the // table; host ar agrees"
else
	bad sysvedit "vax11 [$vg] host [$hg]"
fi

# ---- 14: r MERGES -- replaces a member in place and appends the new ones -----
"$AR" r "$tmp/m.a" "$tmp/one.o" "$tmp/two.o" "$tmp/three.o"
printf 'beta rewritten longer\n' > "$tmp/two.o"      # new, different content
printf 'delta\n'                > "$tmp/four.o"       # brand new member
"$AR" r "$tmp/m.a" "$tmp/two.o" "$tmp/four.o"
got=$("$AR" t "$tmp/m.a" | tr '\n' ' ')
mkdir -p "$tmp/mx" && (cd "$tmp/mx" && "$AR" x ../m.a)
if [ "$got" = "one.o two.o three.o four.o " ] \
   && cmp -s "$tmp/two.o" "$tmp/mx/two.o" \
   && cmp -s "$tmp/one.o" "$tmp/mx/one.o"; then
	ok merge "two.o replaced in place, four.o appended, one.o untouched"
else
	bad merge "listed [$got]"
fi

# ---- 15: r a posname inserts new members after posname ---------------------
printf 'epsilon\n' > "$tmp/five.o"
"$AR" ra one.o "$tmp/m.a" "$tmp/five.o"
got=$("$AR" t "$tmp/m.a" | tr '\n' ' ')
[ "$got" = "one.o five.o two.o three.o four.o " ] \
	&& ok position "ra placed the new member right after one.o" \
	|| bad position "listed [$got]"

# ---- 16: r s builds the symbol table by calling vax11-ranlib ---------------
RL="$here/../../../bin/vax11-ranlib"
if [ -x "$RL" ]; then
	"$AR" rs "$tmp/s.a" "$tmp/one.o" "$tmp/two.o"
	# ar t hides the toc, so look for __.SYMDEF in the bytes, and confirm the
	# user members still list; a plain r leaves no toc.
	"$AR" r "$tmp/plain.a" "$tmp/one.o" "$tmp/two.o"
	if od -c "$tmp/s.a" | head -1 | grep -q 'S   Y   M' \
	   && ! od -c "$tmp/plain.a" | head -1 | grep -q 'S   Y   M' \
	   && [ "$("$AR" t "$tmp/s.a" | tr '\n' ' ')" = "one.o two.o " ]; then
		ok symtab "rs built __.SYMDEF via ranlib; plain r left none"
	else
		bad symtab "rs did not produce a symbol table"
	fi
else
	printf '%-10s skip  vax11-ranlib not built (make -C ../vax11-ranlib)\n' symtab
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"
exit $fail
