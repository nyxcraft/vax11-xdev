#!/bin/sh
# NetBSD/vax ELF milestone 1: assemble a position-independent write+exit
# program with vax11-as, wrap its .text into a static ELF32-VAX EXEC (mkelf.py),
# and run it under apsim -- which auto-detects ELF and takes the NetBSD path.
# Expected output: "hi" and exit 0.
set -e
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$here/../../../.." && pwd)/bin
AS=${AS:-$bin/vax11-as}
APSIM=${APSIM:-$bin/vax11-apsim}

"$AS" -o "$here/nb1.aout" "$here/nb1.s"
python3 "$here/mkelf.py" "$here/nb1.aout" "$here/nb1.elf"
out=$("$APSIM" "$here/nb1.elf")
rc=$?
if [ "$out" = "hi" ] && [ $rc -eq 0 ]; then
	echo "PASS: apsim ran a static ELF32-VAX (NetBSD-format) binary -> '$out', exit $rc"
else
	echo "FAIL: got '$out' exit $rc (expected 'hi' exit 0)"; exit 1
fi

# CPU probe: movc3/movc5 must handle overlapping strings per the VAX spec
# (NetBSD memmove is chunked movc3; a forward-only loop corrupted bzip2 -d)
"$AS" -o "$here/movc3o.aout" "$here/movc3o.s"
out=$("$APSIM" "$here/movc3o.aout"); rc=$?
if [ "$out" = "ok" ] && [ $rc -eq 0 ]; then
	echo "PASS: movc3/movc5 overlap semantics (memmove guarantee)"
else
	echo "FAIL: movc3 overlap probe: '$out' exit $rc"; exit 1
fi

# siginfo probe: a native-frame SIGCHLD handler must receive the child's
# pid, CLD_EXITED, and exit status in the siginfo_t body (hand-written
# vers-3 trampoline; also exercises setcontext resuming a compute loop)
"$AS" -o "$here/chldinfo.aout" "$here/chldinfo.s"
python3 "$here/mkelf.py" "$here/chldinfo.aout" "$here/chldinfo.elf" >/dev/null
out=$(timeout 15 "$APSIM" "$here/chldinfo.elf"); rc=$?
if [ "$out" = "ok" ] && [ $rc -eq 0 ]; then
	echo "PASS: SIGCHLD siginfo body (si_pid/si_code/si_status)"
else
	echo "FAIL: siginfo probe: '$out' exit $rc"; exit 1
fi
