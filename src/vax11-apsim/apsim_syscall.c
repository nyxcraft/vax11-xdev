#include "apsim.h"

/* File-status flags (fcntl F_GETFL/F_SETFL) differ between the guest's BSD
 * numbering (4.2BSD FNDELAY=04 FAPPEND=010 FASYNC=0100 -- NetBSD keeps the
 * same values as O_NONBLOCK/O_APPEND/O_ASYNC) and Linux's (0x800/0x400/
 * 0x2000).  Passing them raw silently dropped O_NONBLOCK: guest 0x4 means
 * nothing to Linux, so a pipe the guest set non-blocking stayed blocking --
 * which left gdb's serial_event pipes blocking and hung its event loop's
 * drain read (serial_event_clear) forever on the first empty poll.
 */

static int
fl_g2h(int gf)
{
	int hf = 0;

	if (gf & 0x04)
		hf |= O_NONBLOCK;

	if (gf & 0x08)
		hf |= O_APPEND;

	if (gf & 0x40)
		hf |= O_ASYNC;

	return hf;
}

static int
fl_h2g(int hf)
{
	int gf = hf & 3; /* access mode matches */

	if (hf & O_NONBLOCK)
		gf |= 0x04;

	if (hf & O_APPEND)
		gf |= 0x08;

	if (hf & O_ASYNC)
		gf |= 0x40;

	return gf;
}

/* Translate a guest open(2)/openat(2) flag word to host flags.
 *
 * ONE table for every caller.  open(2) and openat(2) used to carry separate
 * hand-maintained copies, and they drifted: openat translated NetBSD's
 * O_CLOEXEC/O_NOFOLLOW/O_DIRECTORY while open silently dropped them, so the same
 * guest request behaved differently depending on which entry point libc chose --
 * a descriptor opened O_CLOEXEC through open(2) survived exec.
 *
 * Only the access mode and NONBLOCK 0x04 / APPEND 0x08 are common ground.
 * Above those the three lineages DIVERGE, so the rest is personality-gated:
 *
 *   System III/V put O_CREAT/O_TRUNC/O_EXCL at 0400/01000/02000 -- one bit
 *     below their BSD namesakes.  The old shared table used the BSD values for
 *     every non-NetBSD guest, so a SysV O_CREAT was dropped and creating a file
 *     through open(2) failed with ENOENT.
 *   4.2/4.3BSD put FSHLOCK/FEXLOCK at 0x080/0x100, exactly where NetBSD puts
 *     O_SYNC/O_NOFOLLOW.
 *   NetBSD adds O_NOCTTY/O_DIRECTORY/O_CLOEXEC far above anything the a.out
 *     lineage defines.
 *
 * Bits with no Linux equivalent are dropped rather than mis-mapped: O_ALT_IO,
 * O_REGULAR, O_NOSIGPIPE, O_EXEC, O_SEARCH, and NetBSD's O_DIRECT (a hint there,
 * but a hard alignment contract on Linux -- honouring it would break ordinary
 * unaligned guest I/O).
 *
 * *lockmode receives LOCK_SH/LOCK_EX for an open-time file lock, which Linux
 * cannot express as an open flag; the caller applies it with open_apply_lock().
 */

static int
open_flags_g2h(uint32_t gf, int *lockmode)
{
	int hf = (gf & 3) == 0 ? O_RDONLY : (gf & 3) == 1 ? O_WRONLY
							  : O_RDWR;

	*lockmode = 0;

	/* -- the access mode and the low two bits are identical everywhere -- */

	if (gf & 0x0004)
		hf |= O_NONBLOCK; /* FNDELAY / O_NDELAY / O_NONBLOCK */

	if (gf & 0x0008)
		hf |= O_APPEND;

	if (Ksvr2) { /* System III / System V R2 <fcntl.h> -- these sit one bit
		      * BELOW their BSD namesakes (O_CREAT 0400 vs FCREAT 01000),
		      * so the BSD table silently dropped a SysV O_CREAT and every
		      * "create this file" open failed with ENOENT. */
		if (gf & 0020)
			hf |= O_SYNC;

		if (gf & 0400)
			hf |= O_CREAT;

		if (gf & 01000)
			hf |= O_TRUNC;

		if (gf & 02000)
			hf |= O_EXCL;

		return hf; /* System V has no open-time lock flags */
	}

	/* -- BSD lineage and NetBSD agree on these three -- */

	if (gf & 0x0200)
		hf |= O_CREAT;

	if (gf & 0x0400)
		hf |= O_TRUNC;

	if (gf & 0x0800)
		hf |= O_EXCL;

	if (Knetbsd) { /* NetBSD sys/fcntl.h */
		if (gf & 0x00000010)
			*lockmode = LOCK_SH; /* O_SHLOCK */

		if (gf & 0x00000020)
			*lockmode = LOCK_EX; /* O_EXLOCK */

		if (gf & 0x00000040)
			hf |= O_ASYNC; /* O_ASYNC */

		if (gf & 0x00000080)
			hf |= O_SYNC; /* O_SYNC */

		if (gf & 0x00000100)
			hf |= O_NOFOLLOW; /* O_NOFOLLOW */

		if (gf & 0x00008000)
			hf |= O_NOCTTY; /* O_NOCTTY */

#ifdef O_DSYNC

		if (gf & 0x00010000)
			hf |= O_DSYNC; /* O_DSYNC */

#endif
#ifdef O_RSYNC

		if (gf & 0x00020000)
			hf |= O_RSYNC; /* O_RSYNC */

#endif

		if (gf & 0x00200000)
			hf |= O_DIRECTORY; /* O_DIRECTORY */

		if (gf & 0x00400000)
			hf |= O_CLOEXEC; /* O_CLOEXEC */
	}
	else { /* 4.2/4.3BSD sys/file.h; FMARK/FDEFER (0x10/0x20) were kernel-
		* internal and never reached open(2) from user code */
		if (gf & 0x0040)
			hf |= O_ASYNC; /* FASYNC  */

		if (gf & 0x0080)
			*lockmode = LOCK_SH; /* FSHLOCK */

		if (gf & 0x0100)
			*lockmode = LOCK_EX; /* FEXLOCK */
	}

	return hf;
}

