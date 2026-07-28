/* CTL_QUERY: sysctl node enumeration, which sysctlbyname() is built on.
 *
 * libc cannot turn "kern.osrelease" into a MIB without walking the tree: it
 * issues sysctl({...parent..., CTL_QUERY}) and expects an array of struct
 * sysctlnode back.  apsim answered nothing, so the whole name-based API was
 * dead -- `sysctl kern.osrelease` said "top level name 'kern' is invalid" and
 * `sysctl -a` printed nothing.
 *
 * struct sysctlnode is 96 bytes on the guest (every pointer/size_t field is
 * wrapped in __sysc_pad(), a union with a uint64_t fixing it at 8 bytes):
 *   +0  sysctl_flags   SYSCTL_VERSION|flags|CTLTYPE_*
 *   +4  sysctl_num     the MIB number
 *   +8  sysctl_name[32]
 *
 *   1  the ROOT query ({-2}) enumerates at least kern, vm and hw
 *   2  the first is num=1, type CTLTYPE_NODE, named "kern"
 *   3  the kern query ({1,-2}) enumerates the kern subtree
 *   4  the first is num=1, type CTLTYPE_STRING, named "ostype"
 *   5  a buffer that is too small reports the required size and fails ENOMEM,
 *      which is how a caller learns how much to allocate
 *
 * CTLTYPE_NODE=1, CTLTYPE_STRING=3, SYSCTL_VERSION=0x01000000,
 * CTLFLAG_PERMANENT=0x200; NetBSD ENOMEM=12.  r11 holds the check id; on
 * failure it becomes the exit code.  Prints exactly "ok".  VAX11_UNIVERSE=netbsd.
 */
	.text
	.globl	_main
_main:
	.word	0
	movab	al,ap

	/* --- 1: root query returns 3 nodes (3 * 96 = 288 bytes) --- */
	movl	$1,r11
	movl	$-2,mib			/* {CTL_QUERY} */
	movl	$4096,olen
	pushl	$0			/* newlen */
	pushl	$0			/* newp   */
	pushab	olen
	pushab	buf
	pushl	$1			/* namelen */
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	cmpl	olen,$288		/* at least kern, vm and hw (3 x 96).  A
					 * lower bound, not an equality: the table
					 * grows as nodes are implemented, and this
					 * check is about the enumeration working,
					 * not about how many nodes exist today. */
	jlssu	fail

	/* --- 2: first root child is kern: num 1, CTLTYPE_NODE, name "kern" --- */
	movl	$2,r11
	cmpl	buf+4,$1		/* sysctl_num */
	jneq	fail
	movl	buf,r0			/* sysctl_flags */
	bicl2	$0xfffffff0,r0		/* CTLTYPE_* is the low nibble */
	cmpl	r0,$1			/* CTLTYPE_NODE */
	jneq	fail
	cmpl	buf+8,$0x6e72656b	/* "kern" */
	jneq	fail

	/* --- 3: kern query returns 13 nodes (13 * 96 = 1248) --- */
	movl	$3,r11
	movl	$1,mib			/* {CTL_KERN, CTL_QUERY} */
	movl	$-2,mib+4
	movl	$4096,olen
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	buf
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcs	fail
	cmpl	olen,$1248		/* lower bound, as above */
	jlssu	fail

	/* --- 4: first kern child is ostype: num 1, CTLTYPE_STRING, "ostype" --- */
	movl	$4,r11
	cmpl	buf+4,$1
	jneq	fail
	movl	buf,r0
	bicl2	$0xfffffff0,r0
	cmpl	r0,$3			/* CTLTYPE_STRING */
	jneq	fail
	cmpl	buf+8,$0x7974736f	/* "osty" */
	jneq	fail

	/* --- 5: an undersized buffer reports the needed size and fails ENOMEM --- */
	movl	$5,r11
	movl	$1,mib
	movl	$-2,mib+4
	movl	$8,olen			/* far too small */
	pushl	$0
	pushl	$0
	pushab	olen
	pushab	buf
	pushl	$2
	pushab	mib
	pushl	$6
	movl	sp,ap
	chmk	$202
	jcc	fail			/* must FAIL */
	cmpl	r0,$12			/* ENOMEM */
	jneq	fail
	cmpl	olen,$1248		/* ...having reported the size needed */
	jlssu	fail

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

fail:	pushl	r11
	pushl	$1
	movl	sp,ap
	chmk	$1
	halt

	.data
al:	.long	0,0,0,0,0,0,0
mib:	.long	0,0
olen:	.long	0
okmsg:	.byte	111,107,10
	.byte	0
	.align	2
buf:	.space	4096
