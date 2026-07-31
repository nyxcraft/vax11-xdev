#!/bin/sh
# vax11-das regression suite.
#
# das is the inverse of vax11-as, so the strongest thing to assert is a
# ROUNDTRIP: assemble source, disassemble it in -a (reassemblable) mode, and
# assemble THAT -- the two objects must be byte-identical.  A disassembler that
# decoded an operand wrongly would produce assembly that reassembles to
# different bytes, which nothing short of the roundtrip catches.  On top of that
# we check the universe dimension: das must read every era's object format --
# the pre-4.0 16-byte inline-name symbol table as well as the 4.0+ string-table
# one -- including inside an archive, where the bug this suite was written for
# lived.
here=$(cd "$(dirname "$0")" && pwd); BIN=$(cd "$here/../../../bin" && pwd)
AS="$BIN/vax11-as" DAS="$BIN/vax11-das" LD="$BIN/vax11-ld" AR="$BIN/vax11-ar"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

cat > "$tmp/rt.s" <<'EOF'
	.globl	_add
_add:	.word	0
	addl3	4(ap),8(ap),r0
	movl	r0,_acc
	cmpl	r0,$10
	jgtr	_big
	pushal	_acc
	calls	$1,_use
	ret
_big:	movl	$1,r1
	ret
	.data
_acc:	.long	0
	.byte	1,2,3,4
EOF

# ---- 1: roundtrip -- as -> das -a -> as is byte-identical -----------------
"$AS" -o "$tmp/rt.o" "$tmp/rt.s" 2>/dev/null || { bad roundtrip "as failed"; }
if [ -f "$tmp/rt.o" ]; then
	"$DAS" -a "$tmp/rt.o" > "$tmp/rt.dis.s" 2>/dev/null
	"$AS" -o "$tmp/rt2.o" "$tmp/rt.dis.s" 2>"$tmp/e"
	if [ -f "$tmp/rt2.o" ] && cmp -s "$tmp/rt.o" "$tmp/rt2.o"; then
		ok roundtrip "as -> das -a -> as reproduces the object byte for byte"
	else
		bad roundtrip "reassembly differs: $(head -1 "$tmp/e")"
	fi
fi

# ---- 2: the disassembly names symbols and decodes operands ----------------
out=$("$DAS" "$tmp/rt.o" 2>/dev/null)
case $out in
*_add:*addl3*_big:*) ok decode "labels (_add/_big) and instructions (addl3, ...) resolve";;
*) bad decode "missing labels or instructions";;
esac

# ---- 3: a bare pre-4.0 object -- 16-byte INLINE-name symbol table ----------
# --std=32v emits the pre-flexnames object: a 16-byte nlist with the name in the
# entry and no string table.  das must read the inline name, not walk it as the
# 12-byte string-table form.
cat > "$tmp/g.s" <<'EOF'
	.globl	_gfun
_gfun:	.word	0
	movl	$7,r0
	ret
EOF
"$AS" --std=32v -o "$tmp/g.o" "$tmp/g.s" 2>/dev/null
"$DAS" "$tmp/g.o" 2>/dev/null | grep -q '^_gfun:' \
	&& ok oldsym "a 32V object's 16-byte inline-name symbol reads" \
	|| bad oldsym "inline-name symbol not read"

# ---- 4: pre-4.0 objects INSIDE an archive ---------------------------------
# The bug this suite exists for: das tested "does the file end right after the
# symtab" to spot the old format, which is false for every archive member but
# the last -- so a non-last 32V/3BSD member's inline symtab was read as the
# string-table form (garbage names, wrong text boundary).  The object end, not
# the file end, is the right bound.  Two members, and BOTH must resolve _gfun.
"$AS" --std=32v -o "$tmp/h.o" "$tmp/g.s" 2>/dev/null
( cd "$tmp" && rm -f a32.a && "$AR" rc a32.a g.o h.o ) 2>/dev/null
n=$("$DAS" -p "$tmp/a32.a" 2>/dev/null | grep -c '^_gfun:')
[ "$n" = 2 ] \
	&& ok ararchaic "both 32V archive members disassemble (object-end, not file-end)" \
	|| bad ararchaic "only $n/2 members resolved _gfun"

# ---- 5: the universe dimension -- das reads every era's native executable --
# vax11-ld now writes each era's native format (OMAGIC/NMAGIC/ZMAGIC, and the
# pre-4.0 inline symtab vs the 4.x string table).  das must disassemble all of
# them and label their symbols.
# Objects are universal (default format); ld converts the executable to native.
cat > "$tmp/s.s" <<'EOF'
	.globl	start
	.globl	_gfun
start:	.word	0
	calls	$0,_gfun
	ret
_gfun:	.word	0
	movl	$7,r0
	ret
EOF
"$AS" -o "$tmp/s.o" "$tmp/s.s" 2>/dev/null
eras=yes
for u in sys3 32v 3bsd bsd42 bsd43; do
	"$LD" --universe="$u" -o "$tmp/e.$u" -e start "$tmp/s.o" 2>/dev/null
	{ "$DAS" "$tmp/e.$u" 2>/dev/null | grep -q '^start:' \
	  && "$DAS" "$tmp/e.$u" 2>/dev/null | grep -q '^_gfun:'; } \
		|| { eras="$u did not resolve start/_gfun"; break; }
