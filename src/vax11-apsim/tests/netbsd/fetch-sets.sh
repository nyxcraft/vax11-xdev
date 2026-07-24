#!/bin/sh
# fetch-sets.sh -- download + extract the genuine NetBSD 10.0/vax binary sets
# that the opt-in dynamic and gdb tests in rescue.sh need, and apply the one
# fixup that isn't obvious.  Idempotent: re-running skips work already done.
#
# Everything lands under ./nbsets/ (gitignored).  The sets total ~146 MB
# compressed (rescue 3.5, base 46, comp 95, etc 0.7) and a few hundred MB
# extracted; rescue+base cover the static+dynamic tests, comp adds gdb, and
# etc supplies /etc/pwd.db so nvi's getpwuid() succeeds (the vi test otherwise
# drops into an interactive "user not found" recovery prompt and desyncs).
#
# After it runs, it prints the exact env vars to hand rescue.sh, e.g.:
#   NBRESCUE=.../rescue-set/rescue NBROOT=.../root NBGDB=.../root ./rescue.sh
#
# Override the download location with NBSETS=<dir>; the mirror with NBMIRROR=.
set -e
here=$(cd "$(dirname "$0")" && pwd)
sets=${NBSETS:-$here/nbsets}
mirror=${NBMIRROR:-https://cdn.netbsd.org/pub/NetBSD/NetBSD-10.0/vax/binary/sets}
mkdir -p "$sets"

fetch() { # set.tgz
	if [ ! -f "$sets/$1" ]; then
		echo "fetching $1 ..."
		curl -fL --retry 3 -o "$sets/$1.part" "$mirror/$1"
		mv "$sets/$1.part" "$sets/$1"
	fi
}

extract() { # set.tgz destdir marker-path-within-destdir
	if [ ! -e "$2/$3" ]; then
		echo "extracting $1 -> $2 ..."
		mkdir -p "$2"
		# device-node / dangling-symlink warnings are harmless as non-root
		tar -C "$2" -xzf "$sets/$1" 2>/dev/null || true
	fi
}

fetch rescue.tgz
fetch base.tgz
fetch comp.tgz
fetch etc.tgz

extract rescue.tgz "$sets/rescue-set" rescue/echo
extract base.tgz   "$sets/root"       libexec/ld.elf_so
extract comp.tgz   "$sets/root"       usr/bin/gdb
extract etc.tgz    "$sets/root"       etc/pwd.db

# Fixup: gdb's ELF interpreter is /usr/libexec/ld.elf_so, shipped as a symlink
# to the ABSOLUTE /libexec/ld.elf_so.  On the host that symlink dangles -- the
# host kernel follows it to the host's own /libexec, not into the guest root
# (the APSIM_ROOT absolute-symlink case), so gdb's interp won't resolve.
# Replace it with a real copy.
ldso=$sets/root/usr/libexec/ld.elf_so
if [ -L "$ldso" ] || [ ! -e "$ldso" ]; then
	mkdir -p "$sets/root/usr/libexec"
	rm -f "$ldso"
	cp "$sets/root/libexec/ld.elf_so" "$ldso"
	echo "fixed up $ldso (real copy, not the dangling absolute symlink)"
fi

cat <<EOM

sets ready under $sets
run the full rescue suite (static + dynamic + gdb) with:

  NBRESCUE=$sets/rescue-set/rescue NBROOT=$sets/root NBGDB=$sets/root $here/rescue.sh
EOM
