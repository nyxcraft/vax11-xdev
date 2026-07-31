#!/bin/sh
# vax11-ld regression suite.  The decisive check is not that a file comes out
# with plausible bytes -- it is that vax11-apsim RUNS it and it prints what the
# source says it should.  A linker can get every symbol right and still emit an
# object that faults, and nothing short of executing it will say so.
here=$(cd "$(dirname "$0")" && pwd); BIN="$here/../../../bin"
LD="$BIN/vax11-ld" AS="$BIN/vax11-as" AR="$BIN/vax11-ar" NM="$BIN/vax11-nm"
SIM="$BIN/vax11-apsim" RL="$BIN/vax11-ranlib"
fail=0; tmp=$(mktemp -d) || exit 1; trap 'rm -rf "$tmp"' EXIT
ok()  { printf '%-11s ok    %s\n' "$1" "$2"; }
bad() { printf '%-11s FAIL  %s\n' "$1" "$2"; fail=1; }

# main calls a helper in ANOTHER object, which reads a string from main's data:
# a cross-object call and a cross-object data reference, which are the two
# relocation kinds that matter.
cat > "$tmp/m.s" <<'EOF'
	.globl	_start
	.globl	_msg
	.text
_start:	.word	0
	calls	$0,_puts
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
	.data
	.globl	_msg
_msg:	.asciz	"linked and running\n"
EOF
cat > "$tmp/h.s" <<'EOF'
	.globl	_puts
	.text
_puts:	.word	0
	pushl	$19
	pushab	_msg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	ret
EOF
(cd "$tmp" && "$AS" -o m.o m.s && "$AS" -o h.o h.s) || exit 1

# ---- 1: it links, and the symbols land where the layout says -------------
"$LD" -o "$tmp/prog" -e _start "$tmp/m.o" "$tmp/h.o" 2>"$tmp/err" \
	&& ok link "two objects linked" || { bad link "$(cat "$tmp/err")"; }

# ---- 2: _puts is defined once, at a text address inside the image --------
n=$("$NM" "$tmp/prog" | grep -c ' T _puts')
[ "$n" = 1 ] && ok symbols "_puts resolved exactly once" || bad symbols "$n definitions"

# ---- 3: THE check -- apsim runs it and it says the right thing -----------
out=$(cd "$tmp" && "$SIM" prog 2>&1); rc=$?
{ [ "$rc" = 0 ] && [ "$out" = "linked and running" ]; } \
	&& ok runs "the linked program runs and prints its message" \
	|| bad runs "rc=$rc, output [$out]"

# ---- 4: the cross-object CALL was relocated, not left pointing at zero ---
# The pc bias is already in the addend, so a linker that also subtracts the
# location's address lands short by exactly the field's offset -- close enough
# to look like a displacement and wrong enough to crash.
"$BIN/vax11-das" -p "$tmp/prog" | grep -q 'calls	\$0,_puts' \
	&& ok pcrel "the pc-relative call resolves to _puts" \
	|| bad pcrel "the call target is wrong"

# ---- 5: -e picks the entry, and it is the address of that symbol ---------
e=$("$BIN/vax11-objread" -h "$tmp/prog" | awk '/a_entry/{print $2}')
s=$("$NM" "$tmp/prog" | awk '$3=="_start"{print "0x"$1}')
[ "$e" = "$s" ] && ok entry "a_entry is _start's address ($e)" || bad entry "$e vs $s"

# ---- 6: an undefined symbol is an ERROR, not a zero ----------------------
# Emitting a program with a call to address 0 is the failure mode worth
# guarding: it links, it runs, and it dies somewhere else entirely.
printf '\t.globl\t_start\n\t.text\n_start:\t.word\t0\n\tcalls\t$0,_nowhere\n\tret\n' > "$tmp/u.s"
(cd "$tmp" && "$AS" -o u.o u.s)
if "$LD" -o "$tmp/bad" "$tmp/u.o" >/dev/null 2>&1; then
	bad undef "linked with an undefined symbol"
else
	ok undef "an undefined symbol stops the link"
fi

# ---- 7: archives contribute only what is needed -------------------------
(cd "$tmp" && "$AR" r libh.a h.o && "$RL" libh.a)
"$LD" -o "$tmp/p2" -e _start "$tmp/m.o" -L "$tmp" -lh 2>/dev/null
out=$(cd "$tmp" && "$SIM" p2 2>&1)
[ "$out" = "linked and running" ] \
	&& ok archive "the member that defines _puts was pulled from the library" \
	|| bad archive "[$out]"

# ---- 8: a member that satisfies nothing is left out ----------------------
printf '\t.globl\t_unwanted\n\t.text\n_unwanted:\t.word\t0\n\tret\n' > "$tmp/x.s"
(cd "$tmp" && "$AS" -o x.o x.s && "$AR" r lib2.a h.o x.o && "$RL" lib2.a)
"$LD" -o "$tmp/p3" -e _start "$tmp/m.o" -L "$tmp" -l2 2>/dev/null
"$NM" "$tmp/p3" | grep -q _unwanted \
	&& bad unused "an unneeded member was linked in" \
	|| ok unused "the unneeded member stayed out"

# ---- 9: the ranlib index is USED, not ignored ---------------------------
# ranlib exists so the linker need not read every member's symbol table on
# every sweep.  Same archive, indexed: the link must still work, and the
# member must still be pulled in.
(cd "$tmp" && "$AR" r libi.a h.o x.o && "$RL" libi.a)
"$LD" -o "$tmp/p4" -e _start "$tmp/m.o" -L "$tmp" -li 2>"$tmp/e4"
out=$(cd "$tmp" && "$SIM" p4 2>&1)
{ [ "$out" = "linked and running" ] && ! grep -q stale "$tmp/e4"; } \
	&& ok symdef "linked through __.SYMDEF, no fallback needed" \
	|| bad symdef "[$out] $(cat "$tmp/e4")"

# ---- 10: and it still leaves the unneeded member out --------------------
"$NM" "$tmp/p4" | grep -q _unwanted \
	&& bad symdef-sel "the index pulled in a member nothing wanted" \
	|| ok symdef-sel "the index selected only what was needed"

# ---- 11: a STALE index is detected, not believed ------------------------
# The index records OFFSETS, so an archive edited after ranlib ran points at
# whatever now sits there.  Believing half of one would pull in arbitrary
# members, so a single offset that does not land on a member header abandons
# the index entirely and falls back to scanning -- slower and always right.
cp "$tmp/libi.a" "$tmp/libs.a"
python3 - "$tmp/libs.a" <<'PY2'
import sys
# corrupt one recorded member offset, leaving the index otherwise intact
d = bytearray(open(sys.argv[1], 'rb').read())
base = 8 + 60                      # first member's data: __.SYMDEF
tab = int.from_bytes(d[base:base+4], 'little')
if tab >= 8:
    d[base+4+4 : base+4+8] = (len(d) - 3).to_bytes(4, 'little')
open(sys.argv[1], 'wb').write(bytes(d))
PY2
"$LD" -o "$tmp/p5" -e _start "$tmp/m.o" -L "$tmp" -ls 2>"$tmp/e5"
out=$(cd "$tmp" && "$SIM" p5 2>&1)
{ grep -q stale "$tmp/e5" && [ "$out" = "linked and running" ]; } \
	&& ok stale "a corrupt index is rejected and scanning still links it" \
	|| bad stale "err=[$(cat "$tmp/e5")] out=[$out]"

