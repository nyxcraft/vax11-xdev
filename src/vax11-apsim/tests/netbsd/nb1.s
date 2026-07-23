	.text
	.globl	_main
_main:
	/* entry-mask slot: the kernel (and apsim) start an ELF at e_entry + 2,
	 * past the procedure register-save mask -- crt0 pads it with nops */
	nop
	nop
	/* position-independent: build "hi\n" on the stack, no symbol refs */
	pushl	$0x000a6968		/* bytes 'h'(68) 'i'(69) '\n'(0a) 00, little-endian */
	movl	sp,r6			/* r6 = &string */
	/* write(1, r6, 3)  -- NetBSD SYS_write = 4 */
	pushl	$3
	pushl	r6
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	/* exit(0)  -- NetBSD SYS_exit = 1 */
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
