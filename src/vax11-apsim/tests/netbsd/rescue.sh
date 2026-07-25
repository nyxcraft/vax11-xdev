#!/bin/sh
# Run genuine NetBSD 10/vax binaries under apsim.  Opt-in: the sets are not
# shipped here.  The easy path is the companion fetcher, which downloads and
# extracts everything (rescue + base + comp + etc) and prints the env line:
#
#   ./fetch-sets.sh
#   NBRESCUE=.../rescue-set/rescue NBROOT=.../root NBGDB=.../root ./rescue.sh
#
# Or set them by hand: NBRESCUE = an extracted rescue.tgz (static crunchgen
# applets, all hardlinks to one ELF32-VAX binary); NBROOT = an extracted
# base.tgz+etc.tgz (ld.elf_so + shared libs for the dynamic tests, /etc/pwd.db
# for the owner-name/vi lookups); NBGDB = that root plus comp.tgz (usr/bin/gdb).
# The applets cover byte I/O, stat, computed-number formatting (expr/ls),
# compression round-trips, kqueue, job control, and more.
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

# the *at syscall family (NetBSD 10 coreutils: ln -> linkat) and
# clock_nanosleep (sleep(1) uses it now)
atd=$(mktemp -d); echo "hard" > "$atd/f"
timeout 15 "$APSIM" "$R/ln" "$atd/f" "$atd/g" 2>/dev/null
if cmp -s "$atd/f" "$atd/g" && [ "$(stat -c %h "$atd/f")" = 2 ]
then echo "ok    ln hard link (linkat)"
else echo "FAIL  ln hard link"; fail=1; fi
rm -rf "$atd"
# Time this with a MONOTONIC clock, not `date` (CLOCK_REALTIME): a host whose
# wall clock is stepped by NTP -- or by a hypervisor resyncing a suspended VM,
# which WSL2 does routinely, jumping tens of seconds in both directions -- made
# this assertion fail even though the guest slept correctly.
mono() { awk '{print int($1)}' /proc/uptime 2>/dev/null || date +%s; }
t0=$(mono)
if timeout 15 "$APSIM" "$R/sleep" 1 && [ $(( $(mono) - t0 )) -ge 1 ]
then echo "ok    sleep 1 (clock_nanosleep)"
else echo "FAIL  sleep 1"; fail=1; fi

# tar round-trip (byte-exact) and bzip2|bunzip2 between two guests.
# bunzip2 is the movc3-overlap regression: the MTF list is shuffled with
# memmove(pp+1, pp, n) = overlapping movc3, which a forward-only loop
# corrupted for every input whose MTF stream moved a symbol up by >= 2
tard=$(mktemp -d); mkdir -p "$tard/src/sub" "$tard/out"
printf 'tar me\n' > "$tard/src/a.txt"; printf 'x\n' > "$tard/src/sub/b.txt"
( cd "$tard/src" && timeout 20 "$APSIM" "$R/tar" -cf "$tard/t.tar" . ) 2>/dev/null
( cd "$tard/out" && timeout 20 "$APSIM" "$R/tar" -xf "$tard/t.tar" ) 2>/dev/null
if cmp -s "$tard/src/a.txt" "$tard/out/a.txt" && cmp -s "$tard/src/sub/b.txt" "$tard/out/sub/b.txt"
then echo "ok    tar -cf | tar -xf (byte-exact)"
else echo "FAIL  tar round-trip"; fail=1; fi
rm -rf "$tard"
got=$(printf 'abc' | timeout 20 "$APSIM" "$R/bzip2" -c 2>/dev/null \
	| timeout 20 "$APSIM" "$R/bunzip2" -c 2>/dev/null)
if [ "$got" = "abc" ]; then echo "ok    bzip2|bunzip2 round-trip (movc3 overlap)"
else echo "FAIL  bzip2 round-trip: got [$got]"; fail=1; fi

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
	"$R/sh" -c 'trap "g=1" USR1; ( kill -USR1 $$ ); while [ -z "$g" ]; do :; done; echo GOT-USR1'
check "kill -INFO across processes" 0 "GOT-INFO" \
	"$R/sh" -c 'trap "g=1" INFO; ( kill -INFO $$ ); while [ -z "$g" ]; do :; done; echo GOT-INFO'

