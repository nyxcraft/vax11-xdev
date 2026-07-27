#!/bin/sh
# Stage-2 build: compile 3BSD's own pcc with our cross toolchain, into a VAX
# executable.  3BSD assembly is preprocessed by cpp before as -- doprnt.s uses
# `#define flags r10' -- which is why every .s goes through cpp here too.
# no set -e: the assembler exits nonzero on warnings (.align 3 in doprnt.s)
B=/home/su-nkisseberth/vax11-unix-xdev/bin
M=$HOME/bsd/3bsd/usr/src/cmd/mip; P=$HOME/bsd/3bsd/usr/src/cmd/pcc
L=$HOME/bsd/3bsd/usr/src/libc
INC="-I$P -I$M -I$HOME/bsd/3bsd/usr/include"
D=$(pwd)/obj; rm -rf "$D"; mkdir -p "$D"

cc_() {  # cc_ SRC NAME [extra-includes]
	$B/vax11-cpp $INC $3 -Dvax -DASSTRINGS -DSTABDOT "$1" > "$D/$2.i" 2>/dev/null
	$B/vax11-pcc < "$D/$2.i" > "$D/$2.s" 2>"$D/$2.err"
	$B/vax11-as -o "$D/$2.o" "$D/$2.s" 2>/dev/null
}
as_() {  # as_ SRC NAME -- through cpp first, as 3BSD's build does
	$B/vax11-cpp "$1" > "$D/$2.i" 2>/dev/null
	$B/vax11-as -o "$D/$2.o" "$D/$2.i" 2>/dev/null
}

for n in cgram xdefs scan pftn trees optim reader match allo comm1; do cc_ $M/$n.c $n; done
for n in code local local2 order table rodata;              do cc_ $P/$n.c $n; done
for n in printf fprintf sprintf freopen ungetc filbuf flsbuf data rdwr fdopen; do
	cc_ $L/stdio/$n.c l_$n "-I$HOME/bsd/3bsd/usr/include"
done
for n in atof strcmp ctype_ malloc isatty strout; do cc_ $(ls $L/gen/$n.c $L/stdio/$n.c 2>/dev/null|head -1) l_$n "-I$HOME/bsd/3bsd/usr/include"; done
as_ $L/stdio/doprnt.s l_doprnt
as_ $L/csu/crt0.s crt0
as_ $L/crt/cerror.s cerror
as_ $L/sys/sbrk.s sbrk
as_ $L/gen/abort.s abort
for n in gtty; do as_ $L/sys/$n.s $n; done
for n in write read open close exit lseek creat unlink; do as_ $L/sys/$n.s $n; done
echo "objects: $(ls $D/*.o | wc -l)"