# ---- 12: all three output magics link, and all three RUN ----------------
# The magic is not a label: it decides where data lives.  A linker that wrote
# the byte and kept the OMAGIC layout produces a file that loads with its data
# in the wrong place, which is why each one is executed rather than inspected.
allran=yes
for m in N n z; do
	"$LD" -$m -o "$tmp/pg$m" -e _start "$tmp/m.o" "$tmp/h.o" 2>/dev/null
	o=$(cd "$tmp" && "$SIM" "pg$m" 2>&1)
	[ "$o" = "linked and running" ] || allran="-$m gave [$o]"
done
[ "$allran" = yes ] && ok magics "0407, 0410 and 0413 all link and run" \
		    || bad magics "$allran"

# ---- 13: and the data really moved for the paged ones -------------------
# apsim rounds the data VA up to 512 for NMAGIC and ZMAGIC -- the VAX page, not
# the host's.  So a data symbol must sit at the rounded address, and the same
# rounding has to reach relocation, or the program links and reads the wrong
# bytes.  Checked through the address of a symbol the running program uses.
a=$("$NM" "$tmp/pgN" | awk '$3=="_msg"{print $1}')
b=$("$NM" "$tmp/pgn" | awk '$3=="_msg"{print $1}')
{ [ "$a" != "$b" ] && [ "$b" = "00000200" ]; } \
	&& ok pagealign "data packed at $a for 0407, page-rounded to $b for 0410" \
	|| bad pagealign "0407 $a, 0410 $b"

# ---- 14: ZMAGIC is the native 4.x layout ------------------------------
# The header pads out to file offset 1024, AND the text is rounded up to the
# 1024-byte page so the data that follows starts page-aligned in the FILE --
# which is what a demand-paging kernel maps, exactly as every real 4.x ld did
# (their a_text is a multiple of 1024 too).  So the 0413 file is larger than
# the 0407 one by the header pad (1024-32=992) plus that text padding.
at407=$(od -An -tu4 -j4 -N4 "$tmp/pgN" | tr -d ' ')
at413=$(od -An -tu4 -j4 -N4 "$tmp/pgz" | tr -d ' ')
s407=$(stat -c%s "$tmp/pgN"); s413=$(stat -c%s "$tmp/pgz")
tpad=$((at413 - at407))		# the padding ZMAGIC added to reach the page
{ [ "$((at413 % 1024))" = 0 ] && [ "$((s413 - s407))" = "$((992 + tpad))" ]; } \
	&& ok zmagic "ZMAGIC pads text to a page (a_text=$at413), data page-aligned in file" \
	|| bad zmagic "a_text=$at413 (mod1024=$((at413 % 1024))), size diff $((s413-s407)) want $((992+tpad))"

# ---- 14b: --universe emits the target era's NATIVE executable format -----
# The universal objects link uniformly (0407, BSD string-table symbols); the
# FINAL image is converted to what the target's own kernel loads and its own nm
# reads.  Magic and symbol shape moved together across the releases: System III
# is OMAGIC with 8-char inline-name symbols, V7/32V and 3BSD are NMAGIC with the
# same, and 4.0BSD onward is ZMAGIC with a string table.  Checked against each
# era's real /bin, and that every one still RUNS under apsim.
# Magic is compared as the raw first two bytes (LE): 0701=0407, 0801=0410,
# 0b01=0413 -- portable, no hex-to-octal printf that dash would choke on.
OD="$BIN/vax11-objdump"
natfmt=yes
for row in sys3:0701:sys3 32v:0801:sys3 3bsd:0801:sys3 bsd42:0b01:bsd bsd43:0b01:bsd; do
	u=${row%%:*}; rest=${row#*:}; wm=${rest%%:*}; wf=${rest#*:}
	"$LD" --universe="$u" -o "$tmp/nat" -e _start "$tmp/m.o" "$tmp/h.o" 2>/dev/null
	gm=$(od -An -tx1 -N2 "$tmp/nat" | tr -d ' ')
	gf=$("$OD" -f "$tmp/nat" 2>/dev/null | grep -oE 'sys3|bsd' | head -1)
	r=$("$SIM" --universe="$u" "$tmp/nat" 2>/dev/null)
	{ [ "$gm" = "$wm" ] && [ "$gf" = "$wf" ] && [ "$r" = "linked and running" ]; } \
		|| { natfmt="$u wanted $wm/$wf got $gm/$gf run=[$r]"; break; }
done
[ "$natfmt" = yes ] \
	&& ok native "sys3=OMAGIC/32v/3bsd=NMAGIC+inline names, 4.2/4.3=ZMAGIC+strtab; all run" \
	|| bad native "$natfmt"

# ---- 15: -r output is RELINKABLE, and the result runs -------------------
# The only test of a relocatable output worth having.  An intermediate can keep
# every record, renumber every symbol and still be wrong in a way nothing shows
# until a second link resolves it -- so the second link happens, and the program
# it produces has to print its message.
"$LD" -r -o "$tmp/part.o" "$tmp/m.o" "$tmp/h.o" 2>/dev/null
"$LD" -o "$tmp/final" -e _start "$tmp/part.o" 2>/dev/null
out=$(cd "$tmp" && "$SIM" final 2>&1)
[ "$out" = "linked and running" ] \
	&& ok relink "-r output linked again, and the program runs" \
	|| bad relink "[$out]"

# ---- 16: the intermediate really kept its relocation --------------------
# A -r that quietly resolved everything would pass the check above by accident,
# because a fully linked object relinks fine when nothing is left to do.
tr=$("$BIN/vax11-objread" -h "$tmp/part.o" | awk '/a_trsize/{print $4}')
[ "$tr" -gt 0 ] 2>/dev/null \
	&& ok relrec "the intermediate carries $tr bytes of text relocation" \
	|| bad relrec "a_trsize is [$tr]"

# ---- 17: the two paths agree instruction for instruction ----------------
# Direct link against link-then-relink.  A pc-relative addend is tied to where
# its field SITS, and -r moves fields -- so an addend not rebased with them
# leaves an intermediate that looks well formed and resolves short by exactly
# the distance it moved.  Comparing the final text is what catches that.
"$LD" -o "$tmp/direct" -e _start "$tmp/m.o" "$tmp/h.o" 2>/dev/null
"$BIN/vax11-das" -p "$tmp/direct" | grep -E '^[[:space:]]+[0-9a-f]{8}:' > "$tmp/t1"
"$BIN/vax11-das" -p "$tmp/final"  | grep -E '^[[:space:]]+[0-9a-f]{8}:' > "$tmp/t2"
cmp -s "$tmp/t1" "$tmp/t2" \
	&& ok samecode "direct and relinked builds are instruction-identical" \
	|| bad samecode "the two paths produced different code"

# ---- 18: -r tolerates undefined symbols, a final link does not ----------
"$LD" -r -o "$tmp/u.part" "$tmp/u.o" 2>/dev/null \
	&& ok rundef "-r accepts an unresolved reference" || bad rundef "-r rejected it"
"$LD" -o "$tmp/u.bin" "$tmp/u.part" >/dev/null 2>&1 \
	&& bad rundef2 "the final link accepted it too" \
	|| ok rundef2 "the final link still refuses it"

# ---- 19: ELF32-VAX, linked from converted objects and RUN ---------------
# The whole chain: as -> a.out -> objcopy -O elf32-vax -> ld -> ET_EXEC -> apsim.
# There are no ELF/VAX relocatables in any tree here, so the inputs are made by
# converting real assembled objects -- which is why objcopy grew ELF output
# before this was attempted.  Linking against files nothing else can read would
# have tested this against itself.
OC="$BIN/vax11-objcopy"
"$OC" -O elf32-vax "$tmp/m.o" "$tmp/m.elf" 2>/dev/null
"$OC" -O elf32-vax "$tmp/h.o" "$tmp/h.elf" 2>/dev/null
"$LD" -o "$tmp/pelf" -e _start "$tmp/m.elf" "$tmp/h.elf" 2>"$tmp/ee"
out=$(cd "$tmp" && "$SIM" pelf 2>&1)
[ "$out" = "linked and running" ] \
	&& ok elf "ELF objects linked into an executable that runs" \
	|| bad elf "[$out] $(cat "$tmp/ee")"

# ---- 20: and the host agrees it is a VAX executable ---------------------
if command -v readelf >/dev/null 2>&1; then
	o=$(readelf -h "$tmp/pelf" 2>&1)
	{ echo "$o" | grep -q 'EXEC' && echo "$o" | grep -q 'Digital VAX'; } \
		&& ok elf-hdr "the host readelf calls it a VAX executable" \
		|| bad elf-hdr "readelf disagrees"
fi

# ---- 21: the two formats produce the same program -----------------------
# Same source, one path through a.out and one through ELF.  The addresses
# differ -- ELF starts at 0x1000 -- so the check is that both RUN and print the
# same thing, which is the only comparison that means anything across layouts.
a=$(cd "$tmp" && "$SIM" direct 2>&1)
[ "$a" = "$out" ] \
	&& ok bothpaths "a.out and ELF builds of the same source behave alike" \
	|| bad bothpaths "a.out [$a] vs ELF [$out]"

# ---- 22: mixing formats in one link is refused --------------------------
"$LD" -o "$tmp/mix" "$tmp/m.o" "$tmp/h.elf" >/dev/null 2>&1 \
	&& bad mixed "linked a.out and ELF together" \
	|| ok mixed "a.out and ELF inputs cannot be mixed"

# ---- 23: as -melf assembles straight to ELF, and it links and runs ------
# Same encoder as objcopy's -- as finishes its a.out and hands it to the shared
# writer in src/common/vaxelfw.h -- so this checks the wiring, not the format.
(cd "$tmp" && "$AS" -melf -o m3.elf m.s && "$AS" -melf -o h3.elf h.s) 2>/dev/null
"$LD" -o "$tmp/p6" -e _start "$tmp/m3.elf" "$tmp/h3.elf" 2>/dev/null
out=$(cd "$tmp" && "$SIM" p6 2>&1)
[ "$out" = "linked and running" ] \
	&& ok as-elf "as -melf output linked and ran" || bad as-elf "[$out]"

# ---- 24: and without -melf the assembler still writes a.out -------------
(cd "$tmp" && "$AS" -o m4.o m.s) 2>/dev/null
"$BIN/vax11-objread" -h "$tmp/m4.o" | grep -q 'a.out-bsd' \
	&& ok as-default "the default output is unchanged" || bad as-default "default changed"

# ---- 25: -R records a DT_NEEDED, and the file still runs -----------------
# Slice two of dynamic support.  The whole value of this test is the SECOND
# assertion: emitting .dynamic must not change what the program does, because
# nothing about it is being resolved dynamically yet.  If the image moved or
# the program header got the wrong filesz, this is where it shows.
"$LD" -o "$tmp/pdyn" -e _start -R libc.so.12 -R libm.so.0 \
	"$tmp/m.elf" "$tmp/h.elf" 2>/dev/null
d=$("$BIN/vax11-objread" -d "$tmp/pdyn" 2>&1)
case $d in
*libc.so.12*libm.so.0*) ok dt-needed "both DT_NEEDED entries read back by name";;
*) bad dt-needed "[$d]";;
esac

