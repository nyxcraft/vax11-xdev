	.text
	.globl _main
_main:
	.word 0
	movl 8(sp),r1		/* r1 = argv[1] */
	movzbl (r1),r0		/* r0 = argv[1][0] = selector char */
	casel r0,$100,$8	/* base 'd'=100, limit 8 -> chars 100..108 */
tab:	.word cd-tab		/* 100 d */
	.word cx-tab		/* 101 e */
	.word cx-tab		/* 102 f */
	.word cx-tab		/* 103 g */
	.word ch-tab		/* 104 h */
	.word cx-tab		/* 105 i */
	.word cj-tab		/* 106 j */
	.word cx-tab		/* 107 k */
	.word cl-tab		/* 108 l */
	movb $63,ch0		/* '?' out-of-range fall-through */
	brb wr
cd:	movb $68,ch0
	brb wr
ch:	movb $72,ch0
	brb wr
cj:	movb $74,ch0
	brb wr
cl:	movb $76,ch0
	brb wr
cx:	movb $88,ch0
wr:	pushl $1
	movab ch0,r0
	pushl r0
	pushl $1
	pushl $3
	movl sp,ap
	chmk $4
	pushl $0
	pushl $1
	movl sp,ap
	chmk $1
	halt
ch0:	.byte 0
