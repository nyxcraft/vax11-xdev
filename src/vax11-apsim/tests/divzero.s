/* Integer divide-by-zero must raise SIGFPE.
 *
 * On real VAX Unix, dividing by zero with no SIGFPE handler installed is a
 * mandatory arithmetic trap: the process dies from SIGFPE (guest signal 8).
 * apsim used to convert the trap into "set V and keep running", so a buggy
 * program silently sailed past its divide and reached a normal exit.
 *
 * This probe has no handler, divides by zero, and must NOT reach the exit(0)
 * below.  The harness checks that apsim terminated the guest by signal 8:
 * apsim reports an unhandled fatal guest signal s as exit status 128+s, so a
 * pass is exit code 136.  The old behaviour reached exit(0) -> code 0.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	clrl	r0
	divl2	$0,r0			/* r0 / 0 -> SIGFPE (no handler -> terminate) */

	/* unreachable unless the trap was (wrongly) swallowed */
	movl	$1,al
	clrl	al+4
	chmk	$1			/* exit(0) */
	halt

	.data
al:	.long	0,0,0,0,0
