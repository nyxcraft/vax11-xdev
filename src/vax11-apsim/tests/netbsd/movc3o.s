/* movc3/movc5 OVERLAP probe.  The VAX spec guarantees the block-move string
 * instructions handle overlapping source/destination (the result is as if
 * the source were fully fetched first) -- NetBSD's libc memmove is nothing
 * but chunked movc3 on that promise.  A naive forward byte loop propagates
 * the first byte when dst > src; the visible casualty was bzip2, whose
 * move-to-front list is shuffled with memmove(pp+1, pp, n): every
 * decompression that moved a symbol up by >= 2 came out corrupt ("abc"
 * round-tripped as "aac").
 *
 * case 1: movc3 dst=src+1 (backward copy required) + completion regs
 * case 2: movc3 dst=src-1 (forward is correct)
 * case 3: movc5 dst=src+1 with fill (moved part backward, then fill)
 * output "ok", exit 0; exit 1 on any mismatch. */
	.text
	.globl	_main
_main:
	.word	0
	/* case 1: "ABCDEFGH" -> memmove(buf+1, buf, 4) -> "AABCDFGH" */
	movc3	$4,buf,buf+1
	tstl	r0			/* completion: r0 = 0 */
	jneq	fail
	movab	buf+4,r4		/* r1 = src+len */
	cmpl	r1,r4
	jneq	fail
	movab	buf+5,r4		/* r3 = dst+len */
	cmpl	r3,r4
	jneq	fail
	movab	buf,r6
	movab	want1,r7
	movl	$8,r5
c1:	cmpb	(r6)+,(r7)+
	jneq	fail
	sobgtr	r5,c1
	/* case 2: "ABCDEFGH" -> memmove(buf2, buf2+1, 4) -> "BCDEEFGH" */
	movc3	$4,buf2+1,buf2
	movab	buf2,r6
	movab	want2,r7
	movl	$8,r5
c2:	cmpb	(r6)+,(r7)+
	jneq	fail
	sobgtr	r5,c2
	/* case 3: "12345678": movc5 slen 3 src buf3 fill 'x' dlen 5 dst buf3+1
	 * -> moved "123" into buf3+1..3 (overlap!), fill buf3+4..5 -> "1123xx78" */
	movc5	$3,buf3,$120,$5,buf3+1
	movab	buf3,r6
	movab	want3,r7
	movl	$8,r5
c3:	cmpb	(r6)+,(r7)+
	jneq	fail
	sobgtr	r5,c3
	/* write "ok\n" and exit 0 */
	pushl	$3
	movab	okmsg,r0
	pushl	r0
	pushl	$1
	pushl	$3
	movl	sp,ap
	chmk	$4
	pushl	$0
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt
fail:	pushl	$1
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
buf:	.byte	65,66,67,68,69,70,71,72		/* ABCDEFGH */
want1:	.byte	65,65,66,67,68,70,71,72		/* AABCDFGH */
buf2:	.byte	65,66,67,68,69,70,71,72		/* ABCDEFGH */
want2:	.byte	66,67,68,69,69,70,71,72		/* BCDEEFGH */
buf3:	.byte	49,50,51,52,53,54,55,56		/* 12345678 */
want3:	.byte	49,49,50,51,120,120,55,56	/* 1123xx78 */
okmsg:	.byte	111,107,10			/* "ok\n" */