/* Apply an open-time file lock (O_SHLOCK/O_EXLOCK, FSHLOCK/FEXLOCK) that Linux
 * has no open flag for.  A blocking lock drops the GIL so a sibling LWP keeps
 * running.  On failure the descriptor is closed and -1 returned with errno set,
 * which is what the guest's open(2) reports.
 */

static int
open_apply_lock(int fd, int lockmode, int hf)
{
	int r, se;

	if (!lockmode)
		return 0;

	if (hf & O_NONBLOCK)
		r = flock(fd, lockmode | LOCK_NB);
	else {
		gil_block_enter(); /* may wait on another holder */
		r = flock(fd, lockmode);
		gil_block_leave();
	}

	if (r == 0)
		return 0;

	se = errno;
	close(fd);
	errno = se;
	return -1;
}

/* ---- sysctl node table, for CTL_QUERY -------------------------------------
 * libc's sysctlbyname() cannot resolve a name without walking the tree: it
 * issues sysctl({...parent..., CTL_QUERY}) and expects an array of struct
 * sysctlnode describing that node's children.  apsim answered nothing, so every
 * name-based lookup failed -- `sysctl kern.osrelease` reported "top level name
 * 'kern' is invalid" and `sysctl -a` printed nothing, taking the whole
 * sysctlbyname API with it.
 *
 * This table advertises exactly the nodes apsim actually answers, so a name
 * resolves only if the numeric handler really implements it.
 */

#define SC_NODE 1 /* CTLTYPE_* */
#define SC_INT 2
#define SC_STRING 3
#define SC_QUAD 4
#define SC_STRUCT 5

struct sysctl_ent {
	int parent; /* top-level MIB number, or 0 for the tree root */
	int num;
	const char *name;
	int type;
	uint32_t dsize; /* data size where fixed, else 0 */
};

static const struct sysctl_ent Sysctl_tab[] = {
	/* root */
	{0, 1, "kern", SC_NODE, 0},
	{0, 2, "vm", SC_NODE, 0},
	{0, 6, "hw", SC_NODE, 0},
	{0, 7, "machdep", SC_NODE, 0},

	/* CTL_KERN */
	{1, 1, "ostype", SC_STRING, 0},
	{1, 2, "osrelease", SC_STRING, 0},
	{1, 4, "version", SC_STRING, 0},
	{1, 10, "hostname", SC_STRING, 0},
	{1, 12, "clockrate", SC_STRUCT, 20},
	{1, 18, "ngroups", SC_INT, 4},
	{1, 22, "domainname", SC_STRING, 0},
	{1, 47, "proc2", SC_STRUCT, 0},
	{1, 49, "fscale", SC_INT, 4},
	{1, 50, "ccpu", SC_INT, 4},
	{1, 51, "cp_time", SC_STRUCT, 40},
	{1, 64, "lwp", SC_STRUCT, 0},
	{1, 59, "tkstat", SC_NODE, 0},
	{1, 81, "arandom", SC_STRUCT, 0},

	/* CTL_VM */
	{2, 1, "vmmeter", SC_STRUCT, 0},
	{2, 2, "loadavg", SC_STRUCT, 16},
	{2, 5, "uvmexp2", SC_STRUCT, 712},
	{2, 9, "maxslp", SC_INT, 4},
	{2, 10, "uspace", SC_INT, 4},

	/* CTL_HW */
	{6, 1, "machine", SC_STRING, 0},
	{6, 2, "model", SC_STRING, 0},
	{6, 3, "ncpu", SC_INT, 4},
	{6, 4, "byteorder", SC_INT, 4},
	{6, 5, "physmem", SC_INT, 4},
	{6, 6, "usermem", SC_INT, 4},
	{6, 7, "pagesize", SC_INT, 4},
	{6, 9, "iostats", SC_STRUCT, 0},
	{6, 11, "alignbytes", SC_INT, 4},
	{6, 12, "machine_arch", SC_STRING, 0},
	{6, 13, "physmem64", SC_QUAD, 8},
	{6, 14, "usermem64", SC_QUAD, 8},
	{6, 16, "ncpuonline", SC_INT, 4},

	/* CTL_MACHDEP */
	{7, 4, "booted_kernel", SC_STRING, 0},
};