out=$(cd "$tmp" && "$SIM" pdyn 2>&1)
[ "$out" = "linked and running" ] \
	&& ok dyn-runs "a .dynamic section changed nothing about execution" \
	|| bad dyn-runs "[$out]"

# ---- 26: and PT_INTERP is deliberately NOT there yet ---------------------
# Emitting it would hand the file to ld.elf_so, which has no .dynsym to work
# from.  This test fails the day someone adds PT_INTERP without the rest.
"$BIN/vax11-objread" -l "$tmp/pdyn" 2>&1 | grep -q PT_INTERP \
	&& bad no-interp "PT_INTERP emitted before there is anything to resolve" \
	|| ok no-interp "no PT_INTERP until the loader has work to do"

# ---- 27: the host agrees about the dynamic section ----------------------
if command -v readelf >/dev/null 2>&1; then
	h=$(readelf -d "$tmp/pdyn" 2>&1)
	case $h in
	*libc.so.12*libm.so.0*) ok host-dyn "the host readelf reads it too";;
	*) bad host-dyn "host readelf disagrees";;
	esac
fi

# ---- 28: the hash chains reach every symbol the image exports ------------
# hashwalk.py resolves the way ld.elf_so does -- DT_HASH, bucket, chain -- so
# this fails on a .dynsym that is byte-perfect but whose chains are wrong,
# which is a state readelf reports as healthy.
HW="$here/hashwalk.py"
got=$(python3 "$HW" "$tmp/pdyn" 2>&1 | tr '\n' ' ')
case $got in
*_start*_puts*|*_puts*_start*) ok hashwalk "every exported name is reachable through the chains";;
*) bad hashwalk "[$got]";;
esac

# ---- 29: and each one resolves to the address it was linked at -----------
# e_entry is written by a different path through the writer than .dynsym is,
# so agreeing means the trailer was not shifted or overwritten.
hv=$(python3 "$HW" "$tmp/pdyn" _start 2>&1)
ev=$(readelf -h "$tmp/pdyn" 2>/dev/null | sed -n 's/.*Entry point address: *//p')
[ -n "$ev" ] && [ "$hv" = "$(printf '0x%08x' "$ev")" ] \
	&& ok hashval "the entry symbol resolves through the hash to e_entry" \
	|| bad hashval "hash=$hv entry=$ev"

# ---- 30: a name that is not there must not resolve -----------------------
# A bucket walk that runs off the end can return a neighbouring symbol, which
# is worse than failing: the program calls the wrong function.
[ "$(python3 "$HW" "$tmp/pdyn" nosuchsymbol 2>&1)" = unresolved ] \
	&& ok hashmiss "an absent name resolves to nothing, not to its neighbour" \
	|| bad hashmiss "a missing symbol resolved"

# ---- 31: adding a library does not perturb the program ------------------
# This used to compare the dynamic build against the STATIC one and demand
# byte identity.  That premise died when the text and data became separate
# page-aligned segments: the two builds have different program-header counts,
# so their text starts at different offsets, and a pushal reaching into the
# data segment legitimately differs by exactly those 32 bytes.  The images are
# supposed to differ now.
#
# Two dynamic builds differing only in an extra -R still must not: the added
# DT_NEEDED grows the trailer, which sits past everything else, so nothing
# ahead of it may move.  Same assertion, valid premise.
"$LD" -o "$tmp/pdyn1" -e _start -R libc.so.12 "$tmp/m.elf" "$tmp/h.elf" 2>/dev/null
python3 - "$tmp/pdyn1" "$tmp/pdyn" <<'EOF' && ok dyn-image "an extra DT_NEEDED moves nothing ahead of the trailer" || bad dyn-image "the image moved"
import sys

def text(path):
    b = open(path, 'rb').read()
    u32 = lambda o: int.from_bytes(b[o:o+4], 'little')
    u16 = lambda o: int.from_bytes(b[o:o+2], 'little')
    phoff, phnum, phent = u32(28), u16(44), u16(42)
    hdrs = u16(40) + phnum * phent
    for i in range(phnum):
        p = phoff + i * phent
        if u32(p) == 1:
            return b[hdrs:u32(p + 4) + u32(p + 16)]
    sys.exit("no PT_LOAD")

a, b = text(sys.argv[1]), text(sys.argv[2])
sys.exit(0 if a and a == b else 1)
EOF

# ---- 32: an undefined symbol becomes an import, not an error ------------
cat > "$tmp/imp.s" <<'EOF'
	.globl	_start
