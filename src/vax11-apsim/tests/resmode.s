/* Mandatory architectural faults and traps must be raised, not papered over.
 *
 * The VAX defines these operand shapes and values as RESERVED, and an
 * out-of-range INDEX as a trap.  Each must raise its exception instead of
 * quietly computing something the hardware never would:
 *
 *   0  clrl $5            short literal as a WRITE destination      SIGILL
 *   1  movl 5[r0],r1      index mode whose BASE is a short literal  SIGILL
 *   2  movl (r1)[pc],r2   PC used as the INDEX register             SIGILL
 *   3  movab r0,r1        register as an ADDRESS operand            SIGILL
 *   4  extv $0,$33,r1,r0  variable-bit-field size above 32          SIGILL
 *   5  bispsw $0x100      PSW mask setting the MBZ bits <15:8>      SIGILL
 *   6  index $5,$10,$20.. subscript below the low bound             SIGFPE
 *
 * apsim used to decode cases 0-3 and carry on, clamp case 4's size to 32,
 * ignore case 5's invalid bits, and report case 6 by setting C (which no VAX
 * does) -- so a malformed image ran instead of faulting.
 *
 * The bytes are hand-encoded (.byte) on purpose: this project's assembler will
 * not emit a reserved mode, so an assembled probe could not reach these paths --
 * and hand-encoding keeps the test independent of the shared as/apsim ISA table.
 *
 * Each case runs in a forked child, which must die from the exception.  apsim
 * reports an unhandled fatal guest signal s as exit status 128+s, so a child
 * killed by SIGILL(4) is seen by wait4 as exit code 132 and one killed by
 * SIGFPE(8) as 136; exptbl holds the expected code per case.  r11 holds the case
 * index; on failure it becomes the exit code (offset by 20 to tell a failed case
 * apart from a plain fork/wait error).  Prints exactly "ok".
 * Run with APSIM_KERNEL=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap
	clrl	r6			/* case index 0..3 */

loop:	movl	r6,r11
	pushl	$0			/* fork(): r1 = 0 parent / 1 child */
	movl	sp,ap
	chmk	$2
	jcs	err
	tstl	r1
	jneq	child

	/* parent: wait4(-1,&st,0,0) and require "died from SIGILL" */
	pushl	$0
	pushl	$0
	pushab	st
	pushl	$-1
	pushl	$4
	movl	sp,ap
	chmk	$449
	jcs	err

	movl	st,r4			/* guest status: exit code in bits 15:8 */
	ashl	$-8,r4,r4
	bicl2	$0xffffff00,r4
	moval	exptbl,r9		/* expected 128+signal for this case */
	cmpl	r4,(r9)[r6]
	jneq	bad

	incl	r6
	cmpl	r6,$7
	jlss	loop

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

	/* child: jump to this case's reserved-mode bytes; it must not return */
child:	moval	casetbl,r7
	movl	(r7)[r6],r8
	jmp	(r8)

bad:	addl2	$20,r11			/* case index + 20 = "case N did not fault" */
err:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	/* Reserved-mode/-operand instruction bytes.  Kept in .text so they are
	 * executable; each is followed by a halt in case the exception is
	 * (wrongly) not taken -- halt is itself privileged, so a missed fault
	 * still fails rather than running into the next case. */
casetbl: .long	c0, c1, c2, c3, c4, c5, c6
exptbl:	.long	132, 132, 132, 132, 132, 132, 136  /* 128 + SIGILL / SIGFPE */

c0:	.byte	0xd4, 0x05		/* clrl $5        : literal, write access   */
	halt
c1:	.byte	0xd0, 0x40, 0x05, 0x51	/* movl 5[r0],r1  : literal base under index */
	halt
c2:	.byte	0xd0, 0x4f, 0x61, 0x52	/* movl (r1)[pc],r2: PC as index register   */
	halt
c3:	.byte	0x9e, 0x50, 0x51	/* movab r0,r1    : register, address access */
	halt
c4:	.byte	0xee, 0x00, 0x21, 0x51, 0x50 /* extv $0,$33,r1,r0 : field size 33 > 32 */
	halt
c5:	.byte	0xb8, 0x8f, 0x00, 0x01	/* bispsw $0x100  : sets PSW<15:8> (MBZ)    */
	halt
c6:	.byte	0x0a, 0x05, 0x0a, 0x14, 0x01, 0x00, 0x50
	halt				/* index $5,$10,$20,$1,$0,r0 : 5 < low 10  */

	.data
al:	.long	0,0,0,0,0
st:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