/* struct sysctlnode is 96 bytes on the guest: every pointer and size_t field is
 * wrapped in __sysc_pad(), a union with a uint64_t that fixes each at 8 bytes so
 * the layout matches between 32- and 64-bit userlands. */
#define SC_NODESZ 96
#define SYSCTL_VERSION_1 0x01000000u
#define SC_FLAG_PERMANENT 0x00000200u

/* Write one struct sysctlnode for `en` at guest address va. */

static void
sysctl_put_node(uint32_t va, const struct sysctl_ent *en, int nkids)
{
	uint32_t k;

	for (k = 0; k < SC_NODESZ; k += 4)
		w32(va + k, 0);

	w32(va + 0, SYSCTL_VERSION_1 | SC_FLAG_PERMANENT | (uint32_t)en->type);
	w32(va + 4, (uint32_t)en->num);

	for (k = 0; k < 32 && en->name[k]; k++)
		wb(va + 8 + k, (unsigned char)en->name[k]);

	/* 40 sysctl_ver and 44 __rsvd stay 0; 48.. is the union */

	if (en->type == SC_NODE) {
		w32(va + 48, (uint32_t)nkids); /* suc_csize */
		w32(va + 52, (uint32_t)nkids); /* suc_clen  */
	}

	w32(va + 64, en->dsize); /* _sysctl_size (padded to 8 bytes) */
}

/* Translate a guest socket (domain, type) pair to the host's, for every call
 * that creates a socket -- socket(), __socket30() and socketpair().  One
 * translator, for the reason open_flags_g2h() exists: the alternative is a copy
 * per entry point, and copies drift.
 *
 * TYPE.  NetBSD packs creation flags into the HIGH bits of `type` --
 * SOCK_CLOEXEC 0x10000000, SOCK_NONBLOCK 0x20000000, SOCK_NOSIGPIPE 0x40000000
 * (mask 0xf0000000) -- where Linux uses entirely different values (SOCK_CLOEXEC
 * 0x80000, SOCK_NONBLOCK 0x800).  Passing the guest word through did not merely
 * lose the flag: Linux REJECTS unrecognised type bits, so a NetBSD binary
 * asking for SOCK_STREAM|SOCK_CLOEXEC got EINVAL and no socket at all.
 * SOCK_NOSIGPIPE has no Linux counterpart (Linux spells it MSG_NOSIGNAL per
 * send, which needs per-descriptor state apsim does not keep); it is accepted
 * and dropped, so such a guest can still take SIGPIPE on a dead peer.
 * The a.out lineage has no type flags at all -- SOCK_* are just 1..5 -- so its
 * type word passes through and the host validates it.
 *
 * DOMAIN.  AF_UNIX(1) and AF_INET(2) hold the same values in every personality;
 * AF_INET6 does NOT -- NetBSD numbers it 24, which on Linux is AF_PPPOX, so
 * passing it through would have created a socket in an unrelated family.  It is
 * translated here, and the sockaddr converters carry the matching 28-byte
 * sockaddr_in6.  Any other family is refused with EAFNOSUPPORT, since apsim's
 * sockaddr layer cannot express it.
 */

static int
sock_g2h(uint32_t gdom, uint32_t gtype, int *hdom, int *htype, int *perr)
{
	if (gdom == 24 && Knetbsd)
		*hdom = AF_INET6; /* NetBSD numbers it 24, Linux 10 */
	else if (gdom == AF_UNIX || gdom == AF_INET)
		*hdom = (int)gdom; /* identical on both */
	else {
		*perr = EAFNOSUPPORT;
		return -1;
	}

	if (!Knetbsd) {
		*htype = (int)gtype; /* no flag bits in this lineage */
		return 0;
	}

	*htype = (int)(gtype & ~0xf0000000u); /* SOCK_FLAGS_MASK */

	if (gtype & 0x10000000)
		*htype |= SOCK_CLOEXEC;

	if (gtype & 0x20000000)
		*htype |= SOCK_NONBLOCK;

	return 0;
}

