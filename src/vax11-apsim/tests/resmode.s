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
 *   7  extv $0,$8,$5,r0   short literal as a variable-bit-field BASE SIGILL
 *   8  bbs $0,$5,.        the same, in the branch-on-bit form        SIGILL
 *
 * Case 9 is not about raising the fault but about the state left behind.  A VAX
 * fault is DEFINED by being restartable -- the registers and memory are left as
 * if the instruction had not begun -- and autoincrement breaks that on its own:
 * in `movl (r6)+,5[r0]' the source specifier bumps r6 before the destination is
 * found to be reserved, so a restart would bump it twice.  Checked in the parent
 * (it needs to survive the fault), by catching SIGILL and reading r6 back.
 *
 * apsim used to decode cases 0-3 and carry on, clamp case 4's size to 32,
 * ignore case 5's invalid bits, and report case 6 by setting C (which no VAX
 * does) -- so a malformed image ran instead of faulting.
 *
 * Cases 7 and 8 are the field access type's own rule.  A field BASE is a place,
 * not a value, so a short literal there is reserved -- but as/instrs spells the
 * operand ACCR+TYPB, an ordinary byte read, under which a literal is perfectly
 * legal.  apsim therefore took the literal, treated 0 as the base address, and
 * extracted eight bits from address 0.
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
 * Run with VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap
	clrl	r6			/* case index 0..8 */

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
	cmpl	r6,$9	/* 0..8 in children; case 9 runs in the parent */
	jlss	loop

	/* --- 9: a fault leaves the autoincrement register untouched --- */
	movl	$9,r11
	movab	fh,sa			/* sigaction(SIGILL, &sa, 0, 0, 0) */
	movl	$0,sa+4
	movl	$0,sa+8
	movl	$0,sa+12
	movl	$0,sa+16
	movl	$0,sa+20
	pushl	$0
	pushl	$0
	pushl	$0
	pushab	sa
	pushl	$4
	pushl	$5
	movl	sp,ap
	chmk	$340
	jcs	err

	movab	scratch,r6
	movl	r6,r7			/* remember what it was */
	jsb	sfx			/* faults; the handler steps over it */
	cmpl	r6,r7
	jneq	err			/* r6 must NOT have been bumped */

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
casetbl: .long	c0, c1, c2, c3, c4, c5, c6, c7, c8
exptbl:	.long	132, 132, 132, 132, 132, 132, 136, 132, 132 /* 128 + SIGILL / SIGFPE */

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
c7:	.byte	0xee, 0x00, 0x08, 0x05, 0x50 /* extv $0,$8,$5,r0 : literal as field base */
	halt
c8:	.byte	0xe0, 0x00, 0x05, 0x00	/* bbs $0,$5,.     : literal as field base   */
	halt

	/* case 9: the faulting instruction must leave r6 alone.
	 *   movl (r6)+,5[r0]   ->  d0 86 40 05
	 * The source is autoincrement (mode 8, r6); the destination is index
	 * mode over a short-literal base, which is reserved.  Encoded by hand
	 * for the same reason as the rest. */
sfx:	.byte	0xd0, 0x86, 0x40, 0x05
	rsb

	/* handler(signo, code, scp): the fault leaves the PC on the instruction,
	 * so step the saved PC past its four bytes rather than looping on it. */
fh:	.word	0
	movl	12(ap),r0
	addl2	$4,20(r0)
	ret

	.data
al:	.long	0,0,0,0,0,0
sa:	.long	0,0,0,0,0,0
scratch: .long	0,0
st:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
