	.text
	.globl _main
_main:
	.word 0
	/* outer(ret, fmt, (long long)0x1122334455667788) */
	pushl $0x11223344	/* val hi -> ap[4] */
	pushl $0x55667788	/* val lo -> ap[3] */
	pushl $0xf000		/* fmt   -> ap[2] */
	pushl $0xe000		/* ret   -> ap[1] */
	calls $4,outer
	movq r0,o		/* r0:r1 = what inner va_arg'd */
	pushl $8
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
outer:	.word 0			/* outer(ret, fmt, ...) : va_start(ap,fmt); inner(ap) */
	movab 12(ap),r6		/* ap_va = &fmt + 4 = AP+12 = &val_lo */
	pushl r6
	calls $1,inner
	ret
inner:	.word 0			/* inner(va_list): va_arg(ap, long long) */
	movl 4(ap),r2		/* ap_va */
	movq (r2),r0		/* r0=lo, r1=hi */
	ret
o:	.long 0,0
