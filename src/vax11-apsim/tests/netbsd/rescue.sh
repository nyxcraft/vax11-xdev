#!/bin/sh
# Run genuine NetBSD 10/vax /rescue applets under apsim.  Opt-in: the 6.8 MB
# statically-linked crunchgen binary is not shipped here.  Point NBRESCUE at an
# extracted rescue directory (the applets are hardlinks to one ELF32-VAX binary):
#
#   curl -LO https://cdn.netbsd.org/pub/NetBSD/NetBSD-10.0/vax/binary/sets/rescue.tgz
#   mkdir rescue && bsdtar -C rescue -xf rescue.tgz
#   NBRESCUE=$PWD/rescue ./rescue.sh
#
# Verifies the applets that work end-to-end today (byte I/O + stat); computed-
# number formatting (expr/ls) is a known milestone-3 gap (64-bit soft divide).
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$here/../../../.." && pwd)/bin
APSIM=${APSIM:-$bin/vax11-apsim}
R=${NBRESCUE:-$here/rescue}

if [ ! -e "$R/echo" ]; then
	echo "SKIP: no NetBSD rescue set at '$R' (set NBRESCUE=<dir>; see header)"; exit 0
fi

fail=0
check(){ # description expected_rc expected_out  --  args...
	desc=$1; erc=$2; eout=$3; shift 3
	out=$(timeout 15 "$APSIM" "$@" 2>/dev/null); rc=$?
	if [ "$rc" = "$erc" ] && [ "$out" = "$eout" ]; then echo "ok    $desc"
	else echo "FAIL  $desc: rc=$rc out=[$out] (want rc=$erc out=[$eout])"; fail=1; fi
}
check "echo hi"        0 "hi"           "$R/echo" hi
check "echo multi"     0 "a b c"        "$R/echo" a b c
check "test 1=1"       0 ""             "$R/test" 1 = 1
check "test 1=2"       1 ""             "$R/test" 1 = 2
check "test -d /"      0 ""             "$R/test" -d /
check "expr 6 * 7"     0 "42"           "$R/expr" 6 "*" 7
check "expr 100 + 23"  0 "123"          "$R/expr" 100 + 23
check "sh arithmetic"  0 "42"           "$R/sh" -c 'echo $((6*7))'
check "ksh arithmetic" 0 "42"           "$R/ksh" -c 'echo $((6*7))'
check "hostname"       0 "$(hostname)"  "$R/hostname"

# df: header + one /dev/ra0a line mounted on /
got=$(timeout 15 "$APSIM" "$R/df" 2>/dev/null | awk 'NR==2{print $1, $NF}')
if [ "$got" = "/dev/ra0a /" ]; then echo "ok    df (getvfsstat90)"
else echo "FAIL  df: got [$got]"; fail=1; fi

# cat a real host file: must exit 0 and reproduce it byte-for-byte
if [ -r /etc/shells ]; then
	want=$(cat /etc/shells); got=$(timeout 15 "$APSIM" "$R/cat" /etc/shells 2>/dev/null)
	if [ "$got" = "$want" ]; then echo "ok    cat /etc/shells (byte-exact)"
	else echo "FAIL  cat /etc/shells differs"; fail=1; fi
fi

# ls of a directory with known contents (getdents30 + fts + fchdir)
tmpd=$(mktemp -d); : > "$tmpd/alpha"; : > "$tmpd/beta"; : > "$tmpd/gamma"
got=$(timeout 15 "$APSIM" "$R/ls" "$tmpd" 2>/dev/null | tr '\n' ' ')
if [ "$got" = "alpha beta gamma " ]; then echo "ok    ls (getdents/fts)"
else echo "FAIL  ls: got [$got]"; fail=1; fi
rm -rf "$tmpd"

# multi-process pipeline inside the guest: fork + pipe + execve + __wait450
got=$(APSIM_ENV="PATH=$R|HOME=/|TERM=dumb" timeout 20 "$APSIM" "$R/sh" -c \
	'echo -e "apple\nbanana\ncherry" | grep an' 2>/dev/null)
if [ "$got" = "banana" ]; then echo "ok    sh pipeline (fork+pipe+wait450+execve)"
else echo "FAIL  pipeline: got [$got]"; fail=1; fi

# gzip round-trip: two apsim guests piped on the host
got=$(echo "compress me" | timeout 20 "$APSIM" "$R/gzip" -c 2>/dev/null \
	| timeout 20 "$APSIM" "$R/gunzip" -c 2>/dev/null)
if [ "$got" = "compress me" ]; then echo "ok    gzip|gunzip round-trip"
else echo "FAIL  gzip round-trip: got [$got]"; fail=1; fi