# DYNAMIC binaries (opt-in: needs ld.elf_so + shared libs from base.tgz in
# NBROOT -- ./libexec/ld.elf_so ./lib ./usr/lib plus some ./bin tools).
# PT_INTERP loading, rtld self-relocation, shared libc, and a fork+exec
# pipeline of dynamically-linked processes.
if [ -n "$NBROOT" ] && [ -x "$NBROOT/libexec/ld.elf_so" ] && [ -x "$NBROOT/bin/echo" ]; then
	got=$(APSIM_ROOT="$NBROOT" timeout 20 "$APSIM" "$NBROOT/bin/echo" dyn hello 2>/dev/null)
	if [ "$got" = "dyn hello" ]; then echo "ok    dynamic echo (ld.elf_so + libc.so)"
	else echo "FAIL  dynamic echo: got [$got]"; fail=1; fi
	if [ -x "$NBROOT/bin/sh" ]; then
		got=$(APSIM_ROOT="$NBROOT" APSIM_ENV="PATH=/bin|HOME=/" timeout 30 "$APSIM" \
			"$NBROOT/bin/sh" -c 'echo -e "apple\nbanana" | sh -c "cat" | sh -c "cat"' 2>/dev/null | tail -1)
		if [ "$got" = "banana" ]; then echo "ok    dynamic sh pipeline (fork+exec of PT_INTERP binaries)"
		else echo "FAIL  dynamic pipeline: got [$got]"; fail=1; fi
	fi
	# tail -f: kqueue/kevent (EVFILT_VNODE watch on a growing file); the
	# follow loop must deliver lines appended AFTER tail started
	if [ -x "$NBROOT/usr/bin/tail" ]; then
		# the log lives INSIDE the guest root and is passed as a guest path
		mkdir -p "$NBROOT/tmp"; tout=$(mktemp)
		printf 'one\n' > "$NBROOT/tmp/kqlog"
		APSIM_ROOT="$NBROOT" timeout 12 "$APSIM" "$NBROOT/usr/bin/tail" -f /tmp/kqlog > "$tout" 2>/dev/null &
		tfp=$!
		sleep 2; printf 'two\n' >> "$NBROOT/tmp/kqlog"; sleep 3
		kill $tfp 2>/dev/null; wait $tfp 2>/dev/null
		if [ "$(cat "$tout" | tr '\n' ' ')" = "one two " ]
		then echo "ok    tail -f (kqueue EVFILT_VNODE)"
		else echo "FAIL  tail -f: got [$(cat "$tout" | tr '\n' ' ')]"; fail=1; fi
		rm -f "$tout" "$NBROOT/tmp/kqlog"
	fi
	# xz: a libpthread-linked binary -- exercises the single-LWP surface
	# (_lwp_park/unpark/ctl, _lwp_create -> EAGAIN fallback, stack rlimit).
	# Round-trips a file between two guests, byte-exact.
	if [ -x "$NBROOT/usr/bin/xz" ]; then
		# the input lives INSIDE the guest root and is passed as a guest path
		# (xz re-roots its file arguments under APSIM_ROOT)
		mkdir -p "$NBROOT/tmp"; xexp=$(mktemp)
		printf 'squeeze me through libpthread on the vax\n' > "$NBROOT/tmp/xzin"
		cp "$NBROOT/tmp/xzin" "$xexp"
		APSIM_ROOT="$NBROOT" timeout 40 "$APSIM" "$NBROOT/usr/bin/xz" -c /tmp/xzin > "$NBROOT/tmp/xz.xz" 2>/dev/null
		APSIM_ROOT="$NBROOT" timeout 40 "$APSIM" "$NBROOT/usr/bin/xz" -dc /tmp/xz.xz > "$NBROOT/tmp/xzout" 2>/dev/null
		if cmp -s "$xexp" "$NBROOT/tmp/xzout"; then echo "ok    xz round-trip (libpthread single-LWP surface)"
		else echo "FAIL  xz round-trip"; fail=1; fi
		rm -f "$xexp" "$NBROOT/tmp/xzin" "$NBROOT/tmp/xz.xz" "$NBROOT/tmp/xzout"
	fi
	# ps: KERN_PROC2/KERN_LWP synthesized from host /proc -- a shell running
	# ps must see BOTH itself (sh) and the ps process, each correctly named
	if [ -x "$NBROOT/bin/ps" ] && [ -x "$NBROOT/bin/sh" ]; then
		got=$(APSIM_ROOT="$NBROOT" APSIM_ENV="PATH=/bin|HOME=/" timeout 30 "$APSIM" \
			"$NBROOT/bin/sh" -c 'ps ax; :' 2>/dev/null | awk 'NR>1{print $5}' | sort | tr '\n' ' ')
			# the trailing `:` stops sh exec-ing ps in its own place
		if [ "$got" = "ps sh " ]; then echo "ok    ps (KERN_PROC2/KERN_LWP from host /proc)"
		else echo "FAIL  ps: got [$got]"; fail=1; fi
	fi