/* Allocate a buffer for a transfer whose length the GUEST chose.
 *
 * Two invariants, and both matter: the length is clamped to GIOMAX before it
 * reaches malloc, so a guest cannot ask the host for an arbitrary allocation
 * (a short read or write is legal, which is what makes clamping a correct
 * answer rather than an error); and a zero length still yields a real pointer,
 * because malloc(0) may return NULL and the callers test NULL for failure.
 *
 * *np is updated to the clamped length -- the caller must use it and not the
 * value it asked for.  Named because the clamp is the threat model's promise
 * about guest-controlled sizes, and five hand-written copies of a promise is
 * five places for it to quietly stop being kept.
 */

static char *
guest_buf(uint32_t *np)
{
	if (*np > GIOMAX)
		*np = GIOMAX;

	return malloc(*np ? *np : 1);
}

/* ---- syscall coordinator ------------------------------------------------- *
 * do_syscall() below is one large switch, one case per syscall number.  A case
 * decodes its arguments and sets the locals rv/rv2 (the values returned in
 * R0/R1) and e (an errno, 0 on success), then breaks; the small coordinator
 * here owns what is common to every syscall -- the entry/exit trace and, most
 * importantly, the ERESTART decision.  Context-replacing calls (exit, a
 * successful execve, sigreturn, setcontext, ...) install their own registers
 * and return from do_syscall directly, bypassing this path.
 *
 * The switch is long because the syscall table is long, and it stays one
 * switch on purpose: a case is the whole implementation of its call, so the
 * question "what does the guest get for number N" has exactly one place to
 * look.  Navigate it by the `---- ` banners, which run in this order:
 *
 *     personality remap        low numbers NetBSD reassigned (27-32, 46-63)
 *     v7 / 4.1BSD core         the numbers every lineage shares
 *     4.2BSD reliable signals  sigvec/sigblock/sigsetmask/sigreturn
 *     4.2BSD stat family       the 64-byte struct stat
 *     System V IPC             msg/sem/shm, reserved in the BSD lineage
 *     BSD sockets              opt-in via APSIM_NET
 *     4.2BSD filesystem        host passthrough
 *     more 4.2/4.3 user mode
 *     NetBSD/vax personality   the numbers that diverge from BSD
 *     libpthread LWP          park/unpark, _lwp_*
 *     the *at family
 *
 * Within a group the cases are in the order the ABI assigns, not numeric
 * order, so a related pair (open/openat, stat/fstatat) sits together.
 */

/*
 * Syscalls that a caught signal NEVER transparently restarts: any deliverable
 * signal makes them return EINTR (the historical BSD behaviour Linux still
 * documents in signal(7)).  Kept in one named place rather than as a bare
 * number list buried in the restart code.
 */
static int
syscall_never_restarts(uint32_t code)
{
	return code == 93 || code == 417	/* select / __select50	 */
	    || code == 209			/* poll			 */
	    || code == 29			/* pause		 */
	    || code == 111 || code == 294	/* sigpause / __sigsuspend14 */
	    || code == 435 || code == 501;	/* __kevent50 / __kevent100 */
}

/*
 * A blocking call came back EINTR.  The guest may only see that error if a
 * handler installed with interrupt semantics is about to run (or the call is a
 * never-restart one).  Otherwise -- a handler with SA_RESTART (the 4.2 sigvec
 * default), a job-control stop, an ignored signal, or a host signal with no
 * guest mapping at all -- the interruption must be invisible, so the call is
 * re-issued.  Returns 1 to restart (the caller backs R[PC] up to the chmk),
 * 0 to deliver EINTR.  The registers a re-issue depends on (r0/r1 for wait3,
 * the CC bits selecting it) are saved/restored around any handler, so they are
 * untouched here.  For a job-control stop or an ignored signal, pause/sigsuspend
 * simply re-enter the wait -- exactly POSIX's "stops do not wake it".
 */
static int
syscall_should_restart(uint32_t code)
{
	int s, handler = 0, interrupts = 0;
	int never = syscall_never_restarts(code);

	for (s = 1; s < 32; s++) {
		if ((!Pending[s] && !Cur->tpending[s]) || (Gsigmask & sigbit(s)))
			continue;

		if (Gsig[s] > 1) {
			handler = 1;

			if (!(Gsig_flags[s] & 2))
				interrupts = 1;
		}
	}

	return !handler || !(never || interrupts);
}

/* Trace one syscall entry: "[Ln sys N]". */
static void
syscall_trace_enter(uint32_t code)
{
	if (TraceSys)
		fprintf(stderr, "[L%d sys %u]", Cur ? Cur->lid : 0, code);
}

/*
 * Commit an ordinary syscall result.  Restart if a blocking EINTR must stay
 * invisible; otherwise write R0/R1 and the error carry via syscall_ret() and
 * trace the outcome.
 */