done
[ "$eras" = yes ] \
	&& ok universe "das disassembles ld's native output for sys3/32v/3bsd/bsd42/bsd43" \
	|| bad universe "$eras"

# ---- 6: ELF32-VAX relocatable object (as -melf) ---------------------------
# das reads ELF too, by filling the same segment/symbol globals from the section
# table.  A relocatable object has section-relative symbols and RELA relocs; both
# reloc forms must symbolize -- a named external (calls _ext) and a section
# reference resolved back to its symbol.  _d is a defined GLOBAL: as -melf spells
# that reference as a .data section reloc, and a listing must still print `_d',
# not a synthetic label of the wrong locality.
cat > "$tmp/ext.s" <<'EOF'
	.globl	_f
	.globl	_ext
	.globl	_d
_f:	.word	0
	calls	$0,_ext
	movl	_d,r0
	ret
	.data
_d:	.long	7
EOF
"$AS" -melf -o "$tmp/e.elf" "$tmp/ext.s" 2>/dev/null
o=$("$DAS" "$tmp/e.elf" 2>/dev/null)
case $o in
*"elf32-vax"*_f:*"calls	\$0,_ext"*"movl	_d,r0"*_d:*)
	ok elf "an ELF object decodes; external (_ext) and data (_d) relocs symbolize";;
*) bad elf "ELF object not decoded/symbolized: $(printf '%s' "$o" | grep -E 'calls|movl' | head -1)";;
esac

# ---- 7: ELF32-VAX linked image (ld, program headers, stripped) ------------
# A linked ELF has no section headers -- only PT_LOAD segments and no symbols.
# das takes the segments from the program header and disassembles the text past
# the ELF-header preamble the load segment maps (phoff+phnum*phentsize), NOT from
# the entry -- so a routine placed BEFORE the entry is still decoded.  _early
# (its distinctive `mnegl') sits ahead of the entry _start; both must appear.
cat > "$tmp/x.s" <<'EOF'
	.globl	_early
	.globl	_start
_early:	.word	0
	mnegl	$5,r0
	ret
_start:	.word	0
	calls	$0,_early
	ret
EOF
"$AS" -melf -o "$tmp/x.elf" "$tmp/x.s" 2>/dev/null
if "$LD" --universe=netbsd -e _start -o "$tmp/lk.elf" "$tmp/x.elf" 2>/dev/null \
   && [ "$(od -An -c -N4 "$tmp/lk.elf" | tr -d ' ')" = "177ELF" ]; then
	d=$("$DAS" "$tmp/lk.elf" 2>/dev/null)
	{ printf '%s' "$d" | grep -qE '[[:space:]]mnegl[[:space:]]' \
	  && printf '%s' "$d" | grep -qE '[[:space:]]calls[[:space:]]'; } \
		&& ok elflink "a linked stripped ELF decodes its code, including before the entry" \
		|| bad elflink "linked ELF code not fully decoded (pre-entry _early missing?)"
else
	ok elflink "skipped (ld produced no ELF)"
fi

# ---- 8: ELF32-VAX with a segment vaddr GAP --------------------------------
# das places data at Tsize (right after text) for a.out and for our own
# page-contiguous ELF, but a THIRD-PARTY ELF can leave a real gap between the
# text and data vaddrs.  das's data base is therefore explicit (data_vaddr -
# text_vaddr), not assumed.  mkgap.py hand-builds an ELF with text @0x1000 and
# data @0x8000 whose one `movl _dat,r0' reaches across the gap; it must resolve
# to `_dat', not a raw address.  (No tool here lays out a non-contiguous ELF, so
# the fixture is crafted.)
if command -v python3 >/dev/null 2>&1; then
	python3 "$here/mkgap.py" "$tmp/gap.elf" >/dev/null 2>&1
	"$DAS" "$tmp/gap.elf" 2>/dev/null | grep -qE '[[:space:]]movl[[:space:]]+_dat,' \
		&& ok elfgap "a text->data reference across a segment vaddr gap resolves to _dat" \
		|| bad elfgap "gapped-ELF data reference not resolved: $("$DAS" "$tmp/gap.elf" 2>/dev/null | grep -m1 movl)"
else
	ok elfgap "skipped (no python3 to build the fixture)"
fi

# ---- 9: NetBSD/OpenBSD MID-tagged a.out -----------------------------------
# The pre-ELF NetBSD/OpenBSD format packs MID_VAX into a BIG-ENDIAN first word
# and maps the 32-byte header as the head of the text segment (image at 0x1000).
# das must decode the midmag, normalize that load base to its 0-based model, and
# still label symbols and resolve the pc-relative call across the header.
"$LD" --universe=openbsd -o "$tmp/mt" -e start "$tmp/s.o" 2>/dev/null
{ "$DAS" "$tmp/mt" 2>/dev/null | grep -q '^start:' \
  && "$DAS" "$tmp/mt" 2>/dev/null | grep -q 'calls	\$0,_gfun'; } \
	&& ok midtag "das decodes a MID_VAX-tagged image and resolves its call" \
	|| bad midtag "MID-tagged a.out not read"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