fi

# full-screen vi (opt-in: needs a NetBSD terminfo db).  Extract base.tgz's
# ./usr/share/misc/terminfo.cdb into $NBROOT and this drives nvi through a
# pty: insert text, :wq, verify the written file -- curses rendering, raw-mode
# termios, __select50 input timeouts and the recovery-file dance end-to-end.
if [ -n "$NBROOT" ] && [ -f "$NBROOT/usr/share/misc/terminfo.cdb" ] \
   && cc -O -o "$here/ptydrive" "$here/ptydrive.c" -lutil 2>/dev/null; then
	mkdir -p "$NBROOT/tmp" "$NBROOT/var/tmp/vi.recover" "$NBROOT/work"
	rm -f "$NBROOT/tmp"/vi.* "$NBROOT/work/vitest.txt"
	APSIM_ROOT="$NBROOT" APSIM_ENV="TERM=vt100|HOME=/" timeout 40 \
		"$here/ptydrive" '@9ihello from nvi\e@3:wq\n@5' \
		"$APSIM" "$R/vi" /work/vitest.txt >/dev/null 2>&1
	if [ "$(cat "$NBROOT/work/vitest.txt" 2>/dev/null)" = "hello from nvi" ]
	then echo "ok    vi: insert + :wq through a pty (curses/select50)"
	else echo "FAIL  vi edit: got [$(cat "$NBROOT/work/vitest.txt" 2>/dev/null)]"; fail=1; fi
fi

# the genuine csh driven interactively through a pty: the REPL prompt,
# variable expansion, and full FOREGROUND job control -- run cat, ^Z to
# suspend it (VSUSP -> SIGTSTP -> the shell reports Suspended), then fg to
# resume it and echo a line back.  ^Z needs the guest's blocked SIGTTOU
# mirrored to the host so csh's tcsetpgrp completes instead of livelocking.
if cc -O -o "$here/ptydrive" "$here/ptydrive.c" -lutil 2>/dev/null; then
	cout=$(APSIM_ENV="PATH=$R|HOME=/|TERM=vt100" timeout 25 \
		"$here/ptydrive" 'set y = MARK\n@2echo CSH$y\n@2cat\n@3\032@3jobs\n@3fg\n@2RESUMED\n@3\004@2exit\n@3' \
		"$APSIM" "$R/csh" 2>/dev/null)
	if echo "$cout" | grep -q CSHMARK \
	   && echo "$cout" | grep -qi 'Suspended' \
	   && [ "$(echo "$cout" | grep -c RESUMED)" -ge 2 ]
	then echo "ok    csh interactive job control (\$var, ^Z suspend, fg resume) through a pty"
	else echo "FAIL  csh interactive: [$(echo "$cout"|tr -d '\r'|tr '\n' ';'|cut -c1-80)]"; fail=1; fi
fi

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

# Opt-in: the REAL NetBSD gdb 11 (from base+comp sets) drives the ptrace
# channel through the full debugger loop -- starti stops at the rtld entry,
# stepi advances the PC by genuine instruction lengths, continue runs the
# inferior to a clean exit.  Point NBGDB at a full extracted root (base.tgz +
# comp.tgz; gdb at usr/bin/gdb).  This is the end-to-end regression for the
# host-thread LWPs + the fcntl O_NONBLOCK translation (gdb's event-pipe drain
# hangs forever if F_SETFL O_NONBLOCK is dropped).
if [ -n "$NBGDB" ] && [ -x "$NBGDB/usr/bin/gdb" ]; then
	gout=$(cd "$NBGDB" && APSIM_ROOT="$NBGDB" APSIM_PTRACE=1 timeout 90 \
		"$APSIM" "$NBGDB/usr/bin/gdb" -batch \
		-ex 'starti' -ex 'stepi' -ex 'stepi' -ex 'continue' \
		--args /bin/echo GDBRAN 2>/dev/null)
	npc=$(echo "$gout" | grep -c '^0x')
	if echo "$gout" | grep -q 'Program stopped' && [ "$npc" -ge 3 ] \
	   && echo "$gout" | grep -q GDBRAN \
	   && echo "$gout" | grep -q 'exited normally'
	then echo "ok    gdb 11: starti + stepi + continue -> inferior exits (full debugger loop)"
	else echo "FAIL  gdb starti/stepi/continue"; echo "$gout" | sed 's/^/    /'; fail=1; fi
fi

[ $fail -eq 0 ] && echo "ALL PASS (rescue)" || { echo "SOME FAILED"; exit 1; }
