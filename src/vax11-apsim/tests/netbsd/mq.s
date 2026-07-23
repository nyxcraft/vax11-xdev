	.text
	.globl _main
_main:
	.word 0
	movab v,r2
	movq (r2),r4		/* mode 6: (Rn) register-deferred */
	movq r4,o+0
	movq (r2)+,r6		/* mode 8: (Rn)+ autoincrement */
	movq r6,o+8
	movab v,r3
	movq 0(r3),r8		/* mode A/C: 0(Rn) displacement */
	movq r8,o+16
	movl $v,r1
	movq *p,r10		/* mode 9 deferred via pointer p -> v */
	movq r10,o+24
	pushl $32
	movab o,r0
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
v:	.long 0x11111111,0x22222222
p:	.long v
o:	.long 0,0,0,0,0,0,0,0