# pax -w | pax -r round-trip between two guests, byte-exact
paxd=$(mktemp -d); mkdir -p "$paxd/src/sub" "$paxd/out"
printf 'archive me\n' > "$paxd/src/f.txt"; printf 'x\n' > "$paxd/src/sub/g.txt"
( cd "$paxd/src" && timeout 20 "$APSIM" "$R/pax" -w -f "$paxd/a.pax" . ) 2>/dev/null
( cd "$paxd/out" && timeout 20 "$APSIM" "$R/pax" -r -f "$paxd/a.pax" ) 2>/dev/null
if cmp -s "$paxd/src/f.txt" "$paxd/out/f.txt" && cmp -s "$paxd/src/sub/g.txt" "$paxd/out/sub/g.txt"
then echo "ok    pax -w | pax -r (byte-exact, lchmod/lutimes)"
else echo "FAIL  pax round-trip"; fail=1; fi
rm -rf "$paxd"

# ls -l resolves owner names via a real NetBSD pwd.db.  Opt-in: point NBROOT at
# an extracted etc.tgz (containing etc/pwd.db) -- otherwise the numeric-uid
# fallback (always exercised above) is the tested behaviour.
if [ -n "$NBROOT" ] && [ -f "$NBROOT/etc/pwd.db" ]; then
	got=$(APSIM_ROOT="$NBROOT" APSIM_UID=0 APSIM_GID=0 timeout 15 "$APSIM" "$R/ls" -l /etc 2>/dev/null \
		| awk 'NR==2{print $3}')
	if [ "$got" = "root" ]; then echo "ok    ls -l owner name (pwd.db + pathconf)"
	else echo "FAIL  ls -l owner: got [$got]"; fail=1; fi
fi

# interactive-signal path with a REAL binary: ^Z suspends a blocking cat,
# SIGCONT resumes it (needs a controlling pty and SA_RESTART-free signals),
# and the resumed read must RESTART transparently (kernel ERESTART semantics)
if cc -O -o "$here/catstop" "$here/catstop.c" -lutil 2>/dev/null; then
	if timeout 25 "$here/catstop" "$APSIM" "$R/cat" | grep -q PASS
	then echo "ok    ^Z suspends a blocking cat, SIGCONT resumes (pty)"
	else echo "FAIL  cat ^Z/SIGCONT"; fail=1; fi
fi

# native signal trampoline: 20 ^C's at an interactive sh prompt; every SIGINT
# handler longjmps out, so delivery state must live in abandonable guest
# sigframes (sendsig -> __sigtramp_siginfo_3 -> setcontext), not host slots
if cc -O -o "$here/intrjmp" "$here/intrjmp.c" -lutil 2>/dev/null; then
	if timeout 30 "$here/intrjmp" "$APSIM" "$R/sh" | grep -q PASS
	then echo "ok    20x ^C-longjmp handlers (native sigtramp/setcontext)"
	else echo "FAIL  ^C-longjmp survival"; fail=1; fi
fi

# cross-process signal numbering: the subshell (a separate host process) kills
# the parent shell, so the signal crosses the host as its Linux number and must
# map back -- USR1 (guest 30 = Linux SIGPWR!) and INFO (no Linux twin at all,
# bridged via SIGSTKFLT) are the treacherous ones
check "kill -USR1 across processes" 0 "GOT-USR1" \
	"$R/sh" -c 'trap "echo GOT-USR1" USR1; ( kill -USR1 $$ ); :'
check "kill -INFO across processes" 0 "GOT-INFO" \
	"$R/sh" -c 'trap "echo GOT-INFO" INFO; ( kill -INFO $$ ); :'

# real network fetch (opt-in: sockets give the guest host network access):
# NetBSD ftp pulls a file over loopback HTTP -- sockets with NetBSD sa_len
# sockaddrs, __setitimer50 (ftp arms its transfer timers), BSD errnos
if [ -n "$APSIM_NET" ] && command -v python3 >/dev/null 2>&1; then
	nd=$(mktemp -d); echo "fetched through the VAX" > "$nd/hello.txt"
	( cd "$nd" && exec python3 -m http.server 18099 --bind 127.0.0.1 ) >/dev/null 2>&1 &
	websrv=$!; sleep 1
	APSIM_NET=1 timeout 20 "$APSIM" "$R/ftp" -o "$nd/got.txt" \
		"http://127.0.0.1:18099/hello.txt" >/dev/null 2>&1
	kill $websrv 2>/dev/null
	if cmp -s "$nd/hello.txt" "$nd/got.txt"
	then echo "ok    ftp fetch over loopback (sockets/sa_len/setitimer50)"
	else echo "FAIL  ftp loopback fetch"; fail=1; fi
	rm -rf "$nd"
fi

[ $fail -eq 0 ] && echo "ALL PASS (rescue)" || { echo "SOME FAILED"; exit 1; }
