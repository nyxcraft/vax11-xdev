	.text
	.globl _main
_main:
	.word 0
	/* mimic printf(fmt, (long long)42): push 42LL as quadword, then fmt, calls $3 */
	movq lit42,r2		/* r2=42, r3=0 */
	movq r2,-(sp)		/* push 42LL: [sp]=lo=42 [sp+4]=hi=0 */
	pushl $0x1234		/* fmt */
	calls $3,func
	/* r0 = {hi:lo} the callee read back; store 8 bytes */
	movq r0,out
	pushl $8
	movab out,r0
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
lit42:	.long 42,0
out:	.long 0,0
func:	.word 0
	/* va_arg(long long): 64-bit arg sits at ap[2],ap[3] = 8(ap),12(ap) */
	movq 8(ap),r0		/* r0=lo r1=hi -- return both */
	ret