static void
syscall_finish(uint32_t code, long rv, long rv2, int e)
{
	if (SyscallFault) {
		/* Marshalling touched an address the guest does not have.  That is
		 * EFAULT, not a signal -- and reporting it also stops a bogus
		 * pointer from quietly allocating guest pages a syscall at a time. */
		SyscallFault = 0;

		if (!e) {
			e = EFAULT;
			rv = -1;
		}
	}

	if (e == EINTR && syscall_should_restart(code)) {
		R[PC] = ChmkPC;

		if (TraceSys)
			fprintf(stderr, " -> restart\n");

		return;
	}

	syscall_ret((uint32_t)rv, (uint32_t)rv2, e);

	if (TraceSys) {
		if (e)
			fprintf(stderr, " -> err %d\n", e);
		else
			fprintf(stderr, " -> %ld\n", rv);
	}
}

/* NetBSD MSG_* flag bits diverge from the host's above the first three
 * (OOB/PEEK/DONTROUTE), so a recv/send/recvmsg flag word -- and the msg_flags a
 * recvmsg reports back -- must be translated per personality rather than passed
 * through raw.  Callers apply these only under Knetbsd; the BSD lineage's flags
 * match the host in the bits it actually uses.
 */
static int
msgfl_g2h(uint32_t g)
{
	int h = 0;

	if (g & 0x0001) h |= MSG_OOB;
	if (g & 0x0002) h |= MSG_PEEK;
	if (g & 0x0004) h |= MSG_DONTROUTE;
	if (g & 0x0008) h |= MSG_EOR;
	if (g & 0x0010) h |= MSG_TRUNC;
	if (g & 0x0020) h |= MSG_CTRUNC;
	if (g & 0x0040) h |= MSG_WAITALL;
	if (g & 0x0080) h |= MSG_DONTWAIT;
	if (g & 0x0400) h |= MSG_NOSIGNAL;
	return h;
}

static uint32_t
msgfl_h2g(int h)
{
	uint32_t g = 0;

	if (h & MSG_OOB)       g |= 0x0001;
	if (h & MSG_PEEK)      g |= 0x0002;
	if (h & MSG_DONTROUTE) g |= 0x0004;
	if (h & MSG_EOR)       g |= 0x0008;
	if (h & MSG_TRUNC)     g |= 0x0010;
	if (h & MSG_CTRUNC)    g |= 0x0020;
	return g;
}

/* Private dispatch slots for NetBSD-only meanings of syscall numbers the
 * BSD/SysV lineage already uses for something else.  Remapping into this range
 * (far above any real syscall number) lets the shared switch keep its BSD cases
 * untouched while the NetBSD personality reaches a different handler -- the same
 * technique as the socket low-cluster, which could reuse the compat_43 numbers
 * because apsim already implemented them.
 */
#define NBSYS(n) (0x1000u + (n))
#define NBSYS_COMPAT NBSYS(0) /* a NetBSD compat_* stub apsim does not implement */
#define B44(n) (0x2000u + (n)) /* a 4.4BSD call whose number the earlier lineage
				* spends on something unrelated; see the K44
				* remap in do_syscall */
#define OBSD(n) (0x3000u + (n)) /* an OpenBSD call with an OpenBSD-specific SHAPE
				 * (getentropy, the TCB pair, pipe-to-array, its own
				 * struct stat) -- handled by a dedicated per-shape case
				 * rather than remapped onto a canonical number whose
				 * marshalling would differ; see the Kopenbsd remap. */

/* OpenBSD/vax thread-control-block pointer (arch/vax __get_tcb/__set_tcb).  One
 * cell is enough for the single-threaded programs apsim runs; __tfork (real
 * threads) is refused, so no per-LWP TCB is needed. */
static uint32_t OpenbsdTcb;

/* ---- per-universe syscall remap tables --------------------------------------
 * The emerging per-universe (guest-number -> handler+shape) map, replacing the
 * scattered `if (Kxxx) switch{}' remap blocks.  Each entry maps a guest syscall
 * number to the canonical case the shared handler switch implements -- a plain
 * number, or a B44()/OBSD()/NBSYS() synthetic code a shaped handler serves --
 * plus a per-call shape selector.  ONE table is the whole story of a universe's
 * ABI mapping; a number the table omits passes through unchanged (identity), and
 * a number it lists can never fall through to the wrong (older-era) handler.
 * Terminated by {0}; guest 0 (indirect syscall) is resolved before remap. */
enum {
	SR_QUAD = 1,	/* the call takes a quad (64-bit) length/offset argument */
	SR_STAT = 2,	/* marshal a 4.4 96-byte struct stat (sets K44stat)       */
};
struct sremap { uint16_t guest, canon, flags; };
#define R(g, c)  { (g), (c), 0 }		/* guest g -> canonical c, plain shape */
#define RQ(g, c) { (g), (c), SR_QUAD }		/* ...with a quad length/offset arg    */
#define RS(g, c) { (g), (c), SR_STAT }		/* ...marshalling the 4.4 96-byte stat */

