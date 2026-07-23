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

[ $fail -eq 0 ] && echo "ALL PASS" || { echo "SOME FAILED"; exit 1; }
