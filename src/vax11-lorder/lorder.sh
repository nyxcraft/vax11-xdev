#!/bin/sh
#
# vax11-lorder -- list dependencies among VAX object files.
#
# A port of 4.4BSD's lorder.sh (8.1, 6/6/93) with nm replaced by vax11-nm.  It
# is a shell script there and stays one here: the only part that has to know
# about the VAX is reading the symbol tables, and vax11-nm already does that.
#
# Output is pairs for tsort(1): "file file" so an object with no dependencies
# still survives the sort, and "file otherfile" when file references a symbol
# otherfile defines.
#
#	vax11-lorder *.o | tsort
#
# WHY THIS EXISTS.  A linker with a symbol index does not care what order an
# archive's members are in -- vax11-ld reads __.SYMDEF, and sweeps repeatedly
# when there is none.  The period linkers do care: System III's ld, and the V7
# and 32V ones, make ONE sequential pass and pull a member only if something is
# undefined by the time they reach it.  Their archives have no index to consult
# (the old 16-bit format, ARMAG 0177545, has nowhere to put one), so the order
# of members IS the dependency information.  Getting it wrong does not fail at
# archive time; it fails at link time with undefined symbols that are plainly
# present in the library.
#
# So this is for building archives to be consumed by a period linker running
# under vax11-apsim, and it is what the original build scripts call by name --
# System III's libc.rc is
#
#	ar rv libc.a `lorder *.o | sed 's/^ *//' |
#		sort | comm -23 - order.out | cat order.in - | tsort`
#
# which can now be followed as written.
#
# tsort is NOT provided here.  It is pure text processing with nothing
# target-specific about it, and every POSIX system already has one; lorder is
# the half that has to read VAX objects.

# Find vax11-nm the way vax11-cc finds its passes: as a sibling of this script,
# with the family prefix taken from our own name, so a copy installed as
# foo-lorder uses foo-nm.  $NM overrides.  No absolute path is compiled in.
if [ -n "$NM" ]; then
	PATH_NM=$NM
else
	_self=$0
	case $_self in
	*/*) _dir=${_self%/*}/ ;;
	*)   _dir= ;;
	esac
	_base=${_self##*/}
	case $_base in
	*-*) _pfx=${_base%-*}- ;;
	*)   _pfx= ;;
	esac
	PATH_NM=$_dir$_pfx"nm"
	[ -x "$PATH_NM" ] || PATH_NM=${_pfx}nm	# fall back to $PATH
fi

case $# in
0)	echo "usage: vax11-lorder file ..." >&2; exit 1 ;;
1)	echo "$1 $1"; exit 0 ;;	# one file: just name it twice
esac

R=$(mktemp) || exit 1
S=$(mktemp) || { rm -f "$R"; exit 1; }
trap 'rm -f "$R" "$S"' 0 1 2 3 13 15

# A line ending in ':' introduces an object; echo it twice so a file that
# neither defines nor references anything still reaches tsort.  " T " and " D "
# are definitions, " U " references.  vax11-nm -go prefixes every line with
# "file:", which is what makes the join below possible.
"$PATH_NM" -go "$@" | sed "
	/:\$/ {
		s/://
		s/.*/& &/
		p
		d
	}
	/ [TD] / {
		s/:.* [TD] / /
		w $S
		d
	}
	/ U / {
		s/:.* U / /
		w $R
	}
	d
"

# Join references against definitions on the symbol, printing the two files.
# BSD wrote `sort +1' and `join -j 2'; both spellings were withdrawn from
# POSIX, so the modern equivalents are used and the result is the same.
sort -k2 "$R" -o "$R"
sort -k2 "$S" -o "$S"
join -1 2 -2 2 -o 1.1,2.1 "$R" "$S"