static uint32_t
sremap_apply(const struct sremap *t, uint32_t code, int *stat44, int *quad)
{
	for (; t->guest; t++)
		if (t->guest == code) {
			if (t->flags & SR_STAT)
				*stat44 = 1;

			if (t->flags & SR_QUAD)
				*quad = 1;

			return t->canon;
		}

	return code; /* identity: same number, same shape */
}

/* OpenBSD/vax (2.7-5.8).  Its own renumbering + the 4.4-shared calls it keeps at
 * 4.4's numbers -- one place, instead of the Kopenbsd block plus inheriting the
 * K44 block.  stat/gettimeofday go to OBSD() shaped handlers that pick 32- vs
 * 64-bit by Kobsd64; 291/292/293 are the <=5.4 "t32_*" stat numbers. */
static const struct sremap OpenbsdRemap[] = {
	R(7,   OBSD(7)  ), /* getentropy                    */
	R(8,   OBSD(8)  ), /* __tfork -> ENOSYS             */
	R(18,  OBSD(18) ), /* getdtablecount                */
	R(67,  OBSD(67) ), /* gettimeofday (32/64 timeval)  */
	R(38,  OBSD(38) ), /* stat  \                        */
	R(40,  OBSD(40) ), /* lstat  } put_guest_stat_obsd   */
	R(53,  OBSD(53) ), /* fstat /                        */
	R(291, OBSD(38) ), /* t32_stat  (<=5.4 32-bit num)  */
	R(292, OBSD(53) ), /* t32_fstat                     */
	R(293, OBSD(40) ), /* t32_lstat                     */
	R(263, OBSD(263)), /* pipe -> fds written to *fdp   */
	R(329, OBSD(329)), /* __set_tcb                     */
	R(330, OBSD(330)), /* __get_tcb                     */
	R(11,  B44(7)   ), /* wait4                         */
	R(71,  93       ), /* select (64-bit timeout under Kobsd64) */
	R(99,  164      ), /* getdents      -> getdirentries*/
	R(312, 164      ), /* getdirentries -> getdirentries*/
	R(253, 305      ), /* issetugid                     */
	R(62,  OBSD(62) ), /* getfsstat (OpenBSD statfs family lives at 62/63/64, */
	R(63,  OBSD(63) ), /* statfs     onto apsim's fstat/ulimit/getpagesize -- */
	R(64,  OBSD(64) ), /* fstatfs    so route to the shaped OpenBSD writers)  */
	R(304, 296      ), /* __getcwd (NetBSD's number)    */
	R(288, B44(53)  ), /* sigaltstack                   */
	/* 4.4-shared calls OpenBSD keeps at 4.4's numbers */
	R(27, 113), R(28, 114), R(29, 125), R(30, 99), R(31, 141), R(32, 150), /* sockets */
	R(25, 24 ), R(43, 47 ),                       /* geteuid / getegid       */
	R(194, 144), R(195, 145),                     /* get/setrlimit           */
	RQ(200, 129), RQ(201, 130),                   /* truncate / ftruncate    */
	R(13, B44(13)), R(34, B44(34)), R(35, B44(35)), R(45, B44(45)), R(56, B44(56)),
	R(46, B44(46)), R(48, B44(48)), R(52, B44(52)), R(111, B44(111)),
	R(148, B44(148)), R(155, B44(155)), R(161, B44(161)), /* quotactl/nfssvc/getfh */
	R(49, NBSYS(49)),                             /* getlogin                */
	{ 0, 0, 0 }
};

/* Research UNIX 8th/9th/10th Edition: Bell's own numbering placed a few features
 * where apsim's 4.2/4.3 canonical spends other calls; the V7/32V base already
 * lands right, and Bell-only calls (gmount/sysphys/nap/...) fall through. */
static const struct sremap V8Remap[] = {
	R(38, 93),  /* select (apsim 38 = stat)        */
	R(65, 136), /* mkdir  (apsim 65 = msync)       */
	R(64, 137), /* rmdir  (apsim 64 = getpagesize) */
	{ 0, 0, 0 }
};

/* NetBSD/vax.  Sockets moved into 27-32; COMPAT_12 stat at 188-190 (96-byte);
 * __getlogin at 49; and the compat_* stubs apsim spends on unrelated BSD/SysV
 * calls answer ENOSYS (NBSYS_COMPAT) rather than run the wrong handler.  (The
 * versioned stat numbers 278-280/387-389/439-441 are handled by dedicated cases,
 * not remapped here.) */
static const struct sremap KnetbsdRemap[] = {
	R(27, 113), R(28, 114), R(29, 125), R(30, 99), R(31, 141), R(32, 150), /* sockets */
	RS(188, 38), RS(189, 62), RS(190, 40),        /* COMPAT_12 stat/fstat/lstat */
	R(49, NBSYS(49)),                             /* __getlogin                 */
	R(7,  NBSYS_COMPAT), R(18, NBSYS_COMPAT), R(46, NBSYS_COMPAT),
	R(48, NBSYS_COMPAT), R(52, NBSYS_COMPAT), R(53, NBSYS_COMPAT),
	R(63, NBSYS_COMPAT),                          /* compat_* stubs -> ENOSYS   */
	{ 0, 0, 0 }
};

