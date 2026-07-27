/* A spread across instruction encoding classes: 0-operand, 1..6 operands, the */
/* branch forms, the 0xFD (G/H) escape and the 0xFF (bug) escape. */
	.text
here:
	nop
	halt
	ret
	rsb
	incl	r0
	pushl	r0
	calls	$0,here
	callg	(r0),here
	addl2	r0,r1
	addl3	r0,r1,r2
	extv	r0,r1,r2,r3
	insv	r0,r1,r2,r3
	movc3	r0,(r1),(r2)
	movc5	r0,(r1),$0,r2,(r3)
	beql	here
	bneq	here
	brb	here
	brw	here
	jmp	here
	aoblss	r0,r1,here
	sobgtr	r0,here
	casel	r0,$0,$1
	addg2	r0,r2
	addh2	r0,r4
	cvtgh	r0,r2
	bugw	$1
	bugl	$2
