/* regress.s -- regression probes for bugs fixed recently in vax11-apsim.
 *
 * Prints exactly "ok" and exits 0 on success; on any failure exits with the
 * failing test id (r11).
 *
 * chmk convention (see tests/syscov.s / tests/lwp.s): AP points at an arg
 * block whose first longword is the arg count, args follow at AP+4, AP+8, ...
 * We set AP once and rebuild `al` per call.  On error the emulator sets carry
 * and puts the guest errno in R0 (-> jcs fail); success clears carry, R0=rv.
 * chmk sets ONLY carry, so N/Z tests need an explicit tstl/cmpl/bitl first.
 *
 * BUG 1 -- fcntl F_GETFL/F_SETFL flag translation (the gdb-hang fix):
 *   The guest's O_NONBLOCK is 0x4 (4.2BSD/NetBSD) but Linux O_NONBLOCK is
 *   0x800.  fl_g2h/fl_h2g must translate.  Before the fix a pipe the guest
 *   set non-blocking stayed blocking, hanging gdb's serial_event drain read.
 *   We set O_NONBLOCK via F_SETFL on a pipe fd (guest bit 0x4) and read it
 *   back with F_GETFL, asserting the guest bit 0x4 is present and the Linux
 *   bit 0x800 does NOT leak into the guest-visible flags.
 *
 * BUG 2 -- directory read EOF: reads of a directory snapshot past the end
 *   must return 0 (clean EOF), never an error (carry) or garbage.  We drain a
 *   directory to completion and assert every read succeeded and the final one
 *   returned exactly 0 after real data was seen.
 *
 * fcntl cmd numbers (apsim_syscall.c case 92): F_GETFL=3, F_SETFL=4.
 * Guest file-status bits: O_NONBLOCK=0x4, O_APPEND=0x8, O_ASYNC=0x40.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* a pipe gives two fds whose status flags we can flip and read back */
	movl	$0,al			/* pipe(): R0=readfd, R1=writefd */
	chmk	$42
	jcs	fail
	movl	r0,r6			/* r6 = read end (the fd we probe) */
	movl	r1,r7			/* r7 = write end */

	/* ---- 1: baseline F_GETFL -- O_NONBLOCK (0x4) initially CLEAR --- */
	movl	$1,r11
	movl	$3,al
	movl	r6,al+4
	movl	$3,al+8			/* cmd = F_GETFL */
	movl	$0,al+12
	chmk	$92
	jcs	fail
	bitl	$0x4,r0			/* Z set if guest O_NONBLOCK clear */
	jneq	fail			/* fires if it was (wrongly) already set */

	/* ---- 2: F_SETFL guest O_NONBLOCK (0x4) succeeds --------------- */
	movl	$2,r11
	movl	$3,al
	movl	r6,al+4
	movl	$4,al+8			/* cmd = F_SETFL */
	movl	$0x4,al+12		/* arg = guest O_NONBLOCK */
	chmk	$92
	jcs	fail

	/* ---- 3: F_GETFL shows guest 0x4 SET and Linux 0x800 absent ---- */
	movl	$3,r11
	movl	$3,al
	movl	r6,al+4
	movl	$3,al+8			/* cmd = F_GETFL */
	movl	$0,al+12
	chmk	$92
	jcs	fail
	bitl	$0x4,r0			/* guest O_NONBLOCK must be present */
	jeql	fail			/* fires if bit 0x4 is clear */
	bitl	$0x800,r0		/* Linux O_NONBLOCK must NOT leak through */
	jneq	fail			/* fires if the host 0x800 bit appears */

	/* ---- 4: reverse translation clean -- clear it, verify 0x4 gone- */
	movl	$4,r11
	movl	$3,al
	movl	r6,al+4
	movl	$4,al+8			/* cmd = F_SETFL */
	movl	$0,al+12		/* arg = 0: clear all status flags */
	chmk	$92
	jcs	fail
	movl	$3,al
	movl	r6,al+4
	movl	$3,al+8			/* cmd = F_GETFL */
	movl	$0,al+12
	chmk	$92
	jcs	fail
	bitl	$0x4,r0			/* O_NONBLOCK must be clear again */
	jneq	fail

	movl	$1,al			/* close(readfd) */
	movl	r6,al+4
	chmk	$6
	jcs	fail
	movl	$1,al			/* close(writefd) */
	movl	r7,al+4
	chmk	$6
	jcs	fail

	/* ---- 5: directory read EOF -- drain "/tmp", clean 0 at end ----- */
	movl	$5,r11
	movl	$3,al
	movab	dpath,al+4		/* "/tmp" */
	movl	$0,al+8			/* flags = O_RDONLY */
	movl	$0,al+12		/* mode (unused without O_CREAT) */
	chmk	$5
	jcs	fail
	movl	r0,r6			/* r6 = directory fd */

	clrl	r9			/* r9 = total bytes read */
	movl	$100000,r10		/* r10 = iteration guard (no infinite loop) */
rdloop:
	movl	$3,al			/* read(dirfd, dbuf, 4096) */
	movl	r6,al+4
	movab	dbuf,al+8
	movl	$4096,al+12
	chmk	$3
	jcs	fail			/* a read past end must NOT error */
	tstl	r0
	jeql	rdeof			/* rv == 0 -> clean EOF */
	jlss	fail			/* rv < 0 with carry clear == garbage */
	addl2	r0,r9			/* accumulate real bytes */
	sobgtr	r10,rdloop		/* guard against a runaway (never-EOF) loop */
	jbr	fail			/* guard exhausted -> EOF never arrived */
rdeof:
	tstl	r9			/* must have seen actual directory data */
	jleq	fail

	movl	$1,al			/* close(dirfd) */
	movl	r6,al+4
	chmk	$6
	jcs	fail

	/* ---- success: write "ok\n" and exit 0 ------------------------- */
	movl	$3,al			/* write(1, "ok\n", 3) */
	movl	$1,al+4
	movab	okmsg,al+8
	movl	$3,al+12
	chmk	$4
	clrl	r0
	jbr	ex

fail:	movl	r11,r0			/* exit code = failing test id */
ex:	movl	$1,al			/* exit(r0) */
	movl	r0,al+4
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0,0,0,0		/* arg-list block: count + up to 7 args */
dbuf:	.space	4096			/* directory read buffer */
okmsg:	.byte	111,107,10		/* "ok\n" */
	.byte	0
dpath:	.byte	47,116,109,112		/* "/tmp" */
	.byte	0