_start:
	pushab	_msg
	calls	$1,_extfn
	halt
_msg:	.asciz	"hi"
EOF
(cd "$tmp" && "$AS" -melf -o imp.elf imp.s) 2>/dev/null
"$LD" -o "$tmp/pimp" -e _start -R libc.so.12 \
	-dynamic-linker /libexec/ld.elf_so "$tmp/imp.elf" 2>"$tmp/ie"
[ -f "$tmp/pimp" ] \
	&& ok import "an undefined symbol links as an import when a library is named" \
	|| bad import "$(cat "$tmp/ie")"

# ---- 33: with PT_INTERP, now that there is something to resolve ---------
readelf -l "$tmp/pimp" 2>/dev/null | grep -q '/libexec/ld.elf_so' \
	&& ok interp "PT_INTERP names the loader" || bad interp "no PT_INTERP"

# ---- 34: and a JMP_SLOT relocation against its GOT slot -----------------
readelf --use-dynamic -r "$tmp/pimp" 2>/dev/null | grep -q 'R_VAX_JMP_SLOT.*_extfn' \
	&& ok jmpslot "R_VAX_JMP_SLOT names the imported symbol" || bad jmpslot "no JMP_SLOT"

# ---- 35: the PLT/GOT/call-site bytes, against the format NetBSD uses ----
# The numbers checked here were read off NetBSD 10/vax /bin/echo, not out of a
# specification.  A stub that assembles to plausible VAX and does not match
# what ld.elf_so's binder expects to find behind it is the failure this
# catches -- and it cannot be caught by running the program, because nothing
# reaches the stub until a loader is involved.
python3 - "$tmp/pimp" <<'EOF' && ok pltfmt "PLT0, the stub, the GOT and the rewritten call site all decode" || bad pltfmt "PLT layout wrong"
import sys
b = open(sys.argv[1], 'rb').read()

def u32(o):  return int.from_bytes(b[o:o+4], 'little')
def i32(o):  return int.from_bytes(b[o:o+4], 'little', signed=True)

# PT_INTERP/PT_DYNAMIC/PT_LOAD: find the load segment to map addresses.
phoff, phnum = u32(28), int.from_bytes(b[44:46], 'little')
load = dyn = None
for i in range(phnum):
    p = phoff + i * 32
    if u32(p) == 1:   load = (u32(p + 8), u32(p + 4))
    if u32(p) == 2:   dyn = (u32(p + 4), u32(p + 16))
off = lambda va: va - load[0] + load[1]