/* Calls 4.4 (and NetBSD, which inherited from here) share with Net/2 -- the
 * socket low-cluster, the reinstated euid/egid, __getlogin, and the B44()
 * handlers for numbers whose earlier meaning was unrelated.  Listed in both the
 * K44 and Net/2 tables below (they diverge only on the entries after this). */
#define K44_SHARED \
	R(27,113), R(28,114), R(29,125), R(30,99), R(31,141), R(32,150), /* sockets */ \
	R(25,24), R(43,47), R(49,NBSYS(49)), /* geteuid/getegid/getlogin */ \
	R(13,B44(13)), R(34,B44(34)), R(35,B44(35)), R(45,B44(45)), R(46,B44(46)), \
	R(48,B44(48)), R(52,B44(52)), R(53,B44(53)), R(111,B44(111)), R(148,B44(148)), \
	R(155,B44(155)), R(157,B44(157)), R(158,B44(158)), R(161,B44(161)), \
	R(7,B44(7)), R(56,B44(56)), R(65,B44(65)), \
	R(171,52) /* shmsys (Lite1==SVR2 52); Lite2's 171 handled before the table */

/* 4.4BSD.  The shared core plus the calls that moved UP to carry the 96-byte
 * struct stat (188-190) and the quad length (200/201), and the reinstated
 * rlimit/getdirentries numbers. */
static const struct sremap K44Remap[] = {
	K44_SHARED,
	RS(188,38), RS(189,62), RS(190,40),   /* stat/fstat/lstat -> 96-byte */
	RQ(200,129), RQ(201,130),             /* truncate/ftruncate quad     */
	R(194,144), R(195,145), R(196,164),   /* get/setrlimit, getdirentries*/
	{ 0, 0, 0 }
};

/* 4.3BSD-Net/2: the shared core, but it PREDATES the 188-204 move (stat/lseek/
 * mmap keep their 4.3 numbers+shapes), and instead carries getkerninfo(63),
 * the 6-arg 32-bit-offset mmap at 71, getdirentries(156) and async_daemon(160). */
static const struct sremap Knet2Remap[] = {
	K44_SHARED,
	R(63, B44(63)), R(71, 197), R(156, 164), R(160, B44(160)),
	{ 0, 0, 0 }
};

/* The session login name the guest sees (NetBSD __getlogin/__setlogin).  A real
 * kernel keeps this per session, set by login(1); apsim seeds it from the
 * environment -- APSIM_LOGIN, else LOGNAME/USER, else the host login name -- and
 * lets the guest replace it for the life of the process.  NetBSD's s_login field
 * is MAXLOGNAME (16) bytes, so a name is at most 15 characters plus the NUL.
 */

/* Assemble a signed 64-bit syscall argument from the guest's two longwords
 * (little-endian: low word first).  Built unsigned then bit-pattern-converted --
 * a signed shift into the sign bit would be undefined. */

static int64_t
sq64_arg(uint32_t argbase, int i)
{
	return (int64_t)(((uint64_t)sysarg(argbase, i + 1) << 32) | sysarg(argbase, i));
}

#define GLOGIN_MAX 16
static char Glogin[GLOGIN_MAX];
static int Glogin_set;

static const char *
guest_login(void)
{
	if (!Glogin_set) {
		const char *n = getenv("APSIM_LOGIN");
		size_t k;

		if (!n || !*n)
			n = getenv("LOGNAME");

		if (!n || !*n)
			n = getenv("USER");

		if (!n || !*n)
			n = getlogin();

		if (!n || !*n)
			n = "root";

		k = strlen(n);

		if (k > sizeof Glogin - 1)
			k = sizeof Glogin - 1;

		memcpy(Glogin, n, k);
		Glogin[k] = 0;
		Glogin_set = 1;
	}

	return Glogin;
}

