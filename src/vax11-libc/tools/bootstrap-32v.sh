#!/bin/sh
# Stage-2 build for 32V: 32V's own pcc, libc and crt0, compiled by our cross
# toolchain into a VAX executable.  Assembly goes through cpp first, as the
# original build did.
B=/home/su-nkisseberth/vax11-unix-xdev/bin
R=$HOME/unix/32v/usr/src
M=$R/cmd/mip; P=$R/cmd/pcc; L=$R/libc
INC="-I$P -I$M -I$HOME/unix/32v/usr/include"
D=$(pwd)/obj; rm -rf "$D"; mkdir -p "$D"
cc_() { $B/vax11-cpp $INC $3 -Dvax "$1" > "$D/$2.i" 2>/dev/null
        $B/vax11-pcc < "$D/$2.i" > "$D/$2.s" 2>"$D/$2.err"
        $B/vax11-as -o "$D/$2.o" "$D/$2.s" 2>/dev/null; }
as_() { $B/vax11-cpp "$1" > "$D/$2.i" 2>/dev/null
        $B/vax11-as -o "$D/$2.o" "$D/$2.i" 2>/dev/null; }
# cgram.c is regenerated from 32V's cgram.y by bison: the shipped cgram.c is
# hand-modified to read AT&T yacc's external tables (yyact, yypact, ...) from a
# rodata.c that this distribution does not carry, and bison does not produce
# those names.  Regenerating gives a self-contained parser instead.
# cgram.c and rodata.c are produced the way 32V produced them: its own yacc
# binary, run under apsim, then the :yyfix split.  Bison cannot substitute --
# 32V's cgram.c reads AT&T yacc's external tables (yyact, yypact, ...) and no
# modern yacc emits those names, and bison's own output uses an enum that a
# 1978 compiler cannot parse.
cc_ $(pwd)/cgram32v.c cgram
cc_ $(pwd)/rodata.c rodata
for n in xdefs scan pftn trees optim reader match allo comm1; do cc_ $M/$n.c $n; done
for n in code local local2 order table; do cc_ $P/$n.c $n; done
for n in printf fprintf sprintf freopen filbuf flsbuf data rdwr fdopen strout ungetc; do
	cc_ $L/stdio/$n.c l_$n "-I$HOME/unix/32v/usr/include"
done
for n in atof strcmp ctype_ malloc isatty; do cc_ $L/gen/$n.c l_$n "-I$HOME/unix/32v/usr/include"; done
as_ $L/stdio/doprnt.s l_doprnt
as_ $L/csu/crt0.s crt0
as_ $L/crt/cerror.s cerror
as_ $L/sys/sbrk.s sbrk
for n in write read open close exit lseek creat unlink; do as_ $L/sys/$n.s $n; done
echo "objects: $(ls $D/*.o 2>/dev/null | wc -l)"
