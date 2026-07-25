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

# Pinned SHA-512 of the NetBSD 10.0/vax sets, verified against the mirror's
# published .../sets/SHA512 at import.  apsim runs guest binaries with the host
# user's privileges (README: "apsim is not a sandbox"), so a mirror compromise
# or a truncated download must NOT silently feed altered binaries to it -- every
# set is checked against the value committed here, freshly fetched or not.
expected_sha512() { # set.tgz -> pinned digest ("" if unknown)
	case "$1" in
	rescue.tgz) echo af9ef50f74b255a27ffa602f954e7dc857aef768ef42b9adc6042dfaad2215e21b01ef600f0414524c19fc29e4cef6d7c236f28132217467ef6c3735889aedee ;;
	base.tgz)   echo ce372bab7ed35c6dd23e6a96e8956ad4ca7ed1b62fa0638fc9c0bcdd3d5d072b8eb7ef5f2f02060da7584394e96e1f6101969d775de83755af43beaa079f302e ;;
	comp.tgz)   echo b2f22e6c8596b3cc8aa93e2bac4a6a7a2e09a9ba8cb5285414a3d99dc2e4ea269fcfb884d05e82e34516af7920e80a2b38c9a6ebe99323ccb28d14af902434a4 ;;
	etc.tgz)    echo 52e336ce0ad27496358e40d28ce8e1ae552f33d5904187f8ab3f415a3a9d5088ed820ccfc521dff5ffb56d1aa09771cd78df95c6c35f7df851b0fa3969cfe02f ;;
	*)          echo "" ;;
	esac
}

sha512_of() { # file -> hex digest (portable across the usual host tools)
	if command -v sha512sum >/dev/null 2>&1; then sha512sum "$1" | awk '{print $1}'
	elif command -v shasum >/dev/null 2>&1; then shasum -a 512 "$1" | awk '{print $1}'
	else openssl dgst -sha512 "$1" | awk '{print $NF}'; fi
}

verify() { # set.tgz -- abort (and drop the file) on any mismatch
	want=$(expected_sha512 "$1")
	if [ -z "$want" ]; then
		echo "no pinned checksum for $1 -- refusing to use an unverified set" >&2
		exit 1
	fi
	got=$(sha512_of "$sets/$1")
	if [ "$got" != "$want" ]; then
		echo "CHECKSUM MISMATCH for $1:" >&2
		echo "  expected $want" >&2
		echo "  got      $got" >&2
		echo "removing the bad file; re-run to re-download." >&2
		rm -f "$sets/$1"
		exit 1
	fi
}

fetch() { # set.tgz
	if [ ! -f "$sets/$1" ]; then
		echo "fetching $1 ..."
		curl -fL --retry 3 -o "$sets/$1.part" "$mirror/$1"
		mv "$sets/$1.part" "$sets/$1"
	fi
	verify "$1" # every time: catches a corrupted or tampered local copy too
}

extract() { # set.tgz destdir marker-path-within-destdir
	if [ ! -e "$2/$3" ]; then
		echo "extracting $1 -> $2 ..."
		mkdir -p "$2"
		# device-node / dangling-symlink warnings are harmless as non-root, so
		# they are hidden; a REAL extraction failure is caught by the marker.
		tar -C "$2" -xzf "$sets/$1" 2>/dev/null || true
		if [ ! -e "$2/$3" ]; then
			echo "extract of $1 did not produce $3 (truncated/unreadable archive)" >&2
			exit 1
		fi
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