void
do_syscall(uint32_t code, uint32_t argbase)
{
	/* argbase points at ap+NBPW (first arg word), per kernel trap.c */
	int e = 0;
	long rv = 0, rv2 = 0;
	int K44stat = 0; /* this call must marshal 4.4's 96-byte struct stat */
	int K44quad = 0; /* ...and this one takes a quad length, not a long */

	/* The universes that carry the 4.4-era VM/memory + sysctl/quad-lseek suite
	 * (mmap/munmap/mprotect/madvise/__sysctl/lseek).  The pre-4.4 eras (32V/
	 * 3BSD/4.2/4.3/V-editions) never had these, so those calls fault there.
	 * ONE predicate, used by every such handler -- so adding a modern universe
	 * enables the whole suite in a single place, instead of each handler
	 * carrying its own (historically inconsistent) personality guard. */
	int Kvm = K44 || Knet2 || Knetbsd || Kopenbsd;

	uint32_t ocode; /* the number the guest issued, for diagnostics */

	if (code == 0) {
		code = r32(argbase);
		argbase += 4;
	} /* indirect: syscall(number, args...) */

	if ((Knetbsd || K44 || Kopenbsd) && code == 198) { /* __syscall(quad_t number, args...): the
				       * number occupies a full quadword, so the real
				       * arguments start two longwords in */
		code = r32(argbase);
		argbase += 8;
	}

	ocode = code;
	syscall_trace_enter(code);
	SyscallFault = 0;
	InSyscall = 1; /* argument marshalling reads guest memory on the guest's
			* behalf; a bad pointer there is the kernel's problem to
			* report as EFAULT, not a signal */

	if (Kv8) /* Research UNIX (V8/V9/V10) Bell numbering */
		code = sremap_apply(V8Remap, code, &K44stat, &K44quad);

	if (Kopenbsd) /* the OpenBSD ABI as a table, not a switch block */
		code = sremap_apply(OpenbsdRemap, code, &K44stat, &K44quad);

	if (Knetbsd) /* NetBSD/vax ABI */
		code = sremap_apply(KnetbsdRemap, code, &K44stat, &K44quad);

	/* 4.4BSD renumbered the system call table more heavily than any release
	 * since V7.  Three separate things happened, and they need separate
	 * treatment here:
	 *
	 *   The sockets moved DOWN into 27-32, onto numbers the earlier lineage
	 *   spent on alarm/fstat/pause/utime/stty/gtty.  NetBSD inherited this,
	 *   so apsim already keeps its canonical socket handlers at the old
	 *   compat_43 numbers and routes to them; 4.4 routes the same way.
	 *
	 *   Calls whose arguments outgrew their old shape moved UP into 188-204
	 *   -- stat/fstat/lstat for the 96-byte struct, lseek/truncate/ftruncate
	 *   and mmap for the quad off_t.  The old numbers stay behind with the
	 *   old shape, which is why a 4.4 binary and a 4.3 binary can both be
	 *   right about number 38.
	 *
	 *   Numbers 4.3 had retired as "old" came back with new meanings: 23 was
	 *   old setuid and is now POSIX setuid, 25 was old stime and is now
	 *   geteuid.  These are the ones that would silently do the wrong thing
	 *   rather than fail, so they are remapped explicitly.
	 *
	 * Everything not listed keeps its number and meaning from 4.3 and falls
	 * through to the canonical switch unchanged -- 92 of the 137 entries.
	 */

	if (K44) {
		if (K44lite2 && code == 171)
			code = B44(171); /* Lite2 split shmsys out of 171 */

		code = sremap_apply(K44Remap, code, &K44stat, &K44quad);
	}
	else if (Knet2)
		code = sremap_apply(Knet2Remap, code, &K44stat, &K44quad);

	/* The ~315 canonical handlers are grouped by theme into apsim_sys_*.inc
	 * fragments, #included here so they sit inside this one switch and share
	 * do_syscall's frame.  This is a textual split only: the preprocessed
	 * translation unit is identical to the former single 7k-line switch.  A
	 * handler's home file is by theme (core/proc/ipc/socket/fmeta/vm/kqueue/
	 * openbsd/lwp/ultrix/bsdext/at/nbmodern/compat); see each file's head. */
	switch (code) {

#include "apsim_sys_core.inc"
#include "apsim_sys_proc.inc"
#include "apsim_sys_ipc.inc"
#include "apsim_sys_socket.inc"
#include "apsim_sys_fmeta.inc"
#include "apsim_sys_vm.inc"
#include "apsim_sys_kqueue.inc"
#include "apsim_sys_openbsd.inc"
#include "apsim_sys_lwp.inc"
#include "apsim_sys_ultrix.inc"
#include "apsim_sys_bsdext.inc"
#include "apsim_sys_at.inc"
#include "apsim_sys_nbmodern.inc"
#include "apsim_sys_compat.inc"

		default:
			/* An unimplemented/unknown syscall number: return ENOSYS, which is
			 * what a real kernel returns and what programs test for feature
			 * detection (fall back to an older interface).  EINVAL, the old
			 * reply, is indistinguishable from a valid syscall rejecting a bad
			 * argument, so a probe for a newer call misread it as "call exists,
			 * bad args".  (Under the BSD lineage the guest still sees errno 78,
			 * which errno_h2g passes through as ENOSYS.)
			 */
			fprintf(stderr, "apsim: syscall %u unimplemented -> ENOSYS (pc=0x%08x)\n", code, R[PC]);
			e = ENOSYS;
			break;
	}

	InSyscall = 0;
	syscall_finish(code, rv, rv2, e);
}
