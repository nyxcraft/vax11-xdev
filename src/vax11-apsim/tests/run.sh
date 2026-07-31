#!/bin/sh
# Job-control / controlling-pty regression tests for vax11-apsim.
#
# Verifies, against a REAL host pty (via forkpty in jc.c), the job-control
# primitives that can't be exercised without a controlling terminal:
#
#   jcpgrp   TIOCGPGRP/TIOCSPGRP foreground-group get/set round-trips
#   jcstop   ^Z on the pty -> SIGTSTP -> guest stops; SIGCONT -> guest resumes
#   jcshell  a guest "shell" forks a job into its own process group, hands it
#            the terminal, ^Z suspends the job, wait3(WUNTRACED) reaps the stop,
#            and SIGCONT (fg) finishes it -- the full two-process dance
#
# Usage: ./run.sh            (auto-locates ../../../bin/vax11-{as,apsim})
#        AS=... APSIM=... ./run.sh
set -e
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$here/../../.." && pwd)/bin
AS=${AS:-$bin/vax11-as}
APSIM=${APSIM:-$bin/vax11-apsim}

cc -O -o "$here/jc" "$here/jc.c" -lutil
for p in jcpgrp jcstop jcshell; do "$AS" -o "$here/$p.out" "$here/$p.s"; done

fail=0
run(){ # label mode probe
	printf '%-8s ' "$1"
	if out=$(timeout 20 "$here/jc" "$2" "$APSIM" "$here/$3.out" auto 2>&1); then
		echo "ok    ${out##*$(printf '\r')}"
	else
		echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
	fi
}
run pgrp     run      jcpgrp
run stop     stopcont jcstop
run shell    shell    jcshell

