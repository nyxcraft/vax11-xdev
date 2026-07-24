/* Integer-divide overflow probe: INT_MIN / -1 has no representable quotient.
 * On the host that division traps (SIGFPE); a faithful VAX must instead set V
 * and keep running.  Tests divl2 and ediv (64-bit dividend).  Prints "ok".
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movl	$0x80000000,r0		/* INT_MIN */
	divl2	$-1,r0			/* must NOT SIGFPE */
	bvc	fail			/* V must be set (overflow) */

	movl	$0,dvd			/* dividend low */
	movl	$0x80000000,dvd+4	/* dividend high -> INT64_MIN */
	ediv	$-1,dvd,quo,rem		/* must NOT SIGFPE */
	bvc	fail			/* V must be set */

	movl	$3,al			/* write(1,"ok\n",3) */
	movl	$1,al+4
	movab	okmsg,r0
	movl	r0,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex
fail:	movl	$1,r0
ex:	movl	$1,al
	movl	r0,al+4
	chmk	$1
	halt
	.data
al:	.long	0,0,0,0,0
dvd:	.long	0,0
quo:	.long	0
rem:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