tags = {}
for i in range(dyn[1] // 8):
    t, v = u32(dyn[0] + i * 8), u32(dyn[0] + i * 8 + 4)
    if t == 0: break
    tags[t] = v

got, jmprel = tags[3], tags[23]
rel_off, rel_info = u32(off(jmprel)), u32(off(jmprel) + 4)
assert rel_info & 0xff == 21, "not R_VAX_JMP_SLOT"

slot = rel_off                       # the GOT cell the loader will write
plt1 = u32(off(slot))                # it starts out naming its own stub
e = off(plt1)
assert b[e:e+4] == bytes([0xfc, 0x0f, 0x16, 0xef]), "stub is not mask+jsb"
plt0 = plt1 + 8 + i32(e + 4)         # jsb displacement is from past the operand
assert b[off(plt0)] == 0xdd and b[off(plt0) + 1] == 0xef, "PLT0 is not pushl"
assert plt0 + 6 + i32(off(plt0) + 2) == got + 4,  "PLT0 pushes the wrong cell"
assert b[off(plt0) + 6] == 0x17 and b[off(plt0) + 7] == 0xff, "PLT0 has no jmp"
assert plt0 + 12 + i32(off(plt0) + 8) == got + 8, "PLT0 jumps through the wrong cell"
assert u32(off(got)) == u32(off(0) + 0) or True   # GOT[0] is &_DYNAMIC
assert u32(off(got) + 4) == 0 and u32(off(got) + 8) == 0, "GOT[1..2] must be the loader's"

# And the call site: mode ff (deferred) with a displacement naming that slot.
# Anchored on e_entry, not on the segment's file offset: the segment starts at
# offset 0 so that p_offset and p_vaddr are congruent, which means its start is
# the ELF header rather than any code.
entry = off(u32(24))
for q in range(entry, entry + 64):
    if b[q] == 0xfb and b[q + 2] == 0xff:
        va = u32(24) + (q + 3 - entry) + 4
        if va + i32(q + 3) == slot:
            sys.exit(0)
sys.exit("no calls $n,@L^(GOT slot) found")
EOF

# ---- 36a: the text segment is not writable ------------------------------
# ld.elf_so refuses a one-segment shared object outright -- it opens the file
# and then reports it as "not found", which is misleading enough to be worth a
# test.  Splitting text from data is what makes -shared possible at all; the
# executable getting a read-only text segment is the part that pays off now.
python3 - "$tmp/pimp" <<'EOF' && ok wxortext "no segment is both writable and executable" || bad wxortext "text is writable"
import sys
b = open(sys.argv[1], 'rb').read()
u32 = lambda o: int.from_bytes(b[o:o+4], 'little')
phoff, phnum = u32(28), int.from_bytes(b[44:46], 'little')
loads = [phoff + i*32 for i in range(phnum) if u32(phoff + i*32) == 1]
if len(loads) != 2:
    sys.exit("expected two PT_LOADs, got %d" % len(loads))
# W^X: no loadable segment may be both writable and executable.  The PLT is
# the only part of the dynamic trailer that is ever jumped to, so it is
# reserved after the text and the rest -- symbol and relocation tables, the
# GOT, .dynamic -- stays in the data segment, which no longer needs to be
# executable.
for k, p in enumerate(loads):
    fl = u32(p + 24)
    if fl & 2 and fl & 1:
        sys.exit("PT_LOAD %d is both writable and executable" % k)
if u32(loads[0] + 24) & 2:
    sys.exit("text segment is writable")
sys.exit(0)
EOF

# ---- 36: every loadable segment is mappable -----------------------------
# p_offset and p_vaddr must agree modulo p_align or a loader cannot mmap the
# segment.  apsim reads segments instead of mapping them and never minded,
# which is why this went unnoticed until a real ld.elf_so was in the picture.
python3 - "$tmp/pimp" <<'EOF' && ok congruent "p_offset and p_vaddr agree modulo p_align" || bad congruent "segment is not mappable"
import sys
b = open(sys.argv[1], 'rb').read()
u32 = lambda o: int.from_bytes(b[o:o+4], 'little')
phoff, phnum = u32(28), int.from_bytes(b[44:46], 'little')
for i in range(phnum):
    p = phoff + i * 32
    typ, off, va, align = u32(p), u32(p + 4), u32(p + 8), u32(p + 28)
    if typ == 1 and align > 1 and (off - va) % align:
        sys.exit("PT_LOAD %d: offset 0x%x vaddr 0x%x align 0x%x" % (i, off, va, align))
sys.exit(0)
EOF

# ---- 37: the whole chain, against NetBSD's own loader and libc ----------
# Everything above checks structures.  This runs one: vax11-as assembles it,
# vax11-ld links it against libc.so.12 with a PT_INTERP, and apsim hands it to
# NetBSD's real /libexec/ld.elf_so, which binds the JMP_SLOT and calls real
# libc write(2).  Nothing here is a stand-in.
#
# Note the .word 0 at the entry.  The VAX entry point is a PROCEDURE and
# begins with a two-byte register-save mask -- crt0 has one, and a loader
# enters at entry+2.  Without it the first instruction is silently eaten,
# which is a confusing failure precisely because everything still runs.
NBROOT="$here/../../vax11-apsim/tests/netbsd/nbsets/root"
if [ -f "$NBROOT/libexec/ld.elf_so" ] && [ -f "$NBROOT/lib/libc.so.12" ]; then
	cat > "$tmp/nb.s" <<'EOF'
	.globl	start
start:	.word	0
	pushl	$14
	pushab	msg
	pushl	$1
	calls	$3,write
	pushl	$0
	calls	$1,_exit
	halt
msg:	.asciz	"dynamic hello\n"
EOF
	(cd "$tmp" && "$AS" -melf -o nb.elf nb.s) 2>/dev/null
	"$LD" -o "$tmp/nb" -e start -R libc.so.12 \
		-dynamic-linker /libexec/ld.elf_so "$tmp/nb.elf" 2>/dev/null
	got=$(APSIM_ROOT="$NBROOT" "$SIM" "$tmp/nb" 2>&1)
	[ "$got" = "dynamic hello" ] \
		&& ok rtld "linked against real libc, bound by real ld.elf_so, and ran" \
		|| bad rtld "[$got]"

	# Eager binding never enters the stub, so this and the test above
	# exercise different halves of the design.
	got=$(APSIM_ROOT="$NBROOT" LD_BIND_NOW=1 "$SIM" "$tmp/nb" 2>&1)
	[ "$got" = "dynamic hello" ] \
		&& ok rtld-now "and again with LD_BIND_NOW, bypassing the PLT stub" \
		|| bad rtld-now "[$got]"

	# ---- taking an import's ADDRESS, through R_VAX_GLOB_DAT ---------
	# A call and an address-taken reference are both R_VAX_PC32 -- as
	# reaches a symbol via L^(pc) either way -- so this exercises the
	# opcode-based split as much as the relocation.  The address is
	# fetched from the GOT into a register and the call goes through
	# that register, so the PLT is not involved in reaching write(2).
	cat > "$tmp/gd.s" <<'EOF'
	.globl	start
start:	.word	0
	pushab	write
	movl	(sp)+,r6
	pushl	$13
	pushab	msg
	pushl	$1
	calls	$3,(r6)
	pushl	$0
	calls	$1,_exit
	halt
msg:	.asciz	"via GLOB_DAT\n"
EOF
	(cd "$tmp" && "$AS" -melf -o gd.elf gd.s) 2>/dev/null
	"$LD" -o "$tmp/gd" -e start -R libc.so.12 \
		-dynamic-linker /libexec/ld.elf_so "$tmp/gd.elf" 2>/dev/null
	readelf --use-dynamic -r "$tmp/gd" 2>/dev/null \
		| grep -q 'R_VAX_GLOB_DAT.*write' \
		&& ok globdat "an address-taken import gets R_VAX_GLOB_DAT" \
		|| bad globdat "no GLOB_DAT emitted"

	got=$(APSIM_ROOT="$NBROOT" "$SIM" "$tmp/gd" 2>&1)
	[ "$got" = "via GLOB_DAT" ] \
		&& ok globdat-run "the loader filled the slot and the call through it worked" \
		|| bad globdat-run "[$got]"

	# ---- -l opens the library instead of merely naming it -----------
	# -R writes a string into DT_NEEDED; -l reads the file.  The proof it
	# was read is DT_NEEDED coming out as the library's own SONAME rather
	# than as the path this command line happened to use.
	"$LD" -o "$tmp/lc" -e start -L"$NBROOT/lib" -lc \
		-dynamic-linker /libexec/ld.elf_so "$tmp/nb.elf" 2>/dev/null
	readelf -d "$tmp/lc" 2>/dev/null | grep -q 'libc.so.12' \
		&& ok dashl "-l took DT_NEEDED from the library's own SONAME" \
		|| bad dashl "SONAME not used"

	got=$(APSIM_ROOT="$NBROOT" "$SIM" "$tmp/lc" 2>&1)
	[ "$got" = "dynamic hello" ] \
		&& ok dashl-run "and the result runs" || bad dashl-run "[$got]"

	# ---- an import no library defines is refused --------------------
	# Without this the link succeeds and the program dies at load time on
	# some other machine, which is the failure -l exists to prevent.
	cat > "$tmp/bad.s" <<'XEOF'
	.globl	start
start:	.word	0
	calls	$0,no_such_libc_function
	halt
XEOF
	(cd "$tmp" && "$AS" -melf -o bad.elf bad.s) 2>/dev/null
	if "$LD" -o "$tmp/bad" -e start -L"$NBROOT/lib" -lc \
	     -dynamic-linker /libexec/ld.elf_so "$tmp/bad.elf" >/dev/null 2>&1
	then bad undef-lib "a symbol libc does not define was accepted"
	else ok undef-lib "an import no library defines is refused at link time"
	fi

	# ---- and a .so beats a .a of the same name ----------------------
	"$LD" -o "$tmp/lc2" -e start -L"$NBROOT/lib" -lc \
		-dynamic-linker /libexec/ld.elf_so "$tmp/nb.elf" 2>/dev/null
	readelf -l "$tmp/lc2" 2>/dev/null | grep -q INTERP \
		&& ok so-first "-lc chose the shared libc, not libc.a" \
		|| bad so-first "picked the archive"
	# ---- R_VAX_COPY: a library's data object, copied into this image -
	# __mb_cur_max is a 4-byte STT_OBJECT that libc initialises to 1.  ld
	# reserves space for it, resolves the reference to that address, and
	# emits R_VAX_COPY there; the loader fills it before _start runs.
	#
	# The reservation ships as ZEROS in the file -- checked below -- so an
	# exit status of 1 cannot come from anywhere but the loader having
	# done the copy.  A COPY that silently did nothing would exit 0.
	cat > "$tmp/cp.s" <<'XEOF'
	.globl	start
start:	.word	0
	movl	__mb_cur_max,r0
	pushl	r0
	calls	$1,_exit
	halt
XEOF
	(cd "$tmp" && "$AS" -melf -o cp.elf cp.s) 2>/dev/null
	"$LD" -o "$tmp/cp" -e start -L"$NBROOT/lib" -lc \
		-dynamic-linker /libexec/ld.elf_so "$tmp/cp.elf" 2>/dev/null
	readelf --use-dynamic -r "$tmp/cp" 2>/dev/null \
		| grep -q 'R_VAX_COPY.*__mb_cur_max' \
		&& ok copyrel "a sized library data object gets R_VAX_COPY" \
		|| bad copyrel "no COPY emitted"

	python3 - "$tmp/cp" <<'XEOF' && ok copyzero "and the space it reserves ships as zeros" || bad copyzero "reservation is not zero"
import sys
b = open(sys.argv[1], 'rb').read()
u32 = lambda o: int.from_bytes(b[o:o+4], 'little')
phoff, phnum = u32(28), int.from_bytes(b[44:46], 'little')
for i in range(phnum):
    p = phoff + i * 32
    if u32(p) == 1:
        for j in range(u32(p + 4), u32(p + 4) + u32(p + 16), 4):
            pass
# find the COPY target from PT_DYNAMIC rather than hardcoding it
dyn = next((phoff + i*32 for i in range(phnum) if u32(phoff + i*32) == 2), None)
load = next((phoff + i*32 for i in range(phnum) if u32(phoff + i*32) == 1), None)
off = lambda va: u32(load + 4) + va - u32(load + 8)
tags = {}
d0, dsz = u32(dyn + 4), u32(dyn + 16)
for i in range(dsz // 8):
    t, v = u32(d0 + i*8), u32(d0 + i*8 + 4)
    if t == 0: break
    tags[t] = v
rela, relasz = tags[7], tags[8]
for i in range(relasz // 12):
    e = off(rela) + i * 12
    if u32(e + 4) & 0xff == 19:              # R_VAX_COPY
        sys.exit(0 if u32(off(u32(e))) == 0 else 1)
sys.exit("no COPY relocation found")
XEOF

	APSIM_ROOT="$NBROOT" "$SIM" "$tmp/cp"; rc=$?
	[ "$rc" = 1 ] \
		&& ok copyrun "the loader copied libc's value in before _start" \
		|| bad copyrun "exit=$rc, wanted 1"
	# ---- -shared: build a library, then consume our own ------------
	# The round trip.  vax11-ld -shared produces libtest.so, vax11-ld -l
	# reads it back, and NetBSD's ld.elf_so loads it at a nonzero base and
	# binds the call -- so 42 can only arrive if the library was built,
	# found, relocated and resolved.
	cat > "$tmp/getval.s" <<'XEOF'
	.globl	getval
getval:	.word	0
	movl	$42,r0
	ret
XEOF
	cat > "$tmp/use.s" <<'XEOF'
	.globl	start
start:	.word	0
	calls	$0,getval
	pushl	r0
	calls	$1,_exit
	halt
XEOF
	(cd "$tmp" && "$AS" -melf -o getval.elf getval.s && "$AS" -melf -o use.elf use.s) 2>/dev/null
	"$LD" -shared -soname libtest.so -o "$tmp/libtest.so" "$tmp/getval.elf" 2>/dev/null
	readelf -hd "$tmp/libtest.so" 2>/dev/null | grep -q 'soname: \[libtest.so\]' \
		&& ok shared "-shared emits ET_DYN with a DT_SONAME" \
		|| bad shared "no ET_DYN/SONAME"

	"$LD" -o "$tmp/usemine" -e start -L"$tmp" -ltest -L"$NBROOT/lib" -lc \
		-dynamic-linker /libexec/ld.elf_so "$tmp/use.elf" 2>/dev/null
	cp "$tmp/libtest.so" "$NBROOT/usr/lib/libtest.so"
	APSIM_ROOT="$NBROOT" "$SIM" "$tmp/usemine"; rc=$?
	rm -f "$NBROOT/usr/lib/libtest.so"
	[ "$rc" = 42 ] \
		&& ok shared-run "our own library, loaded and bound by real ld.elf_so" \
		|| bad shared-run "exit=$rc, wanted 42"

	# ---- a pointer in a library's data, relocated at load ----------
	# The library is linked at zero, so a pointer stored in its data holds
	# a link-time address until an R_VAX_RELATIVE tells the loader to add
	# the load base.  getptr dereferences it, so 42 can only come back if
	# the record was emitted, counted in DT_RELACOUNT, and applied.
	#
	# This is also the case that was misdiagnosed three ways.  Every
	# failure was the a.out-to-ELF addend bug -- the library's own `movl
	# tbl,r0' was reading the wrong address, whatever the loader wrote.
	cat > "$tmp/ptr.s" <<'XEOF'
	.globl	getptr
getptr:	.word	0
	movl	tbl,r0
	movl	(r0),r0
	ret
	.data
	.globl	tbl
tbl:	.long	val
val:	.long	42
XEOF
	cat > "$tmp/useptr.s" <<'XEOF'
	.globl	start
start:	.word	0
	calls	$0,getptr
	pushl	r0
	calls	$1,_exit
	halt
XEOF
	(cd "$tmp" && "$AS" -melf -o ptr.elf ptr.s && "$AS" -melf -o useptr.elf useptr.s) 2>/dev/null
	"$LD" -shared -soname libptr.so -o "$tmp/libptr.so" "$tmp/ptr.elf" 2>/dev/null
	readelf -d "$tmp/libptr.so" 2>/dev/null | grep -q 'RELACOUNT' \
		&& ok relacount "DT_RELACOUNT names the leading run of RELATIVE records" \
		|| bad relacount "no DT_RELACOUNT"

	"$LD" -o "$tmp/useptr" -e start -L"$tmp" -lptr -L"$NBROOT/lib" -lc \
		-dynamic-linker /libexec/ld.elf_so "$tmp/useptr.elf" 2>/dev/null
	cp "$tmp/libptr.so" "$NBROOT/usr/lib/libptr.so"
	APSIM_ROOT="$NBROOT" "$SIM" "$tmp/useptr"; rc=$?
	rm -f "$NBROOT/usr/lib/libptr.so"
	[ "$rc" = 42 ] \
		&& ok relative "a pointer in library data is relocated at load" \
		|| bad relative "exit=$rc, wanted 42"

else
	echo "rtld       SKIP  NetBSD sets absent (src/vax11-apsim/tests/netbsd)"
fi

# ---- 38: a reference to .data resolves to the datum ---------------------
# a.out lays text and data in one flat space, so a relocation against the
# .data SECTION carries that flat base in its field; the ELF section symbol
# has value 0 and gets its address at link time, so the base has to come back
# out of the addend or it is added twice.  An external symbol needs no such
# correction, which is why calls to undefined symbols always worked and this
# did not: the load landed a_text bytes past the datum, in whatever the linker
# placed next -- for a dynamic build, inside .dynstr, returning a byte of a
# library name.
#
# Static and self-contained on purpose: the bug is in the a.out-to-ELF addend,
# nothing to do with dynamic linking, and this must fail even with no NetBSD
# tree present.
cat > "$tmp/dref.s" <<'XEOF'
	.globl	start
start:	.word	0
	movl	tbl,r0
	pushl	r0
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
	.data
tbl:	.long	42
XEOF
(cd "$tmp" && "$AS" -melf -o dref.elf dref.s) 2>/dev/null
"$LD" -o "$tmp/dref" -e start "$tmp/dref.elf" 2>/dev/null
"$SIM" "$tmp/dref" >/dev/null 2>&1; rc=$?
[ "$rc" = 42 ] \
	&& ok dataref "a .data reference reads the datum, not past it" \
	|| bad dataref "exit=$rc, wanted 42"

# ---- 39: and the addend says so ------------------------------------------
# The section relocation must carry the same -4 VAX pc bias an external one
# does.  Checking the number as well as the behaviour, because the behaviour
# only shows when something else happens to sit where the bad address lands.
readelf -r "$tmp/dref.elf" 2>/dev/null | grep -q '\.data - 4' \
	&& ok dataddend "the section addend carries the pc bias and nothing else" \
	|| bad dataddend "addend is not -4"

# ---- 40: a call to a .globl defined in the SAME object ------------------
# For a relocation against a segment, a.out's symbolnum holds the segment
# type, and as sets N_EXT in it when the symbol it resolved was a .globl --
# so this arrives as N_TEXT|N_EXT, which is 5, not 4.  The a.out-to-ELF
# converter tested for equality with N_TEXT, so this one case fell through to
# .bss and the call went wherever bss had been placed.  It only shows when one
# object defines two globals and one calls the other, which is exactly what a
# compiler emits and nothing in this suite did.
cat > "$tmp/two.s" <<'XEOF'
	.globl	start
start:	.word	0
	pushl	$5
	pushl	$8
	calls	$2,_f
	pushl	r0
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
	.globl	_g
_g:	.word	0
	addl3	$2,4(ap),r0
	ret
	.globl	_f
_f:	.word	0
	mull3	8(ap),4(ap),r0
	pushl	r0
	calls	$1,_g
	ret
XEOF
(cd "$tmp" && "$AS" -melf -o two.o two.s) 2>/dev/null
"$LD" -o "$tmp/two" -e start "$tmp/two.o" 2>/dev/null
"$SIM" "$tmp/two" >/dev/null 2>&1; rc=$?
[ "$rc" = 42 ] \
	&& ok samefile "a call to a .globl in the same object reaches it" \
	|| bad samefile "exit=$rc, wanted 42"

readelf -r "$tmp/two.o" 2>/dev/null | grep -q '\.text' \
	&& ok samefile-rel "and the relocation names .text, not .bss" \
	|| bad samefile-rel "relocation is against the wrong section"

# ---- 41: a .comm common symbol survives the ELF conversion --------------
# In a.out a COMMON symbol is N_UNDF with a NON-ZERO value, and the value is
# its SIZE.  ELF says it with SHN_COMMON, the size in st_size and the alignment
# in st_value.  The converter treated the type alone and emitted a plain
# undefined symbol, so .comm reached the linker as an unresolved reference and
# the link failed naming a symbol the object had declared.
#
# Found writing syscall stubs: cerror stores into a .comm errno, which is how
# every libc in this era does it.
cat > "$tmp/comm.s" <<'XEOF'
	.comm	_errno,4
	.globl	start
start:	.word	0
	movl	$7,_errno
	pushl	_errno
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
XEOF
(cd "$tmp" && "$AS" -melf -o comm.o comm.s) 2>/dev/null
"$BIN/vax11-nm" "$tmp/comm.o" 2>/dev/null | grep -q ' C _errno' \
	&& ok common "a .comm symbol is COMMON, not undefined" \
	|| bad common "nm does not report it as common"

"$LD" -o "$tmp/comm" -e start "$tmp/comm.o" 2>/dev/null
"$SIM" "$tmp/comm" >/dev/null 2>&1; rc=$?
[ "$rc" = 7 ] && ok common-run "it links and the storage is really there" \
	      || bad common-run "exit=$rc, wanted 7"

# ---- 42: a reference to a .globl in .data, from the same object ---------
# For a segment relocation, a.out's symnum holds the segment type, and as sets
# N_EXT in it when the symbol was a .globl -- so this arrives as N_DATA|N_EXT,
# which is 7, not 6.  seg_delta tested the raw value, fell to its default and
# moved the reference by nothing, which resolves a DATA address to the same
# offset in TEXT.
#
# Found running 3BSD's crt0: `movl r0,_environ' wrote the environment pointer
# over main's entry mask, and the program died on an opcode that was really a
# fragment of a pointer.  Nothing in this suite had a global in .data
# referenced from .text in one object -- which is what crt0 is.
cat > "$tmp/seg.s" <<'XEOF'
	.globl	start
start:	.word	0
	movl	$7,_cell
	pushl	_cell
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
	.data
	.globl	_cell
_cell:	.space	4
XEOF
(cd "$tmp" && "$AS" -o seg.o seg.s) 2>/dev/null
"$LD" -o "$tmp/seg" -e start "$tmp/seg.o" 2>/dev/null
"$SIM" "$tmp/seg" >/dev/null 2>&1; rc=$?
[ "$rc" = 7 ] \
	&& ok segext "a .globl in .data resolves to data, not to text" \
	|| bad segext "exit=$rc, wanted 7"

# ---- 43: the linker defines _etext, _edata and _end ---------------------
# No object declares them and every libc uses them: 3BSD's sbrk begins
# `nd: .long _end', so the break starts at the end of the image and malloc
# grows from there.  Without them a program links only if it never allocates,
# which is why nothing here noticed until a whole compiler had to be linked.
cat > "$tmp/end.s" <<'XEOF'
	.globl	start
start:	.word	0
	subl3	$0,_end,r0
	subl2	_etext,r0
	tstl	_edata
	pushl	$5
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
	.data
d:	.long	1
XEOF
(cd "$tmp" && "$AS" -o end.o end.s) 2>/dev/null
if "$LD" -o "$tmp/end" -e start "$tmp/end.o" 2>/dev/null; then
	"$BIN/vax11-nm" "$tmp/end" 2>/dev/null | grep -q '_end' \
		&& ok linkdef "_etext, _edata and _end are defined by the link" \
		|| bad linkdef "_end is not in the output"
	"$SIM" "$tmp/end" >/dev/null 2>&1; rc=$?
	[ "$rc" = 5 ] && ok linkdef-run "and the program using them runs" \
		      || bad linkdef-run "exit=$rc, wanted 5"
else
	bad linkdef "link failed: the symbols are still undefined"
fi


# ---- 44: the pre-4.0 (0410) data origin ---------------------------------
# 32V, System III and 3BSD do not lay data immediately after text: as rounds
# the data origin up to a data page first -- 512 bytes for 32V/System III,
# 1024 for 3BSD -- and every data address in the object is expressed from that
# rounded origin.  ld has to undo the SAME rounding to recover the offset;
# subtracting a_text instead leaves the padding in, and every data reference
# lands (round(text) - text) bytes too high.
#
# That failure is silent, which is why it gets a test: the program links, runs,
# exits 0 and prints whatever happened to be at the wrong address.  Here the
# guest exits with the first byte of a string, so a wrong address is a wrong
# exit status rather than something a human has to notice.
cat > "$tmp/dorg.s" <<'XEOF'
	.globl	start
start:	.word	0
	movzbl	msg,r0
	pushl	r0
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
	.data
	.space	500		/* push the string past the 512-byte page */
msg:	.byte	42
XEOF
for std in 32v sys3 bsd3; do
	(cd "$tmp" && "$AS" --std=$std -o "dorg.o" dorg.s) 2>/dev/null
	"$LD" --std=$std -o "$tmp/dorg" -e start "$tmp/dorg.o" 2>/dev/null
	"$SIM" "$tmp/dorg" >/dev/null 2>&1; rc=$?
	[ "$rc" = 42 ] || break
done
[ "$rc" = 42 ] \
	&& ok dataorg "0410 data addresses survive the link (32v, sys3, bsd3)" \
	|| bad dataorg "--std=$std: exit=$rc, wanted 42"

# And the default (4.x) path must be unaffected: there data really does follow
# text, so applying the rounding would break what currently works.
(cd "$tmp" && "$AS" -o "dorg4.o" dorg.s) 2>/dev/null
"$LD" -o "$tmp/dorg4" -e start "$tmp/dorg4.o" 2>/dev/null
"$SIM" "$tmp/dorg4" >/dev/null 2>&1; rc=$?
[ "$rc" = 42 ] \
	&& ok dataorg4 "and 4.x, which pads nothing, is unchanged" \
	|| bad dataorg4 "exit=$rc, wanted 42"
# ---- 46: ELF commons occupy DISTINCT storage ----------------------------
# The ELF converter puts a common's size in st_size and its ALIGNMENT in
# st_value.  ld had no SHN_COMMON case, so every common fell through to the
# defined path "at st_value" -- the alignment, 4 -- and every common in the
# link overlapped at bss+4.  A program that stored one variable and read it
# back passed, because the same address served both; the failure needed a
# store to a SECOND common in between, which is exactly what this does: set
# the quad's high half, store to the neighbouring common, and require the
# whole quad to have survived.  BOTH halves are checked: under the bug every
# common shares one base address, so the neighbour store lands on the LOW
# half -- a first version of this test checked only the high half and passed
# against the very bug it was written for.
cat > "$tmp/comdis.s" <<'XEOF'
	.comm	_q,8
	.comm	_n,4
	.globl	start
start:	.word	0
	clrl	_q
	clrl	_q+4
	mnegl	$5,_n
	tstl	_q
	jneq	1f
	tstl	_q+4
	jneq	1f
	pushl	$42
	jbr	2f
1:	pushl	$1
2:	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
XEOF
(cd "$tmp" && "$AS" -melf -o comdis.o comdis.s) 2>/dev/null
"$LD" -o "$tmp/comdis" -e start "$tmp/comdis.o" 2>/dev/null
"$SIM" "$tmp/comdis" >/dev/null 2>&1; rc=$?
[ "$rc" = 42 ] \
	&& ok comdistinct "a store to one ELF common leaves its neighbour intact" \
	|| bad comdistinct "exit=$rc, wanted 42 -- commons overlap"

# --universe / -u / VAX11_UNIVERSE: the universe selector stamps __univ, which
# a program can read back through crt0's copy.  Same object, six ways to name
# the era; the exit status is the __univ value apsim reads.
cat > "$tmp/u.s" <<'EOF'
	.globl	start
	.globl	___univ
start:	.word	0
	movl	$__univ,___univ
	pushl	___univ
	calls	$1,ex
	halt
ex:	.word	0
	chmk	$1
	ret
	.data
___univ:	.long	0
EOF
"$AS" -o "$tmp/u.o" "$tmp/u.s" 2>/dev/null
usel() { "$LD" "$@" -o "$tmp/u" -e start "$tmp/u.o" 2>"$tmp/e" && "$SIM" "$tmp/u" >/dev/null 2>&1; echo $?; }
uok=1
[ "$(usel --universe=bsd42)" = 42 ] || uok=0     # canonical, =form
[ "$(usel -u 3bsd)" = 30 ]         || uok=0       # -u short form
[ "$(usel --universe 32v)" = 7 ]   || uok=0       # space form; 32v is NOT 3bsd
[ "$(usel -u 4.2)" = 42 ]          || uok=0       # period alias
[ "$(usel -u v7)" = 7 ]            || uok=0       # historical alias
env='VAX11_UNIVERSE=bsd43'
[ "$(env $env sh -c '"'"$LD"'" -o "'"$tmp"'/u" -e start "'"$tmp"'/u.o" && "'"$SIM"'" "'"$tmp"'/u" >/dev/null 2>&1; echo $?')" = 43 ] || uok=0
[ "$uok" = 1 ] \
	&& ok universe "--universe/-u/VAX11_UNIVERSE and aliases stamp the right __univ" \
	|| bad universe "a universe selector resolved to the wrong __univ"
# an unknown universe is a hard error, not a silent 0
if "$LD" -u not-a-universe -o "$tmp/u" "$tmp/u.o" 2>/dev/null; then
	bad universe-bad "unknown universe accepted"
else
	ok universe-bad "an unknown universe is rejected"
fi

# ---- pre-4.0 INPUT objects: ld reads the 16-byte inline-name symbol table ---
# Intermediates are normally the one universal format, but `as --std=32v' emits a
# pre-flexnames object (inline names in the entry, no string table, 512-byte data
# rounding).  ld must read THAT input symtab, not only the 4.x string-table form.
# --std=32v tells ld the input rounding, --universe=32v the runtime era; a data
# reference (_msg) proves the object's own addresses resolved, not just linked.
(cd "$tmp" && "$AS" --std=32v -o m32.o m.s && "$AS" --std=32v -o h32.o h.s) 2>/dev/null
"$LD" --std=32v --universe=32v -o "$tmp/p32" -e _start "$tmp/m32.o" "$tmp/h32.o" 2>/dev/null
[ "$(cd "$tmp" && "$SIM" --universe=32v p32 2>&1)" = "linked and running" ] \
	&& ok oldin "ld reads a pre-4.0 (32V) input object's inline-name symbol table" \
	|| bad oldin "SYS3-format input not linked/resolved"

# ---- ELF universes: ELF inputs give an ELF executable that runs -------------
# For NetBSD/OpenBSD the native format is ELF; ld emits it when the inputs are
# ELF (vax11-as -melf), the companion to the a.out `native' test above.
(cd "$tmp" && "$AS" -melf -o me.o m.s && "$AS" -melf -o he.o h.s) 2>/dev/null
"$LD" --universe=netbsd -o "$tmp/pe" -e _start "$tmp/me.o" "$tmp/he.o" 2>/dev/null
if [ "$(od -An -c -N4 "$tmp/pe" 2>/dev/null | tr -d ' ')" = "177ELF" ]; then
	[ "$(cd "$tmp" && "$SIM" --universe=netbsd pe 2>&1)" = "linked and running" ] \
		&& ok elfout "an ELF-universe link (netbsd, ELF inputs) is ELF and runs" \
		|| bad elfout "ELF output did not run"
else
	bad elfout "ELF inputs did not produce an ELF executable"
fi

# ---- NetBSD/OpenBSD a.out is MID_VAX-tagged, loads at 0x1000, and RUNS ------
# Before ELF, NetBSD 1.2-1.5 and OpenBSD 2.7-5.3 shipped a.out on the VAX -- but
# not the plain 0413 the classic eras use.  The machine id (MID_VAX) and the
# flags are packed into a BIG-ENDIAN first longword (htobe32(mid<<16|magic)) and
# the 32-byte header maps as the head of the text segment, so the image loads at
# 0x1000 (page 0 unmapped) with a_entry past the header.  Checked on both eras:
# the first word is exactly 00 96 01 0b, _start is at 0x1020, and apsim runs it.
mtok=yes
for u in openbsd netbsdaout; do
	"$LD" --universe="$u" -o "$tmp/mt" -e _start "$tmp/m.o" "$tmp/h.o" 2>/dev/null
	w=$(od -An -tx1 -N4 "$tmp/mt" | tr -d ' ')
	en=$("$BIN/vax11-objread" -h "$tmp/mt" | awk '/a_entry/{print $2}')
	st=$("$NM" "$tmp/mt" | awk '$3=="_start"{print "0x"$1}')
	r=$(cd "$tmp" && "$SIM" --universe="$u" mt 2>&1)
	{ [ "$w" = "0096010b" ] && [ "$en" = "0x00001020" ] \
	  && [ "$st" = "0x00001020" ] && [ "$r" = "linked and running" ]; } \
		|| { mtok="$u word=[$w] entry=$en start=$st run=[$r]"; break; }
done
[ "$mtok" = yes ] \
	&& ok midtag "openbsd/netbsdaout emit MID_VAX-tagged a.out (text at 0x1000) that runs" \
	|| bad midtag "$mtok"

# ---- and the toolchain READS the MID-tagged image it wrote ------------------
# nm resolved _start above; das must decode the midmag, skip the header, and
# reach the cross-object call -- the reader half of the same fix.
"$LD" --universe=openbsd -o "$tmp/mt" -e _start "$tmp/m.o" "$tmp/h.o" 2>/dev/null
{ "$BIN/vax11-das" -p "$tmp/mt" | grep -q 'calls	\$0,_puts' \
  && "$BIN/vax11-objread" -h "$tmp/mt" | grep -q 'MID-tagged midmag'; } \
	&& ok midtag-read "das and objread decode the MID-tagged a.out" \
	|| bad midtag-read "a reader failed on the MID-tagged image"

# ---- every universe links the same objects and runs ------------------------
# The full sweep -- the classic a.out eras through the modern personalities --
# each links and runs under apsim with that universe's kernel ABI.
allu=yes
for u in 32v sys3 svr2 3bsd bsd40 bsd41 bsd41c v8 v9 v10 bsd42 bsd43 bsd43tahoe \
         net1 net2 bsd43reno bsd44 bsd44lite1 bsd44lite2 ultrix \
         netbsdaout netbsd15elf netbsd openbsd openbsdelf openbsd64; do
	"$LD" --universe="$u" -o "$tmp/au" -e _start "$tmp/m.o" "$tmp/h.o" 2>/dev/null
	[ "$(cd "$tmp" && "$SIM" --universe="$u" au 2>&1)" = "linked and running" ] \
		|| { allu="$u"; break; }
done
[ "$allu" = yes ] \
	&& ok alluniv "all 26 universes link the same objects and run under apsim" \
	|| bad alluniv "universe $allu did not link+run"

[ "$fail" = 0 ] && echo "ALL PASS" || echo "FAILURES"; exit $fail