# Assembler, no simulator: the object file must not depend on how long the
# source PATHNAME is.  The scanner injects the name as a STRING token, and it
# used to do so without the MAXSTRLG clamp every other producer applies; the
# oversized length then overflowed struct strdesc's length field and the
# parser wrote its NUL terminator outside UDotsname, silently corrupting the
# generated code.  Roughly half of all path lengths produced a wrong .out (a
# few segfaulted).  Assemble the same file through progressively longer paths
# and require every result to equal the short-path one.
printf '%-8s ' aspath
lp_tmp=$(mktemp -d) || exit 1
"$AS" -o "$lp_tmp/ref" "$here/intalu.s"
lp_want=$(sha256sum < "$lp_tmp/ref" | cut -d' ' -f1)
lp_bad=""
lp_dir=$lp_tmp
while [ ${#lp_dir} -lt 700 ]; do
	lp_dir=$lp_dir/ccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc
	mkdir -p "$lp_dir" || break
	cp "$here/intalu.s" "$lp_dir/a.s"
	rm -f "$lp_tmp/o"
	lp_rc=0
	"$AS" -o "$lp_tmp/o" "$lp_dir/a.s" >/dev/null 2>&1 || lp_rc=$?
	if [ -f "$lp_tmp/o" ]; then
		lp_got=$(sha256sum < "$lp_tmp/o" | cut -d' ' -f1)
	else
		lp_got=none
	fi
	[ "$lp_rc" = 0 ] && [ "$lp_got" = "$lp_want" ] || lp_bad="$lp_bad ${#lp_dir}(rc=$lp_rc)"
done
rm -rf "$lp_tmp"
if [ -z "$lp_bad" ]; then
	echo "ok    object file is identical through source paths up to 700 chars"
else
	echo "FAIL  wrong/failed output at path lengths:$lp_bad"; fail=1
fi

# SVR2 shared memory: the child writes through a FRESH attachment (by id,
# after fork) and detaches before the parent attaches -- the bytes can only
# arrive via the host SysV segment the guest page table points into
"$AS" -o "$here/svr2shm.out" "$here/svr2shm.s"
printf '%-8s ' shm
if out=$(VAX11_UNIVERSE=svr2 timeout 15 "$APSIM" "$here/svr2shm.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    cross-process shmat (host SysV pages in the guest table)"
else
	echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
fi

# The same personality asked for on the command line: --universe/-u select the
# universe as the environment does, and an explicit flag wins over a conflicting
# VAX11_UNIVERSE -- the same precedence vax11-ld uses.
printf '%-8s ' univ-arg
uf=$(timeout 15 "$APSIM" --universe=svr2 "$here/svr2shm.out" 2>&1)
ud=$(timeout 15 "$APSIM" -u svr2 "$here/svr2shm.out" 2>&1)
uo=$(VAX11_UNIVERSE=bsd43 timeout 15 "$APSIM" --universe=svr2 "$here/svr2shm.out" 2>&1)
if [ "$uf" = ok ] && [ "$ud" = ok ] && [ "$uo" = ok ]; then
	echo "ok    --universe=svr2 / -u svr2 select it, and override VAX11_UNIVERSE=bsd43"
else
	echo "FAIL  flag=[$uf] -u=[$ud] override=[$uo]"; fail=1
fi

# 4.4BSD personality: the renumbered table, the 96-byte struct stat, and the
# reliable-signal calls on numbers the earlier lineage spends elsewhere.  Run
# under every OTHER personality too -- the point of the test is that 4.4's
# numbers must NOT be honoured unless 4.4 was asked for, since the alternative
# is not a failure but a wrong success (46 = setgid vs sigaction).
"$AS" -o "$here/bsd44.out" "$here/bsd44.s"
printf '%-8s ' bsd44
b44=ok
for k in 4.4 lite1 lite2; do
	out=$(VAX11_UNIVERSE=$k timeout 15 "$APSIM" "$here/bsd44.out" 2>&1)
	[ "$out" = "ok" ] || { b44="FAIL under VAX11_UNIVERSE=$k: $out"; break; }
done
if [ "$b44" = ok ]; then
	for k in 4.3 netbsd svr2 ultrix; do
		out=$(VAX11_UNIVERSE=$k timeout 15 "$APSIM" "$here/bsd44.out" 2>&1 || true)
		case $out in
		*ok*) b44="FAIL: 4.4 numbering honoured under VAX11_UNIVERSE=$k"; break;;
		esac
	done
fi
if [ "$b44" = ok ]; then
	echo "ok    4.4 numbering + 96-byte stat + sigaction/sigprocmask/sigpending"
else
	echo "FAIL"; echo "$b44" | sed 's/^/    /'; fail=1
fi

# 4.4's directory records and quad file offsets.  Both fail silently rather
# than loudly when wrong -- a 4.2-format dirent read by a 4.4 caller reports
# every name as zero-length, and an lseek that drops the high longword works
# on any file under 4 GB.  Verified to catch it: forcing Dir44 off makes this
# print "bad".
"$AS" -o "$here/bsd44dir.out" "$here/bsd44dir.s"
printf '%-8s ' bsd44dir
if out=$(VAX11_UNIVERSE=4.4 timeout 15 "$APSIM" "$here/bsd44dir.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    getdirentries d_type/d_namlen split, quad lseek + ftruncate"
else
	echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
fi

# BSD Net/2 sits between 4.3 and 4.4: it already has 4.4's LOW numbering
# (sockets 27-32, sigaction 46, sigpending 52) but predates the migration that
# moved stat/lseek/mmap/getrlimit into 188-204, so those keep 4.3's numbers AND
# 4.3's shapes -- a 64-byte struct stat and u_short d_namlen.  It must pass
# under net2 and fail under BOTH neighbours, which is what makes it a
# personality of its own rather than an alias.
"$AS" -o "$here/net2.out" "$here/net2.s"
printf '%-8s ' net2
n2=ok
for k in net2 reno; do
	out=$(VAX11_UNIVERSE=$k timeout 15 "$APSIM" "$here/net2.out" 2>&1)
	[ "$out" = "ok" ] || { n2="FAIL under VAX11_UNIVERSE=$k: $out"; break; }
done
if [ "$n2" = ok ]; then
	for k in 4.3 4.4 netbsd ultrix; do
		out=$(VAX11_UNIVERSE=$k timeout 15 "$APSIM" "$here/net2.out" 2>&1 || true)
		case $out in
		*ok*) n2="FAIL: Net/2 numbering honoured under VAX11_UNIVERSE=$k"; break;;
		esac
	done
fi
if [ "$n2" = ok ]; then
	echo "ok    Net/2 + Reno: 4.4's low numbering on 4.3's shapes"
else
	echo "FAIL"; echo "$n2" | sed 's/^/    /'; fail=1
fi

# Guest-driven allocation cap: an oversized SysV semop nsops (~1.6 GiB of
# sembuf) must be rejected with a prompt EINVAL by the gbuf_n guard, BEFORE the
# bare malloc + 268M-iteration guest-read fill loop the unfixed path took.
"$AS" -o "$here/allocbig.out" "$here/allocbig.s"
printf '%-8s ' allocbig
if out=$(VAX11_UNIVERSE=svr2 timeout 15 "$APSIM" "$here/allocbig.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    oversized guest semop nsops -> EINVAL, not a giant malloc/crash"
else
	echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
fi

# ptrace (opt-in APSIM_PTRACE): one binary debugs itself via the cooperative
# debug channel -- PT_TRACE_ME, trace-stop, GETREGS/READ/WRITE/SETREGS across
# processes, two single steps (pc advances one byte), continue, and the
# virtualized wait reporting synthetic WIFSTOPPED
"$AS" -o "$here/ptrace.out" "$here/ptrace.s"
printf '%-8s ' ptrace
if out=$(APSIM_PTRACE=1 timeout 15 "$APSIM" "$here/ptrace.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    self-tracing debug channel (READ/WRITE/IO/GETREGS/SETREGS/STEP/CONT)"
else
	echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
fi

# LWP threads (NetBSD personality): each guest LWP is a real host thread sharing
# ONE guest address space, so a worker's store is seen by main with no copy.
# lwppipe proves a blocking host read on one thread lets a sibling run (the
# host-thread+GIL property cooperative scheduling could not provide); lwpstress
# hammers the park/unpark rendezvous 200000 rounds to expose any lost wakeup.
for t in "lwp:create+exit+wait (shared memory across LWPs)" \
         "lwppark:park/unpark ping-pong (5 rounds)" \
         "lwppipe:blocking read yields to the LWP that fills the pipe" \
         "lwpstress:park/unpark rendezvous, 200000 rounds (no lost wakeup)" \
         "lwpkill:_lwp_kill routes to the target LWP, gated by ITS mask"; do
	nm=${t%%:*}; desc=${t#*:}
	"$AS" -o "$here/$nm.out" "$here/$nm.s"
	printf '%-8s ' "$nm"
	if out=$(VAX11_UNIVERSE=netbsd timeout 40 "$APSIM" "$here/$nm.out" 2>&1) && [ "$out" = "ok" ]; then
		echo "ok    $desc"
	else echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1; fi
done

# Integer divide overflow (INT_MIN/-1, ediv INT64_MIN/-1): the host would SIGFPE;
# a faithful VAX sets V and keeps running.  Guards against that host crash.
"$AS" -o "$here/divovf.out" "$here/divovf.s"
printf '%-8s ' divovf
if out=$(VAX11_UNIVERSE=netbsd timeout 10 "$APSIM" "$here/divovf.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    divl2/ediv INT_MIN/-1 set V instead of trapping (no host SIGFPE)"
else echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1; fi

# Floating short-literal decode: a 6-bit short literal in an F/D/G/H operand
# denotes (1 + frac/8) * 2^(exp-1); each float type needs its own bit layout.
# G/H are hand-encoded (this as has no $0g/$0h syntax) and checked against a
# reference pattern -- catches the old D mis-placement and the missing G/H case.
"$AS" -o "$here/fltlit.out" "$here/fltlit.s"
printf '%-8s ' fltlit
if out=$(timeout 10 "$APSIM" "$here/fltlit.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    F/D/G/H float short literals decode to the right bit pattern"
else echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1; fi

# G/H float short literals assembled via vax11-as's native $0g/$0h syntax
# (exercises the as encode + apsim decode path end-to-end).
"$AS" -o "$here/ghslit.out" "$here/ghslit.s"
printf '%-8s ' ghslit
if out=$(timeout 10 "$APSIM" "$here/ghslit.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    as assembles \$0g/\$0h short literals; apsim runs them"
else echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1; fi

# Tripwires for the correctness-required build flags (see the Makefile's
# APSIM_SEMANTIC comment).  These pin the observable behaviour those flags
# guarantee, so a regression to narrow signed types / a type-punning memory
# accessor built without the flag fails loudly instead of miscompiling:
#   arithovf -- two's-complement wrap + V flag on add/sub/mul overflow (-fwrapv)
#   memrw    -- little-endian, unaligned-capable guest memory (-fno-strict-aliasing)
# (-pthread's cross-thread memory visibility is already covered by lwpstress.)
for t in "arithovf:signed overflow wraps and sets V (the -fwrapv contract)" \
         "memrw:mixed-width + unaligned guest memory is consistent (-fno-strict-aliasing)"; do
	nm=${t%%:*}; desc=${t#*:}
	"$AS" -o "$here/$nm.out" "$here/$nm.s"
	printf '%-8s ' "$nm"
	if out=$(VAX11_UNIVERSE=netbsd timeout 10 "$APSIM" "$here/$nm.out" 2>&1) && [ "$out" = "ok" ]; then
		echo "ok    $desc"
	else echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1; fi
done

# WAKESIG: _lwp_kill must interrupt a target blocked in a host read (rc 137 =
# killed by SIGKILL, promptly).  A timeout (124) would mean the read never woke.
"$AS" -o "$here/lwpwake.out" "$here/lwpwake.s"
printf '%-8s ' lwpwake
rc=0; VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/lwpwake.out" >/dev/null 2>&1 || rc=$?
if [ "$rc" = 137 ]; then
	echo "ok    _lwp_kill(SIGKILL) interrupts a target blocked in a host read"
else echo "FAIL  (rc=$rc; 124=timeout means the blocked read was not interrupted)"; fail=1; fi

# Fork must not carry the parent's pending signals into the child (POSIX): the
# parent blocks+raises SIGUSR1 then forks; the child unblocks it and must survive
# (empty pending set) to print "ok".  A child that inherited the pending signal
# is terminated by SIG_DFL before printing.
"$AS" -o "$here/forkpend.out" "$here/forkpend.s"
printf '%-8s ' forkpend
if out=$(VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/forkpend.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    fork child starts with an empty pending-signal set"
else
	echo "FAIL"; echo "$out" | sed 's/^/    /'; fail=1
fi

# NetBSD syscall-ABI: getppid is number 39 (the BSD lineage used 39 for old
# setpgrp), and an unimplemented number must return ENOSYS(78), not EINVAL, for
# feature detection.  The child compares getppid(39) to the parent's stored pid
# and probes syscall 511.  stderr is discarded (the ENOSYS probe logs a
# diagnostic).
"$AS" -o "$here/nbabi.out" "$here/nbabi.s"
printf '%-8s ' nbabi
# stderr is discarded (the ENOSYS probe logs an expected diagnostic there), but
# the exit status IS required: a probe that prints "ok" then crashes must fail.
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/nbabi.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    NetBSD getppid(39) and unimplemented-syscall ENOSYS"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# NetBSD low-cluster sockets: syscalls 27-32 are recvmsg/sendmsg/recvfrom/accept/
# getpeername/getsockname (the BSD lineage used those numbers for alarm/fstat/
# pause/utime/stty/gtty).  Over an AF_LOCAL socketpair: sendmsg/recvmsg carry a
# data byte and an SCM_RIGHTS fd (NetBSD cmsg layout, translated), then
# getsockname/getpeername/recvfrom exercise the rest.  Needs sockets (APSIM_NET).
"$AS" -o "$here/nbsock.out" "$here/nbsock.s"
printf '%-8s ' nbsock
rc=0; out=$(APSIM_NET=1 VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/nbsock.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    NetBSD sockets 27-32 (recvmsg/sendmsg SCM_RIGHTS, recvfrom, get{sock,peer}name)"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# open(2) flag translation: open and openat carried separate hand-maintained
# flag tables that drifted, so O_CLOEXEC/O_NOFOLLOW/O_DIRECTORY worked through
# openat but were silently dropped by open -- a descriptor opened O_CLOEXEC
# survived exec.  Both now share one personality-aware translator.
"$AS" -o "$here/openflag.out" "$here/openflag.s"
printf '%-8s ' openflag
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/openflag.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    open/openat agree on O_CLOEXEC, O_DIRECTORY, O_NOFOLLOW"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# The same translator under the System V personality: SysV puts O_CREAT/O_TRUNC/
# O_EXCL one bit BELOW their BSD namesakes, so the old BSD-valued table dropped a
# SysV O_CREAT outright and creating a file through open(2) failed with ENOENT.
"$AS" -o "$here/openflagv.out" "$here/openflagv.s"
printf '%-8s ' openflgv
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=svr2 timeout 15 "$APSIM" "$here/openflagv.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    System V open flag values (O_CREAT/O_TRUNC/O_EXCL at 0400/01000/02000)"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# Returning a socket address: sockaddr_h2g wrote a fixed 16 bytes and always
# reported 16, which is exactly right for AF_INET (hence unnoticed) but threw an
# AF_UNIX address away entirely -- getsockname on a bound Unix socket returned a
# sockaddr_un whose sun_path was all zeroes.  Also checks the POSIX in/out
# addrlen contract on a short buffer.
"$AS" -o "$here/sockaddr.out" "$here/sockaddr.s"
printf '%-8s ' sockaddr
rc=0; out=$(cd "$here" && APSIM_NET=1 VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/sockaddr.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    AF_UNIX getsockname path + in/out addrlen; AF_INET unchanged"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# NetBSD socket creation flags: SOCK_CLOEXEC/SOCK_NONBLOCK live in the high bits
# of `type` with values Linux does not share, and Linux rejects unrecognised type
# bits -- so passing the word through gave EINVAL and no socket.  The domain went
# through raw too, mapping NetBSD's AF_INET6(24) onto Linux's AF_PPPOX.
"$AS" -o "$here/sockflag.out" "$here/sockflag.s"
printf '%-8s ' sockflag
rc=0; out=$(APSIM_NET=1 VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/sockflag.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    socket/socketpair SOCK_CLOEXEC|SOCK_NONBLOCK; unknown family refused"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# NetBSD low-number collisions, round 2: numbers NetBSD assigns to __getlogin,
# the compat_* stubs, __syscall, getrandom and 64-bit truncate/ftruncate, which
# the shared switch answered with unrelated BSD/SysV handlers (49 ran msgsys, so
# logname(1) printed nothing; 46 would have run setgid).  stderr is discarded --
# the ENOSYS check logs a diagnostic.
"$AS" -o "$here/nbsysc.out" "$here/nbsysc.s"
printf '%-8s ' nbsysc
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/nbsysc.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    NetBSD get/setlogin, compat->ENOSYS, __syscall, getrandom, trunc64"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# ISA condition-code + operand-signature conformance: 17 checks against the VAX
# Architecture Reference Manual (CVT clears C, ROTL/MOV preserve C, CMPC N/C
# signedness, LOCC/SOB/ACB/DIVB flags, RET restoring the frame PSW, and the
# cvtbf F-floating / divd3 write-quotient operand signatures).  Each check is
# written to fail on the pre-fix behaviour.
"$AS" -o "$here/cctest.out" "$here/cctest.s"
printf '%-8s ' cctest
if out=$(timeout 15 "$APSIM" "$here/cctest.out" 2>&1) && [ "$out" = "ok" ]; then
	echo "ok    NZVC + operand-signature + CVT-overflow conformance (20 checks vs the VAX ARM)"
else
	echo "FAIL (test id $out)"; fail=1
fi

# Reserved addressing modes must fault (SIGILL), not decode into something.  The
# four cases are hand-encoded .byte sequences -- this project's assembler will not
# emit a reserved mode, so the probe is also independent of the shared ISA table.
# Each runs in a forked child that must die from the fault.
"$AS" -o "$here/resmode.out" "$here/resmode.s"
printf '%-8s ' resmode
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/resmode.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    reserved addressing modes/operands fault; INDEX range traps (7 cases)"
else
	echo "FAIL (rc=$rc; 20+N = case N decoded instead of faulting)"; fail=1
fi

# CTL_QUERY node enumeration: sysctlbyname() resolves a name by walking the tree
# with it, so without it every name-based lookup failed and `sysctl -a` printed
# nothing.  Checks the root and kern enumerations, the node layout, and the
# too-small-buffer path a caller uses to size its allocation.
"$AS" -o "$here/sysctlq.out" "$here/sysctlq.s"
printf '%-8s ' sysctlq
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/sysctlq.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    sysctl CTL_QUERY enumeration (sysctlbyname / sysctl -a)"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# Kernel sysctl values guests use as DIVISORS.  An unimplemented node succeeds
# with an empty result, so the caller reads zero and divides by it: ps did that
# with KERN_FSCALE, and w/uptime printed load averages of ~28847 from a zero
# fscale in VM_LOADAVG.  Pin the values so a regression fails here.
"$AS" -o "$here/sysctlv.out" "$here/sysctlv.s"
printf '%-8s ' sysctlv
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 15 "$APSIM" "$here/sysctlv.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    sysctl divisors non-zero (FSCALE/CCPU/CLOCKRATE/LOADAVG/UVMEXP2)"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# errno translation.  Linux and NetBSD agree on 1..34 and diverge above it, so
# a failing syscall whose number differs must be mapped or the guest acts on a
# different error than the one that happened.  Each case triggers a real failure
# whose number differs; a fourth pins that a SHARED number is not remapped.
"$AS" -o "$here/errno.out" "$here/errno.s"
printf '%-8s ' errno
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/errno.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    errno translated to NetBSD numbering (EAGAIN/ENOTEMPTY/ELOOP)"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# AF_INET6 and paccept(2).  apsim supported only AF_UNIX and AF_INET; AF_INET6
# was refused, and could not just be passed through because NetBSD numbers it 24
# where Linux uses 10 (AF_PPPOX there).  paccept was ENOSYS.  Checks the family
# translation, the 28-byte sockaddr_in6 round-trip, and that paccept reaches the
# accept.  Needs host IPv6 loopback.
"$AS" -o "$here/sock6.out" "$here/sock6.s"
printf '%-8s ' sock6
rc=0; out=$(cd "$here" && APSIM_NET=1 VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/sock6.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    AF_INET6 sockets and sockaddr_in6; paccept(2)"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# Memory checking must be per-LWP.  apsim runs one host thread per guest LWP and
# a blocking syscall drops the GIL, so a sibling executes guest code while this
# one sits inside its syscall.  A worker parks forever in a read; main must still
# take SIGSEGV for a wild pointer (exit 128+11 = 139).
"$AS" -o "$here/lwpfault.out" "$here/lwpfault.s"
printf '%-8s ' lwpfault
rc=0; VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/lwpfault.out" >/dev/null 2>&1 || rc=$?
if [ "$rc" = 139 ]; then
	echo "ok    a sibling parked in a syscall does not disable memory checking"
else
	echo "FAIL  (rc=$rc; 77 = the check was suppressed)"; fail=1
fi

# Addressing modes: effective addresses, operand-size scaling and side effects,
# plus the absence of references the instruction never makes.  The decoder is
# where a defect was already proven to live (index mode loaded from its
# UN-indexed base), and check 6 pins exactly that: the base points at unmapped
# memory and only base+index*size is real, so a spurious base read is a SIGSEGV.
"$AS" -o "$here/addrmode.out" "$here/addrmode.s"
printf '%-8s ' addrmode
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/addrmode.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    addressing modes: index scaling, side effects, no spurious base read"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# Word- and byte-width integer ALU, callg, the octaword moves and the G/H
# converts: all implemented but never executed by any probe (opcov listed them
# uncovered), and a wrong V or C only shows when something branches on it, which
# running real binaries does not establish.  Expectations derive from the VAX
# architecture, not from apsim's output.
"$AS" -o "$here/intwb.out" "$here/intwb.s"
printf '%-8s ' intwb
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/intwb.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    word/byte ALU codes, callg, octaword moves, G/H converts"
else
	echo "FAIL (rc=$rc)"; fail=1
fi

# A guest access to an address that does not exist must fault.  apsim used to
# read ANY address as zero and allocate on ANY write, so a wild pointer silently
# "worked": the SIGSEGV a real VAX delivers never happened, and a runaway loop
# could turn the 4 GB space into host memory.  Also checks that legitimate
# demand-zero memory (bss, deep stack) still does NOT fault.
"$AS" -o "$here/memfault.out" "$here/memfault.s"
printf '%-8s ' memfault
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/memfault.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    wild guest address -> SIGSEGV; bss and stack still demand-zero"
else
	echo "FAIL (rc=$rc; 20+N = fault case N did not fault)"; fail=1
fi

# Interlocked self-relative queues: the header (and an inserted entry) must be
# quadword aligned and an entry may not alias the header, and bit 0 of the
# header's forward link is the secondary interlock -- a busy queue means "do
# nothing, set C".  apsim skipped every check and folded the interlock bit into
# the link displacement.
"$AS" -o "$here/qinterlock.out" "$here/qinterlock.s"
printf '%-8s ' qintlk
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/qinterlock.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    interlocked queues: alignment/alias faults, busy interlock -> C"
else
	echo "FAIL (rc=$rc; 20+N = fault case N did not fault)"; fail=1
fi

# Floating-point exceptional semantics: reserved operands, overflow and
# divide-by-zero are FAULTS on the VAX (nothing is stored), and EMOD must honour
# its multiplier-extension operand -- apsim used to propagate, saturate, and
# ignore respectively, the last being silently wrong arithmetic.
"$AS" -o "$here/fpexc.out" "$here/fpexc.s"
printf '%-8s ' fpexc
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/fpexc.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    FP reserved-operand/overflow/div0 fault; EMOD multiplier extension"
else
	echo "FAIL (rc=$rc; 20+N = fault case N did not fault)"; fail=1
fi

# Mandatory architectural trap: integer divide-by-zero with no handler must kill
# the guest with SIGFPE (guest signal 8 -> apsim exit 128+8=136), not silently
# set V and continue.
"$AS" -o "$here/divzero.out" "$here/divzero.s"
printf '%-8s ' divzero
rc=0; timeout 15 "$APSIM" "$here/divzero.out" >/dev/null 2>&1 || rc=$?
if [ "$rc" = 136 ]; then
	echo "ok    divide-by-zero raises SIGFPE (no handler -> terminate, not continue)"
else
	echo "FAIL  (rc=$rc; 0 means the trap was swallowed and the guest ran on)"; fail=1
fi

# The PSW trap-enable bits (IV/FU/DV/T).  apsim modelled only the condition
# codes; BISPSW accepted the other four and discarded them, so a program that
# asked for an overflow trap did not get one and MOVPSL reported a PSW that was
# not in effect.  Reached without any BISPSW at all through bits 13/14 of a
# procedure entry mask, which is how a compiler turns overflow checking on.
"$AS" -o "$here/pswtrap.out" "$here/pswtrap.s"
printf '%-8s ' pswtrap
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/pswtrap.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    IV/DV/FU/T: entry-mask enables, arithmetic traps, trace fault"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

# Privileged and reserved instructions, covered by faulting.  These need
# PSL/PCB/SCB/MMU state a user-mode simulator does not have, so "exercised"
# can only mean "confirmed to fault" -- but that is the branch a guest reaches
# when it executes stray data, and it must get SIGILL rather than have the
# emulator abort out from under it.  Also runs rei, which apsim does implement.
"$AS" -o "$here/privop.out" "$here/privop.s"
printf '%-8s ' privop
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/privop.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    halt/ldpctx/svpctx/prober/probew/chm[esu]/mtpr/mfpr/xfc/bug[wl] fault; rei runs"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

# The *at family: dirfd resolution and the AT_* flag translation.  The flag
# BITS differ between the systems -- guest NOFOLLOW 0x200 is the host's
# REMOVEDIR/EACCESS, guest REMOVEDIR 0x800 is a host automount bit -- so passing
# them through raw does not ignore the flag, it performs a different operation.
# Audits all twelve members against a dirfd that is not the cwd.
"$AS" -o "$here/atfam.out" "$here/atfam.s"
printf '%-8s ' atfam
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/atfam.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    *at dirfd resolution and AT_* flag translation (12 members)"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

# sigaltstack(2)'s query form.  Running a handler on the alternate stack was
# already right; what was wrong is everything a program can ASK -- the query
# reported a derived top and a fabricated size, so save-and-restore drifted, and
# it never reported SS_ONSTACK, which is the one question the call answers.
"$AS" -o "$here/altstack.out" "$here/altstack.s"
printf '%-8s ' altstack
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 20 "$APSIM" "$here/altstack.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    sigaltstack query/restore, SS_ONSTACK, EPERM while on it"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

# Blocking a tty stop signal must HOLD it, not discard it, and must not speak
# for the other LWPs.  apsim mirrors the guest's handling of TSTP/TTIN/TTOU to
# the host because the host kernel decides what a background process gets when
# it touches the tty.  Both the guest's ignore AND its block used to go through
# sigaction: SIG_IGN discards, so blocking threw the signal away, and a
# disposition is per-process while a guest mask is per-LWP, so one LWP's block
# changed the rules for every sibling.  Uses a forked child as the signal
# source -- apsim services kill(self) internally and never touches the host.
"$AS" -o "$here/ttoumask.out" "$here/ttoumask.s"
printf '%-8s ' ttoumask
# stdout only: a probe that creates an LWP draws sanitizer chatter on stderr
# under `make SAN=1' ("Running thread was not suspended"), and that is a note
# about the run, not output from the guest.  Checking rc AND stdout keeps the
# assertion exact without letting the note fail it.
rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 40 "$APSIM" "$here/ttoumask.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    blocked tty stop signals stay pending, and stay per-LWP"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

# open(2) must release the GIL: it BLOCKS on a FIFO with no peer, on a tty
# waiting for carrier, on any device that waits.  Every other blocking syscall
# dropped the lock; open and openat did not, and open_apply_lock three lines
# later had always dropped it for its flock.  The consequence is a deadlock the
# hardware does not have -- one LWP parks inside open holding the lock, and the
# sibling that would open the other end can never run.  Without the fix this
# does not fail, it hangs, so the timeout is the assertion.
"$AS" -o "$here/fifolwp.out" "$here/fifolwp.s"
printf '%-8s ' fifolwp
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=netbsd timeout 25 "$APSIM" "$here/fifolwp.out" 2>/dev/null) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    open() releases the GIL; two LWPs open opposite ends of a FIFO"
else
	echo "FAIL (rc=$rc; 124 = timed out, i.e. deadlocked)"; fail=1
fi

# Ultrix-32's own syscalls: uname(158), getdirentries(164), getdomainname(169).
# Ultrix is 4.2BSD with DEC's additions bolted on above the 4.2 numbering, and
# the numbers come from the distribution's own /usr/include/syscall.h.  They are
# gated on the personality because the range is not free elsewhere: NetBSD uses
# 151-170 for its own calls, and System V R2 reaches the same IPC functionality
# through multiplexed msgsys/semsys/shmsys at 49/53/52 rather than the
# individual calls Ultrix puts at 151-159.
"$AS" -o "$here/ultrix.out" "$here/ultrix.s"
"$AS" -o "$here/nbmisc.out" "$here/nbmisc.s"
printf '%-8s ' nbmisc
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=netbsd \
            timeout 20 "$APSIM" "$here/nbmisc.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    sbrk, mincore, uuidgen, preadv/pwritev, dup3, fallocate, mkfifo"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

"$AS" -o "$here/ultrixgate.out" "$here/ultrixgate.s"
printf '%-8s ' ultrixgt
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=4.3 \
            timeout 20 "$APSIM" "$here/ultrixgate.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    the Ultrix-only numbers stay ENOSYS under another personality"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

printf '%-8s ' ultrix
rc=0; out=$(cd "$here" && VAX11_UNIVERSE=ultrix APSIM_DOMAIN=apsim.test \
            timeout 20 "$APSIM" "$here/ultrix.out" 2>&1) || rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then
	echo "ok    Ultrix syscalls: uname, getdirentries, getmnt, System V IPC, sigpending, lockf, ustat -- gated to the personality"
else
	echo "FAIL (rc=$rc)"; echo "$out" | sed 's/^/    /'; fail=1
fi

# ---- CPU instruction coverage: one self-checking probe per instruction group.
# Each prints "ok"; on failure it exits with the failing test's id (r11), shown
# here.  See tests/README.md for the convention and tests/opcov.sh for a report
# of which ISA opcodes the suite exercises.
for t in intalu intcvt fpfd fpgh fpghx cistr cidec cibit ctrl vec vecfp vecexc vecbic misc ashovf hmemop syscov regress; do
	[ -f "$here/$t.s" ] || continue
	"$AS" -o "$here/$t.out" "$here/$t.s"
	# `|| rc=$?` (not a bare `;rc=$?`) so a nonzero probe under `set -e` records
	# the status instead of aborting the whole harness before the diagnostic; a
	# pass now requires BOTH exit 0 AND "ok" (a probe that prints ok then crashes
	# must fail).
	rc=0; out=$(VAX11_UNIVERSE=netbsd timeout 30 "$APSIM" "$here/$t.out" 2>&1) || rc=$?
	printf '%-8s ' "$t"
	if [ "$rc" -eq 0 ] && [ "$out" = ok ]; then echo "ok"
	else echo "FAIL (exit $rc)"; echo "$out" | sed 's/^/    /'; fail=1; fi
done

# Every probe is self-contained: the only global it may define, and the only one
# it may reference, is _main.  A branch to a label the file never defines does
# NOT fail to assemble -- it becomes a reference to an undefined external, which
# the a.out carries as a relocation against address 0 -- so the probe still
# prints "ok" on the happy path while its FAILURE path branches to 0 and runs
# off into whatever is there.  A check whose failure path is broken is not a
# check.  resmode.s did exactly this (a `jneq fail' in a file whose label is
# `err'), and it was only noticed because the garbage at 0 happened to crash.
# Cheap to catch on the object, so catch it there.
DAS=${DAS:-$bin/vax11-das}
printf '%-8s ' undefsym
undef=$(for o in "$here"/*.out; do
	[ -f "$o" ] || continue
	"$DAS" -a "$o" 2>/dev/null |
		awk -v f="${o##*/}" '/^\.globl/ && $2 != "_main" { print f ": " $2 }'
done)
if [ -z "$undef" ]; then
	echo "ok    no probe branches to a label it never defines"
else
	echo "FAIL"; echo "$undef" | sed 's/^/    /'; fail=1
fi

[ $fail -eq 0 ] && echo "ALL PASS" || { echo "SOME FAILED"; exit 1; }
