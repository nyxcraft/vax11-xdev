/* Kernel sysctl values that guests use as DIVISORS.
 *
 * apsim's __sysctl answers an unknown node with success and an empty result, so
 * a caller reads its untouched buffer and uses whatever was there -- usually
 * zero.  Several nodes it did not implement supply divisors, which made the
 * failure silent and wrong rather than visible:
 *
 *   KERN_FSCALE (1.49)    ps divides p_pctcpu by it   -> divide by zero
 *   VM_LOADAVG  (2.2)     the struct carries its own fscale; w and uptime
 *                         printed load averages of 10814.38 / 28847.68
 *   KERN_CLOCKRATE (1.12) hz and tick convert ticks to time
 *
 * This probe reads each of them through __sysctl(202) and requires a sane
 * non-zero value, so a regression reintroduces a visible failure here rather
 * than nonsense in a user's output.
 *
 *   1  KERN_FSCALE is non-zero (it is 2048)
 *   2  KERN_CCPU is non-zero and below fscale (it is a fraction of it)
 *   3  KERN_CLOCKRATE reports hz != 0 and tick == 1000000/hz
 *   4  VM_LOADAVG's fscale field is non-zero
 *   5  VM_UVMEXP2 reports a non-zero page count and page size
 *
 * __sysctl(name, namelen, oldp, oldlenp, newp, newlen).  r11 holds the check
 * id; on failure it becomes the exit code.  Prints exactly "ok".
 * Requires VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: KERN_FSCALE (1.49) --- */
	movl	$1,r11
	movl	$1,mib
	movl	$49,mib+4
	movl	$4,olen
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	obuf
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	movl	obuf,r6			/* r6 = fscale */
	tstl	r6
	jeql	fail			/* must not be zero: it is a divisor */
	cmpl	r6,$2048
	jneq	fail

	/* --- 2: KERN_CCPU (1.50), a fraction of fscale --- */
	movl	$2,r11
	movl	$1,mib
	movl	$50,mib+4
	movl	$4,olen
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	obuf
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	tstl	obuf
	jeql	fail
	cmpl	obuf,r6
	jgeq	fail			/* ccpu < fscale */

	/* --- 3: KERN_CLOCKRATE (1.12): hz != 0 and tick == 1e6/hz --- */
	movl	$3,r11
	movl	$1,mib
	movl	$12,mib+4
	movl	$20,olen
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	obuf
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	cmpl	olen,$20
	jneq	fail
	movl	obuf,r7			/* hz */
	tstl	r7
	jeql	fail
	movl	$1000000,r0		/* tick must be 1000000 / hz */
	clrl	r1
	ediv	r7,r0,r2,r3
	cmpl	obuf+4,r2
	jneq	fail

	/* --- 4: VM_LOADAVG (2.2): the fscale field must not be zero --- */
	movl	$4,r11
	movl	$2,mib
	movl	$2,mib+4
	movl	$16,olen
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	obuf
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	cmpl	olen,$16
	jneq	fail
	tstl	obuf+12			/* fscale */
	jeql	fail

	/* --- 5: VM_UVMEXP2 (2.5): page size and page count non-zero --- */
	movl	$5,r11
	movl	$2,mib
	movl	$5,mib+4
	movl	$712,olen
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	big
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	tstl	big			/* pagesize (low longword) */
	jeql	fail
	tstl	big+24			/* npages */
	jeql	fail

	pushl	$3			/* write(1,"ok\n",3) */
	pushab	okmsg
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0,0,0
mib:	.long	0,0
olen:	.long	0
obuf:	.long	0,0,0,0,0,0
big:	.space	712
okmsg:	.byte	111,107,10
	.byte	0
