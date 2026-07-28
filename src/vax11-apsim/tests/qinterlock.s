/* Interlocked self-relative queue instructions: alignment, aliasing, interlock.
 *
 * INSQHI/INSQTI/REMQHI/REMQTI implemented the link manipulation but skipped
 * every precondition the architecture imposes:
 *
 *  - the header, and an inserted entry, must be QUADWORD aligned, and an entry
 *    may not be the header itself; otherwise a reserved-operand fault.  Without
 *    the check a misaligned or self-referential queue was quietly built.
 *  - bit 0 of the header's forward link is the SECONDARY INTERLOCK.  When it is
 *    set the queue is busy: the instruction must do nothing and report C=1,
 *    which is what a guest's retry loop tests.  apsim not only ignored the bit,
 *    it folded it into the self-relative displacement -- so a guest that marked
 *    its queue busy had every link address computed one byte off.
 *  - the architecture validates not only the operands it was GIVEN but the
 *    entry it REACHES by following a link.  apsim checked only the operands, so
 *    a queue whose links were already corrupt was traversed rather than
 *    faulted -- and since these instructions write back through the link they
 *    followed, one bad link became a wild write and the corruption spread.
 *
 * Faults (each in a forked child, which must die from SIGILL -> exit 132):
 *   0  insqhi with a misaligned ENTRY
 *   1  insqhi with a misaligned HEADER
 *   2  insqhi with entry == header (aliased)
 *   3  remqhi with a misaligned header
 *   4  insqhi whose header link reaches a misaligned SUCCESSOR
 *   5  remqhi whose header link reaches a misaligned ENTRY
 *   6  insqti whose header back-link reaches a misaligned PREDECESSOR
 *   7  remqti whose header back-link reaches a misaligned ENTRY
 *
 * In-line checks:
 *   8  insqhi on a BUSY queue: C set, header left exactly as it was
 *   9  remqhi on a BUSY queue: C set, nothing removed
 *  10  remqhi on an EMPTY queue: V set, Z set, C clear
 *  11  a normal insqhi/remqhi round trip still works, and C stays clear
 *
 * All queue objects are carved from a scratch buffer at RUN time: this
 * assembler downgrades .align 3 to .align 2, and the a.out it emits is OMAGIC
 * (data follows text with no page rounding), so a datum's absolute alignment
 * moves with the text size and cannot be relied on.
 *
 * r11 holds the case id; on failure it becomes the exit code (offset by 20 for
 * a fault case that did not fault).  Prints exactly "ok".  VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	movab	qbuf,r9			/* r9 = quadword-aligned header */
	addl2	$7,r9
	bicl2	$7,r9
	movab	8(r9),r10		/* r10 = entry 1 */

	clrl	r6			/* fault case index 0..7 */

loop:	movl	r6,r11
	pushl	$0			/* fork(): r1 = 0 parent / 1 child */
	movl	sp,ap
	chmk	$2
	jcs	err
	tstl	r1
	jneq	child

	pushl	$0			/* wait4(-1,&st,0,0) */
	pushl	$0
	pushab	st
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449
	jcs	err

	movl	st,r4			/* exit code = bits 15:8 of the status */
	ashl	$-8,r4,r4
	bicl2	$0xffffff00,r4
	cmpl	r4,$132			/* 128 + SIGILL(4) */
	jneq	bad

	incl	r6
	cmpl	r6,$8
	jlss	loop

	/* --- 8: insqhi on a busy queue does nothing and sets C --- */
	movl	$8,r11
	movl	$1,(r9)			/* forward link 0 with the interlock bit set */
	clrl	4(r9)
	insqhi	(r10),(r9)
	jcc	fail			/* C must be SET (queue busy) */
	cmpl	(r9),$1			/* header must be untouched */
	jneq	fail

	/* --- 9: remqhi on a busy queue removes nothing and sets C --- */
	movl	$9,r11
	movl	$-1,r2			/* sentinel: must not be overwritten */
	remqhi	(r9),r2
	jcc	fail			/* C must be SET */
	cmpl	r2,$-1
	jneq	fail
	cmpl	(r9),$1			/* header still untouched */
	jneq	fail

	/* --- 10: remqhi on an empty queue sets V (and Z), with C clear --- */
	movl	$10,r11
	clrl	(r9)			/* genuinely empty: links 0, interlock clear */
	clrl	4(r9)
	remqhi	(r9),r2
	jcs	fail			/* C clear: the interlock was free */
	jvc	fail			/* V set: nothing to remove */
	jneq	fail			/* Z set */

	/* --- 11: a normal round trip still works --- */
	movl	$11,r11
	clrl	(r9)
	clrl	4(r9)
	insqhi	(r10),(r9)
	jcs	fail			/* C clear: insertion performed */
	jneq	fail			/* Z set: the queue had been empty */
	movl	(r9),r0			/* hdr.fwd + hdr == the entry */
	addl2	r9,r0
	cmpl	r0,r10
	jneq	fail
	bitl	$1,(r9)			/* the interlock bit is not left set */
	jneq	fail

	movl	$-1,r2
	remqhi	(r9),r2
	jcs	fail			/* C clear */
	jvs	fail			/* V clear: an entry WAS removed */
	jneq	fail			/* Z set: queue empty again */
	cmpl	r2,r10			/* the entry we inserted came back */
	jneq	fail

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

	/* child: run this case's faulting instruction; it must not return */
child:	moval	casetbl,r7
	movl	(r7)[r6],r8
	jmp	(r8)

bad:	addl2	$20,r11			/* case index + 20 = "case N did not fault" */
err:
fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

casetbl: .long	c0, c1, c2, c3, c4, c5, c6, c7

	/* 0: misaligned ENTRY (r10+1) */
c0:	clrl	(r9)
	clrl	4(r9)
	movab	1(r10),r3
	insqhi	(r3),(r9)
	halt

	/* 1: misaligned HEADER (r9+1) */
c1:	movab	1(r9),r3
	insqhi	(r10),(r3)
	halt

	/* 2: entry aliases the header */
c2:	clrl	(r9)
	clrl	4(r9)
	insqhi	(r9),(r9)
	halt

	/* 3: remqhi with a misaligned header */
c3:	movab	1(r9),r3
	remqhi	(r3),r2
	halt

	/* The header itself is well formed in the four below; it is the LINKS
	 * that are corrupt.  A displacement of 4 from a quadword-aligned header
	 * lands 4 mod 8, so the address the instruction is about to write
	 * through is not a queue entry -- and bit 0 stays clear, so it is not the
	 * interlock being tested here. */

	/* 4: insqhi whose header forward link reaches a misaligned successor */
c4:	movl	$4,(r9)
	clrl	4(r9)
	insqhi	(r10),(r9)
	halt

	/* 5: remqhi whose header forward link reaches a misaligned entry */
c5:	movl	$4,(r9)
	clrl	4(r9)
	remqhi	(r9),r2
	halt

	/* 6: insqti whose header back link reaches a misaligned predecessor */
c6:	movl	$8,(r9)
	movl	$4,4(r9)
	insqti	(r10),(r9)
	halt

	/* 7: remqti whose header back link reaches a misaligned entry */
c7:	movl	$8,(r9)
	movl	$4,4(r9)
	remqti	(r9),r2
	halt

	.data
al:	.long	0,0,0,0,0
st:	.long	0
	.align	2
qbuf:	.space	40
okmsg:	.byte	111,107,10
	.byte	0
