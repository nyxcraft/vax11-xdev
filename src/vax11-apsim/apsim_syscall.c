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

	if (Kv8) {
		/* Research UNIX 8th Edition uses Bell's own syscall numbering.  Its
		 * V7/32V base (stat 18, fstat 28, sig 48, ioctl 54, symlink 57,
		 * readlink 58, chroot 61, ...) already lands on apsim's matching
		 * cases, but V8 placed several features at numbers that collide with
		 * apsim's 4.2/4.3 canonical meanings.  Route those to the canonical
		 * handlers.  (select is V8's own 4-arg form -- the case adapts below.)
		 * Bell-only calls apsim cannot emulate (gmount 49, sysphys 52,
		 * syslock 53, nap, settod, vadvise 72, vlimit 77) fall through to
		 * their apsim case or ENOSYS -- normal programs do not use them.
		 */
		switch (code) {
			case 38: code = 93;  break; /* select (apsim 38 = stat)        */
			case 65: code = 136; break; /* mkdir  (apsim 65 = msync)       */
			case 64: code = 137; break; /* rmdir  (apsim 64 = getpagesize) */
		}
	}

	if (Kopenbsd) {
		/* OpenBSD/vax (2.7-5.8) renumbered the low table its own way.  Two
		 * kinds of remap here (see the per-universe-routing discussion): a
		 * call whose ARGUMENT SHAPE matches an apsim canonical handler is
		 * routed by number; a call with an OpenBSD-specific shape goes to an
		 * OBSD() code with its own case below, so a shape mismatch can never
		 * be silently run through the wrong marshalling.  NOTE: the by-number
		 * routes assume the 32-bit-time_t era (2.7-5.4).  OpenBSD widened
		 * time_t to 64 bits at 5.5, which widens every timeval/timespec it
		 * carries (gettimeofday/select/stat) -- those need 5.5+ shape work.
		 */
		switch (code) {
		/* same shape, different number -> canonical handler */
		case 11: code = B44(7);  break; /* wait4        (obsd 11; apsim 11 = old execv) */
		case 29: code = 125;     break; /* recvfrom     (obsd 29; apsim 29 = pause)     */
		case 46: code = B44(46); break; /* sigaction    (obsd 46; apsim 46 = setgid)   */
		case 48: code = B44(48); break; /* sigprocmask  (obsd 48; apsim 48 = ssig)      */
		case 71: code = 93;      break; /* select (obsd 71 == apsim's 93; the 5.5+ 64-bit timeval timeout is read at case 93 under Kobsd64) */
		case 99: code = 164;     break; /* getdents     (obsd 99; apsim getdirentries)  */
		/* gettimeofday and the stat family carry a time-bearing struct whose
		 * SHAPE changed at 5.5 (32- vs 64-bit time_t) -- so they go to a named
		 * shaped handler that picks the layout from Kobsd64, NOT to a plain
		 * canonical id whose marshalling would only be right for one era. */
		case 67:  code = OBSD(67); break; /* gettimeofday (32/64 timeval) */
		case 38:  code = OBSD(38); break; /* stat  (32:96-byte / 64:128-byte) */
		case 40:  code = OBSD(40); break; /* lstat */
		case 53:  code = OBSD(53); break; /* fstat */
		/* OpenBSD <=5.4 (32-bit time) issued stat/fstat/lstat at 291/292/293
		 * (the "t32_*" numbers, OBSOL once 5.5 reused 38/53/40 for 64-bit time);
		 * a real 5.4 binary calls these -> same OpenBSD stat handlers. */
		case 291: code = OBSD(38); break; /* t32_stat  */
		case 292: code = OBSD(53); break; /* t32_fstat */
		case 293: code = OBSD(40); break; /* t32_lstat */
		case 253: code = 305;      break; /* issetugid (305 relaxed below) */
		/* OpenBSD-specific shape -> dedicated OBSD() case below */
		case 7:   code = OBSD(7);   break; /* getentropy     (apsim 7 = wait)   */
		case 8:   code = OBSD(8);   break; /* __tfork        (apsim 8 = creat)  */
		case 18:  code = OBSD(18);  break; /* getdtablecount (apsim 18 = stat)  */
		case 263: code = OBSD(263); break; /* pipe -- fds written to *fdp      */
		case 329: code = OBSD(329); break; /* __set_tcb                        */
		case 330: code = OBSD(330); break; /* __get_tcb                        */
		/* two 4.4-shared calls OpenBSD moved to a DIFFERENT number than the K44
		 * block below expects, so remap them here before that block runs */
		case 312: code = 164;      break; /* getdirentries (K44 uses 196; obsd 5.4 = 312) */
		case 288: code = B44(53);  break; /* sigaltstack   (K44 uses 53;  obsd 5.4 = 288) */
		}
	}

	if (Knetbsd) {
		/* NetBSD reassigned several low syscall numbers that the BSD lineage
		 * uses for unrelated calls; route them to apsim's canonical socket
		 * handlers, which live at the compat_43 numbers that modern NetBSD
		 * binaries never call.  (recvmsg/sendmsg then translate the msghdr
		 * ancillary format per personality -- see cases 113/114.)  Only these
		 * low numbers collide; the higher socket numbers (connect 98, bind 104,
		 * sendto 133, ...) already match NetBSD.
		 */
		switch (code) {
			case 27: code = 113; break; /* recvmsg     (BSD 27 = alarm) */
			case 28: code = 114; break; /* sendmsg     (BSD 28 = fstat) */
			case 29: code = 125; break; /* recvfrom    (BSD 29 = pause) */
			case 30: code = 99;  break; /* accept      (BSD 30 = utime) */
			case 31: code = 141; break; /* getpeername (BSD 31 = stty)  */
			case 32: code = 150; break; /* getsockname (BSD 32 = gtty)  */

			/* The stat family is versioned by NUMBER in NetBSD -- each era's
			 * userland calls a different one, and apsim decodes the struct
			 * shape from the number.  188/189/190 = COMPAT_12 (NetBSD 1.2's
			 * 4.4-shaped 96-byte struct), for which K44stat marshalling is
			 * exact; 439/440/441 = __*stat50 (6.0+ 64-bit) have their own cases
			 * below.  The intermediate COMPAT_30 (278-280, used ~3.0-5.x) has
			 * a distinct frozen layout that still needs a dedicated shaped
			 * marshaller from NetBSD's compat_30 sources -- a documented gap. */
			/* COMPAT_12 (NetBSD 1.2) stat is byte-identical to 4.4's 96-byte
			 * struct, so K44stat marshalling is exact here. */
			case 188: code = 38; K44stat = 1; break; /* COMPAT_12 stat  (NetBSD 1.2)  */
			case 189: code = 62; K44stat = 1; break; /* COMPAT_12 fstat */
			case 190: code = 40; K44stat = 1; break; /* COMPAT_12 lstat */
			/* COMPAT_30 (278-280) has its OWN 100-byte layout (64-bit ino,
			 * mode@4, 32-bit-time timespecs, birthtime) -- handled by dedicated
			 * cases below with put_guest_stat_nb30, NOT the 4.4 marshaller. */

			/* NetBSD's __getlogin sits on the number SVR2 uses for msgsys, so
			 * getlogin(3) was running the SysV message-queue handler and failing
			 * with EINVAL -- logname(1) printed nothing and exited 1. */
			case 49: code = NBSYS(49); break; /* __getlogin (SVR2 49 = msgsys) */

			/* NetBSD compat_* stubs parked on numbers apsim implements with
			 * unrelated BSD/SysV semantics.  Modern NetBSD binaries call the
			 * current numbers instead (sigaction -> 340, sigprocmask -> 293,
			 * wait4 -> 449, ...), so these are latent -- but running the BSD
			 * handler would silently do something entirely different: 46 would
			 * call setgid() with sigaction's arguments.  Answer ENOSYS, which is
			 * both honest and what a caller probing for the old ABI expects.
			 */
			case 7:	 /* compat_50_wait4         (BSD 7  = wait)      */
			case 18: /* compat_20_getfsstat     (BSD 18 = stat)      */
			case 46: /* compat_13_sigaction13   (BSD 46 = setgid)    */
			case 48: /* compat_13_sigprocmask13 (BSD 48 = ssig)      */
			case 52: /* compat_13_sigpending13  (SVR2 52 = shmsys)   */
			case 53: /* compat_13_sigaltstack13 (SVR2 53 = semsys)   */
			case 63: /* compat_43_ogetkerninfo  (SysIII 63 = ulimit) */
				code = NBSYS_COMPAT;
				break;
		}
	}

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

	if (K44 || Knet2 || Kopenbsd) { /* OpenBSD is 4.4-derived and shares most of
			 * 4.4's numbering (fchdir 13, chflags 34/35, sockets 27-32,
			 * geteuid 25, getrlimit 194, truncate 200, sig* 46/48/52/111,
			 * ...).  Kopenbsd's own block above already pre-remapped every
			 * call OpenBSD numbers DIFFERENTLY (7/8/38/53/67/71/99/291..,
			 * plus 312/288), so those are protected; this block supplies the
			 * shared remaps.  Numbers OpenBSD leaves unused (156-160/188-190/
			 * 196) are never issued, so they cannot misfire. */
		switch (code) {
			/* sockets: 4.4 put these where V7 kept alarm/fstat/pause/
			 * utime/stty/gtty.  Same destinations NetBSD uses, because
			 * NetBSD inherited the numbering from here.
			 */
			case 27: code = 113; break; /* recvmsg     */
			case 28: code = 114; break; /* sendmsg     */
			case 29: code = 125; break; /* recvfrom    */
			case 30: code = 99;  break; /* accept      */
			case 31: code = 141; break; /* getpeername */
			case 32: code = 150; break; /* getsockname */

			/* moved up to carry the 96-byte struct stat.  Same operation
			 * as 38/40/62, different marshalling -- hence a flag rather
			 * than three more cases.  Net/2 predates the move and keeps
			 * all of these at their 4.3 numbers with the 4.3 shapes.
			 */
			case 188: if (Knet2) break; code = 38; K44stat = 1; break; /* stat  */
			case 189: if (Knet2) break; code = 62; K44stat = 1; break; /* fstat */
			case 190: if (Knet2) break; code = 40; K44stat = 1; break; /* lstat */

			/* ...and these to carry a quad length where 129/130 took a
			 * long.  Only the argument fetch differs.
			 */
			case 200: if (Knet2) break; code = 129; K44quad = 1; break; /* truncate  */
			case 201: if (Knet2) break; code = 130; K44quad = 1; break; /* ftruncate */

			/* Net/2 only.  getdirentries had not yet moved to 196, and
			 * 156 is the number Ultrix spends on semget; getkerninfo is
			 * 4.3-Reno's sysctl precursor, which 4.4 replaced outright.
			 */
			case 63:  /* getkerninfo (SysIII 63 = ulimit)   */
			case 71:  /* mmap -- 6 args and a 32-bit offset */
			case 156: /* getdirentries (Ultrix 156 = semget) */
			case 160: /* async_daemon [NFS]                 */
				if (!Knet2)
					break;

				/* 197's body reads addr/len/prot/flags/fd and
				 * never the offset, so Net/2's six arguments
				 * line up with it exactly. */
				code = code == 63    ? B44(63)
				       : code == 71  ? 197
				       : code == 156 ? 164
						     : B44(160);
				break;

			/* reinstated on numbers 4.3 had retired as "old".  apsim
			 * keeps one uid and one gid, so the effective ids are the
			 * real ones and these reach getuid/getgid.
			 */
			case 25: code = 24; break; /* geteuid (4.3 25 = old stime) */
			case 43: code = 47; break; /* getegid (4.3 43 = times)     */

			/* moved, unchanged in shape */
			case 194: if (Knet2) break; code = 144; break; /* getrlimit */
			case 195: if (Knet2) break; code = 145; break; /* setrlimit */
			case 196: if (Knet2) break; code = 164; break; /* getdirentries -- 164 already
						      * serves the snapshot with a
						      * basep, the same contract */
			case 49:  code = NBSYS(49); break; /* getlogin: the call
							    * NetBSD kept at this
							    * number is 4.4's */

			/* Numbers whose earlier meaning is unrelated, and where
			 * running the old handler would do something plausible and
			 * wrong rather than fail -- 46 would call setgid() with
			 * sigaction's arguments.  These go to synthetic codes so the
			 * two meanings cannot be confused, and are implemented at
			 * B44(n) below.
			 */
			case 13:  code = B44(13);  break; /* fchdir   (V7 13 = time)  */
			case 34:  code = B44(34);  break; /* chflags  (V7 34 = nice)  */
			case 35:  code = B44(35);  break; /* fchflags (V7 35 = ftime) */
			case 45:  code = B44(45);  break; /* ktrace  (SVR2 45 = lock) */
			case 46:  code = B44(46);  break; /* sigaction  (46 = setgid) */
			case 48:  code = B44(48);  break; /* sigprocmask (48 = ssig)  */
			case 52:  code = B44(52);  break; /* sigpending (52 = shmsys) */
			case 53:  code = B44(53);  break; /* sigaltstack(53 = semsys) */
			case 111: code = B44(111); break; /* sigsuspend (= sigpause)  */
			case 148: code = B44(148); break; /* quotactl (= setquota)    */
			case 155: code = B44(155); break; /* nfssvc   [Ultrix 155]    */
			case 157: code = B44(157); break; /* statfs   [Ultrix 157]    */
			case 158: code = B44(158); break; /* fstatfs  (= uname)       */
			case 161: code = B44(161); break; /* getfh    (= lockf)       */
			case 7:   code = B44(7);   break; /* wait4    (4.1 7 = wait)  */
			case 56:  code = B44(56);  break; /* revoke   (4.1 56 = ?)    */
			case 65:  code = B44(65);  break; /* msync    (4.3 65 = mremap) */

			/* shmsys: Lite1 multiplexes it at 171, which is exactly the
			 * SVR2 call apsim implements at 52.  Lite2 dropped 171 and
			 * split it into shmat/shmctl/shmdt/shmget at 228-231, so
			 * under Lite2 the number means nothing at all.
			 */
			case 171: code = K44lite2 ? B44(171) : 52; break;
		}
	}

	switch (code) {

		case 1: /* exit */
			exit(sysarg(argbase, 0) & 0xff);

		case 4: { /* write(fd,buf,n) */
			uint32_t fd = sysarg(argbase, 0), buf = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *tmp;

			tmp = guest_buf(&n); /* clamp: a short write is legal */

			if (!tmp) {
				e = ENOMEM;
				break;
			}

			guest_read(buf, tmp, n);
			gil_block_enter(); /* a write to a full pipe/socket blocks;
						* drop the GIL so siblings run meanwhile
						*/
			rv = write(fd, tmp, n);

			if (rv < 0)
				e = errno;

			gil_block_leave();
			free(tmp);
			break;
		}

		case 3: { /* read(fd,buf,n) */
			uint32_t fd = sysarg(argbase, 0), buf = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *tmp;
			struct dirsnap *ds = dir_find(fd);

			if (ds) { /* directory: serve struct-direct blocks from the snapshot */
				long avail = ds->len - ds->off;

				/* clamp n (uint32) to the bytes left.  avail<=0 means EOF; the
				 * old `(long)n < 0' test was always false on LP64 (a uint32
				 * always fits a signed long) and would let a negative avail
				 * become a huge unsigned count if the offset invariant broke.
				 */
				if (avail <= 0)
					n = 0;
				else if ((uint64_t)n > (uint64_t)avail)
					n = (uint32_t)avail;

				guest_write(buf, ds->buf + ds->off, n);
				ds->off += n;
				rv = n;
				break;
			}

			if (n > 16 * 1024 * 1024)
				n = 16 * 1024 * 1024;

			tmp = malloc(n ? n : 1);

			if (!tmp) {
				e = ENOMEM;
				break;
			}

			if (LwpDbg && n <= 4) { /* guest backtrace via the VAX frame chain (fp -> saved
						* pc@+16, saved fp@+12): small reads are the interesting
						* ones (event pipes, single-byte drains).  Symbolize the
						* PCs against `nm` of the guest binary -- this is what
						* located gdb's serial_event_clear hang.
						*/
				uint32_t f = R[FP];
				int d;
				LDBG("read enter fd=%u n=%u bt:", fd, n);

				for (d = 0; d < 18 && f > 0x100 && f < 0x80000000u; d++) {
					fprintf(stderr, " %08x", r32(f + 16));
					f = r32(f + 12);
				}

				fprintf(stderr, "\n");
			}
			gil_block_enter(); /* a read on a pipe/socket/tty blocks;
						* drop the GIL so a sibling can fill it
						*/
			rv = read(fd, tmp, n);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (LwpDbg && n <= 4)
				LDBG("read exit  fd=%u -> %ld\n", fd, rv);

			if (Dbg)
				fprintf(stderr, "[read fd=%u n=%u -> %ld]\n", fd, n, rv);

			if (rv >= 0)
				guest_write(buf, tmp, rv);

			free(tmp);
			break;
		}

		case 5: { /* open(path,flags[,mode]) -- v7/4.1 use flags 0/1/2 with a
			* separate creat(2); 4.2+ fold O_CREAT/O_TRUNC/... into
			* open.  open_flags_g2h translates the whole word for the
			* running personality (shared with openat, case 468).
			*/
			/* open BLOCKS: on a FIFO with no peer yet, and on a tty or
			 * other device that waits for carrier.  So it releases the
			 * GIL like every other blocking call -- open_apply_lock
			 * just below has always done so for its flock, which is
			 * the same argument one step later.  Without it, one LWP
			 * opening a FIFO freezes every sibling, and if the peer it
			 * is waiting for is one of those siblings the guest
			 * deadlocks where real hardware would not.
			 *
			 * The path is copied to the stack first.  hostpath returns
			 * one of four rotating static buffers, and the moment the
			 * GIL is dropped a sibling can call hostpath enough times
			 * to reuse ours -- while the host kernel is still reading
			 * it.  A stack copy is per-thread by construction.
			 */
			char pbuf[2048];
			int lockmode, hf = open_flags_g2h(sysarg(argbase, 1), &lockmode);
			char *p = pbuf;

			snprintf(pbuf, sizeof pbuf, "%s", hostpath(sysarg(argbase, 0)));
			gil_block_enter();
			rv = open(p, hf, sysarg(argbase, 2) & 07777);
			gil_block_leave();

			if (rv >= 0 && open_apply_lock((int)rv, lockmode, hf) < 0)
				rv = -1; /* O_SHLOCK/O_EXLOCK denied: fd already closed */

			if (rv < 0)
				e = errno;
			else {
				struct stat st; /* snapshot directories for read() */

				if (fstat(rv, &st) == 0 && S_ISDIR(st.st_mode))
					dir_open((int)rv, p);
			}

			if (TraceSys || Dbg)
				fprintf(stderr, "{open %s = %ld}\n", p, rv);

			break;
		}

		case 6: /* close */
			dir_close((int)sysarg(argbase, 0));
			struct kq *q = kq_find((int)sysarg(argbase, 0));

			if (q)
				q->fd = 0;

			rv = close(sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 8: { /* creat(path,mode) */
			char *p = hostpath(sysarg(argbase, 0));

			/* 07777, not 0777, so setuid/setgid/sticky survive -- matching
			 * open/openat/mkdir, which all pass the full permission word. */
			rv = open(p, O_WRONLY | O_CREAT | O_TRUNC, sysarg(argbase, 1) & 07777);

			if (rv < 0)
				e = errno;

			break;
		}

		case 19: { /* lseek(fd,off,whence) */
			struct dirsnap *ds = dir_find((int)sysarg(argbase, 0));

			if (ds) { /* directory snapshot: seekdir/telldir/rewinddir use byte offsets */
				int32_t o = (int32_t)sysarg(argbase, 1);
				int wh = sysarg(argbase, 2);

				long no = wh == 0 ? o : wh == 1 ? ds->off + o
								: ds->len + o;

				if (no < 0)
					no = 0;

				if (no > ds->len)
					no = ds->len;

				ds->off = no;
				rv = no;
				break;
			}

			rv = lseek(sysarg(argbase, 0), (int32_t)sysarg(argbase, 1), sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;
		}

		case 20: /* getpid */
			rv = getenv("APSIM_DET") ? 4242 : getpid();
			break;

		case 64: /* getpagesize -> NBPG*CLSIZE = 1024 on VAX */
			rv = 1024;
			break;

		case 70: /* sstk(incr) -- "increment stack size", which no BSD ever
			  * actually implemented, but which they disagree about how
			  * to not implement.  4.3, Tahoe and Ultrix leave the kernel
			  * function an EMPTY BODY, so it falls off the end and the
			  * call succeeds; Reno rewrote it to return EOPNOTSUPP and
			  * Net/2 and 4.4 kept that.  Both do nothing, but a caller
			  * that tests the return value can tell them apart.
			  */
			if (Knet2 || K44)
				e = EOPNOTSUPP;
			else
				rv = 0;

			break;

		case 94: /* setdopt(...) -- the other half of the descriptor-options
			  * interface 4.3 reserved and never wrote; empty body, so it
			  * succeeds.  getdopt is 91, which NetBSD reuses for
			  * getrandom -- see that case.
			  */
			rv = 0;
			break;

		case 89: /* getdtablesize */
			rv = 20;
			break;

		case 93:
		case 417: { /* select(nfds, rfds, wfds, efds, timeout) -- guest fd ==
				* host fd.  rogue's nap() uses select(0,0,0,0,&tv) purely to
				* sleep, so the common path is timeout-only; the fd masks
				* are handled generally too (32-bit guest fd_set words).
				* 417 is NetBSD __select50 (timeval = {sec64, usec}); vi's
				* input engine lives on it for escape-sequence timeouts.
				*/
			uint32_t nfds = sysarg(argbase, 0);
			uint32_t rp = sysarg(argbase, 1), wp = sysarg(argbase, 2), ep = sysarg(argbase, 3);
			uint32_t tp = sysarg(argbase, 4);
			fd_set rset, wset, eset, *rpp = 0, *wpp = 0, *epp = 0;
			struct timeval tv, *tvp = 0;
			uint32_t nw;
			int i, b, fd;

			/* V8's original select(nfd, rfds, wfds, milli): only read/write
			 * masks, and the 4th arg is an integer millisecond timeout, not a
			 * struct timeval * -- and there is no exceptfds.  (V8 introduced
			 * select; the 5-arg timeval form is a later 4.2BSD refinement.) */
			if (Kv8) {
				uint32_t ms = ep; /* arg 3 = milliseconds */

				ep = 0;
				tv.tv_sec = ms / 1000;
				tv.tv_usec = (ms % 1000) * 1000;
				tvp = &tv;
			}

			if (code == 417 && !Knetbsd) {
				e = EINVAL;
				break;
			}

			if (nfds > 256)
				nfds = 256;

			FD_ZERO(&rset);
			FD_ZERO(&wset);
			FD_ZERO(&eset);

			if (rp) {
				for (i = 0; i < (int)nfds; i++)

					if (r32(rp + (i / 32) * 4) & (1u << (i % 32)))
						FD_SET(i, &rset);

				rpp = &rset;
			}

			if (wp) {
				for (i = 0; i < (int)nfds; i++)

					if (r32(wp + (i / 32) * 4) & (1u << (i % 32)))
						FD_SET(i, &wset);

				wpp = &wset;
			}

			if (ep) {
				for (i = 0; i < (int)nfds; i++)

					if (r32(ep + (i / 32) * 4) & (1u << (i % 32)))
						FD_SET(i, &eset);

				epp = &eset;
			}

			if (tp && !Kv8) { /* Kv8 set tvp from the ms arg above */
				/* timeval tv_usec sits after a 64-bit tv_sec (offset 8) for
				 * the 64-bit-time selects -- NetBSD __select50 (417) and
				 * OpenBSD 5.5+ (Kobsd64, remapped here from 71) -- else after
				 * a 32-bit tv_sec (offset 4). */
				tv.tv_sec = (int32_t)r32(tp + 0);
				tv.tv_usec = (int32_t)r32(tp + (code == 417 || Kobsd64 ? 8 : 4));
				tvp = &tv;
			}

			gil_block_enter(); /* drop the GIL so siblings run while we block;
						* EINTR is handled by the generic ERESTART filter below
						*/
			rv = select((int)nfds, rpp, wpp, epp, tvp);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv < 0)
				break;

			nw = (nfds + 31) / 32; /* write the ready masks back (cleared on timeout) */

			if (rp)

				for (i = 0; i < (int)nw; i++) {
					uint32_t w = 0;

					for (b = 0; b < 32; b++) {
						fd = i * 32 + b;

						if (fd < (int)nfds && FD_ISSET(fd, &rset))
							w |= (1u << b);
					}

					w32(rp + i * 4, w);
				}

			if (wp)

				for (i = 0; i < (int)nw; i++) {
					uint32_t w = 0;

					for (b = 0; b < 32; b++) {
						fd = i * 32 + b;

						if (fd < (int)nfds && FD_ISSET(fd, &wset))
							w |= (1u << b);
					}

					w32(wp + i * 4, w);
				}

			if (ep)

				for (i = 0; i < (int)nw; i++) {
					uint32_t w = 0;

					for (b = 0; b < 32; b++) {
						fd = i * 32 + b;

						if (fd < (int)nfds && FD_ISSET(fd, &eset))
							w |= (1u << b);
					}

					w32(ep + i * 4, w);
				}

			break;
		}

		case 116: { /* gettimeofday(tvp, tzp) */
			uint32_t tvp = sysarg(argbase, 0), tzp = sysarg(argbase, 1);
			struct timeval htv;
			uint32_t sec, usec;

			char *ep = getenv("APSIM_EPOCH");

			if (ep) {
				sec = (uint32_t)strtoul(ep, 0, 0);
				usec = 0;
			} /* base 0: accept hex/octal/decimal */
			else {
				gettimeofday(&htv, 0);
				sec = (uint32_t)htv.tv_sec;
				usec = (uint32_t)htv.tv_usec;
			}

			if (tvp) { /* w32 writes guest little-endian regardless of host byte order */
				w32(tvp, sec);
				w32(tvp + 4, usec);
			}

			if (tzp) {
				w32(tzp, 0);
				w32(tzp + 4, 0);
			}

			rv = 0;
			break;
		}

		case 24: /* getuid -> r0=real, r1=effective (settable via APSIM_UID) */
			rv = Guid;
			rv2 = Guid;
			break;

		case 47: /* getgid */
			rv = Ggid;
			rv2 = Ggid;
			break;

		case 13: { /* time [V7..4.3] / fchdir [NetBSD] -- a genuine number collision:
				* fts(3) descends via fchdir and treats nonzero as failure, so
				* answering with time() here silently broke every fts consumer.
				*/
			char *ep;

			if (Knetbsd) {
				if (fchdir(sysarg(argbase, 0)) < 0)
					e = errno;

				break;
			}

			ep = getenv("APSIM_EPOCH");
			rv = ep ? (long)strtoul(ep, 0, 0) : (getenv("APSIM_DET") ? 1000000000 : time(0));
			break;
		} /* base 0: accept hex/octal/decimal */

		case 17: { /* sbrk/break(addr) -- set program break */
			uint32_t na = sysarg(argbase, 0);

			Brk = na;
			rv = 0;
			break;
		}

		case 31: /* stty(fd, argp) == ioctl TIOCSETP */
			e = do_tty(sysarg(argbase, 0), B_TIOCSETP, sysarg(argbase, 1));
			break;

		case 32: /* gtty(fd, argp) == ioctl TIOCGETP */
			e = do_tty(sysarg(argbase, 0), B_TIOCGETP, sysarg(argbase, 1));
			break;

		case 54: /* ioctl(fd, request, argp) */
			e = do_tty(sysarg(argbase, 0), sysarg(argbase, 1), sysarg(argbase, 2));
			break;

		case 18: { /* stat(path, buf) */
			struct stat st;
			char *p = hostpath(sysarg(argbase, 0));

			if (stat(p, &st) < 0)
				e = errno;
			else
				put_guest_stat(sysarg(argbase, 1), &st);

			break;
		}

		case 28: { /* fstat(fd, buf) */
			struct stat st;

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat(sysarg(argbase, 1), &st);

			break;
		}

		case 10: /* unlink(path) */
			if (unlink(hostpath_nf(sysarg(argbase, 0))) < 0)
				e = errno;

			break;

		case 12: /* chdir(path) */
			if (chdir(hostpath(sysarg(argbase, 0))) < 0)
				e = errno;

			break;

		case 33: /* access(path, mode) */
			if (access(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 15: /* chmod(path, mode) */
			if (chmod(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 9: /* link(name1, name2) */
			if (link(hostpath(sysarg(argbase, 0)), hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 128: /* rename(from, to) */
			if (rename(hostpath_nf(sysarg(argbase, 0)), hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 41: { /* dup(oldfd) or dup2 when the 0100 bit is set on oldfd */
			uint32_t of = sysarg(argbase, 0);

			if (of & 0100)
				rv = dup2(of & ~0100, sysarg(argbase, 1)); /* dup2(old,new) */
			else
				rv = dup(of);

			if (rv < 0)
				e = errno;

			break;
		}

		case 90: /* dup2(oldd, newd) -- 4.2/4.3 real dup2 (sh pipe fd wiring) */
			rv = dup2(sysarg(argbase, 0), sysarg(argbase, 1));

			if (rv < 0)
				e = errno;

			break;

		case 92: { /* fcntl(fd, cmd, arg) -- cmds 0..4 (F_DUPFD/GETFD/SETFD/
				* GETFL/SETFL) share numbers with the host; FD_CLOEXEC==1
				* both.  Used by sh/cc for close-on-exec + fd duplication.
				*/
			int fd = sysarg(argbase, 0), cmd = sysarg(argbase, 1), arg = sysarg(argbase, 2);

			if (Knetbsd) { /* NetBSD's higher fcntl cmds diverge from the host's --
					* notably F_DUPFD_CLOEXEC=12 (Linux F_SETLEASE!), which
					* ksh uses to stash /dev/tty at a high fd; passing it raw
					* gave a non-tty fd and broke tcsetpgrp/job control.
					*/

				switch (cmd) {
					case 0:
						rv = fcntl(fd, F_DUPFD, arg);
						break; /* F_DUPFD */
					case 1:
						rv = fcntl(fd, F_GETFD);
						break;
					case 2:
						rv = fcntl(fd, F_SETFD, arg);
						break;
					case 3:
						rv = fcntl(fd, F_GETFL);

						if (rv >= 0)
							rv = fl_h2g(rv);

						break;
					case 4:
						rv = fcntl(fd, F_SETFL, fl_g2h(arg));
						break;
					case 5:
						rv = fcntl(fd, F_GETOWN);
						break;
					case 6:
						rv = fcntl(fd, F_SETOWN, arg);
						break;
					case 10: { /* F_CLOSEM: close every fd >= fd */
						int i, mx = (int)sysconf(_SC_OPEN_MAX);

						if (mx < 0 || mx > 4096)
							mx = 4096;

						for (i = fd; i < mx; i++)

							if (!pt_is_internal(i))
								close(i); /* keep our channels */

						rv = 0;
						break;
					}

					case 11: { /* F_MAXFD: highest open fd */
						int i;

						rv = -1;

						for (i = 0; i < 256; i++)

							if (fcntl(i, F_GETFD) >= 0)
								rv = i;

						break;
					}
					case 12:
						rv = fcntl(fd, F_DUPFD_CLOEXEC, arg);
						break; /* F_DUPFD_CLOEXEC */
					default:
						rv = fcntl(fd, cmd, arg);
						break;
				}

				if (rv < 0)
					e = errno;

				break;
			}

			if (cmd == 3) {
				rv = fcntl(fd, F_GETFL);

				if (rv >= 0)
					rv = fl_h2g(rv);
			} /* 4.2 F_GETFL */
			else if (cmd == 4)
				rv = fcntl(fd, F_SETFL, fl_g2h(arg)); /* 4.2 F_SETFL (FNDELAY=04) */
			else
				rv = fcntl(fd, cmd, arg);

			if (rv < 0)
				e = errno;

			break;
		}

		case 60: /* umask(mask) */
			rv = umask(sysarg(argbase, 0) & 0777);
			break;

		case 36: /* sync */
			break;

		case 23: /* setuid */
		case 46: /* setgid */
			rv = 0;
			break; /* accepted (no-op in the sandbox) */

		case 126:      /* setreuid */
		case 127:      /* setregid */
			rv = 0;
			break; /* accepted (no-op in the sandbox) */

		case 121: {    /* writev(fd, iov, iovcnt) -- 4.2 perror() uses this */
			uint32_t fd = sysarg(argbase, 0), iovp = sysarg(argbase, 1), n = sysarg(argbase, 2);
			long total = 0;
			char *buf = iov_gather(iovp, n, &total); /* one GIOMAX-bounded buffer */

			if (!buf) {
				e = ENOMEM;
				break;
			}

			gil_block_enter(); /* one host write, GIL dropped once */
			rv = write((int)fd, buf, (size_t)total);

			if (rv < 0)
				e = errno;

			gil_block_leave();
			free(buf);
			break;
		}

		case 34: /* nice */
			rv = 0;
			break;

		case 27: /* alarm(sec) */
			rv = alarm(sysarg(argbase, 0));
			break;

		case 48: { /* ssig(sig, handler) -> old handler  (4.1 one-shot signal()) */
			int sig = sysarg(argbase, 0);
			uint32_t h = sysarg(argbase, 1);

			if (sig >= 1 && sig < 32) {
				rv = Gsig[sig];
				Gsig[sig] = h;
				Gsig_reliable[sig] = 0;
				Gsig_mask[sig] = 0;
				Gsig_flags[sig] = 0; /* v7/4.1: interrupted syscalls EINTR */
				sync_sigign(sig);
			}
			else
				e = EINVAL;

			break;
		}

		case 37: { /* kill(pid,sig) */
			int pid = (int)sysarg(argbase, 0), gsig = (int)sysarg(argbase, 1);
			int self = getenv("APSIM_DET") ? 4242 : (int)getpid();

			if (pid == self || pid == (int)getpid()) { /* kill self == raise: deliver in-loop */
				if (gsig >= 1 && gsig < 32) {
					GSI[gsig].code = 0; /* SI_USER, from ourselves */
					GSI[gsig].pid = (int32_t)getpid();
					GSI[gsig].uid = (int32_t)Guid;
					GSI[gsig].status = 0;
					GSI[gsig].addr = 0;
					Pending[gsig] = 1;
					SigRaised = 1;
					rv = 0;
				}
				else
					e = EINVAL;
			}
			else { /* other process: translate BSD->host signal */
				int hs = (gsig >= 1 && gsig < 32) ? sig_g2h(gsig) : gsig;

				rv = kill(pid, hs ? hs : gsig);

				if (rv < 0)
					e = errno;
			}

			break;
		}

		case 29: /* pause -- block until a deliverable signal, then EINTR */
			for (;;) {
				struct timespec ts = {0, 50 * 1000 * 1000};

				if (sig_deliverable_here())
					break; /* a signal is pending+unblocked: return, exec loop delivers */

				gil_block_enter();
				nanosleep(&ts, 0); /* bounded (see sig_suspend): a raced signal
						    * can't hang us; forwarded signals wake it now */
				gil_block_leave();
			}

			e = EINTR;
			break;

		case 39: /* getppid [4.4, NetBSD] vs old-4.1 setpgrp -- the number was reused.
			  * 4.4 is where getppid took it; NetBSD inherited that. */
			if (Knetbsd || K44 || Knet2) {
				rv = getppid(); /* guest pids are host pids (real fork) */
				break;
			}

			rv = 0; /* old 4.1 setpgrp: no-op */
			break;

		case 81: /* getpgrp(pid) [BSD] / getpgrp(void) [NetBSD] -> own pgrp.
			* NetBSD takes NO argument, so a garbage pid word must not
			* reach getpgid() -- doing so returned ESRCH and made ksh
			* disable job control ("j_init: getpgrp() failed").
			*/
			rv = getpgid(Knetbsd ? 0 : (pid_t)sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 207: /* getpgid(pid) [NetBSD] */
			rv = getpgid((pid_t)sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 286: /* getsid(pid) [NetBSD] */
			rv = getsid((pid_t)sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 172: /* setsid(void) [Ultrix 3.0+] -- same call at DEC's number */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			/* FALLTHROUGH */
		case 147: /* setsid(void) [NetBSD] -- new session/pgrp */
			rv = setsid();

			if (rv < 0)
				e = errno;

			break;

		case 82: /* setpgrp(pid, pgrp) / NetBSD setpgid(pid, pgrp) */
			rv = setpgid((pid_t)sysarg(argbase, 0), (pid_t)sysarg(argbase, 1));

			if (rv < 0)
				e = errno;

			break;

		case 2:
		case 66:
		case 282: { /* fork / vfork(66) / NetBSD __vfork14(282) --
				* real host fork; r1 flags parent(0)/child(1)
				*/
			int mt = Nlwp > 1;
			pid_t pid = fork();

			if (pid < 0) {
				syscall_ret(0, 0, errno);

				if (TraceSys)
					fprintf(stderr, " -> err\n");

				return;
			}

			if (pid == 0) {
				if (mt)
					lwp_fork_child_reset(); /* survive a multithreaded fork */

				LDBG("fork child (mt=%d) Nlwp=%d\n", mt, Nlwp);
				R[0] = getppid();
				R[1] = 1;
				trace_reopen(); /* child: own trace file */
				sig_pipe_init(); /* child: own signal self-pipe, not the parent's */

				{ /* POSIX: the child starts with NO pending signals -- the
				   * parent's Pending[]/GSI[] and the surviving LWP's
				   * tpending[] do not carry over (the signal MASK does).
				   * Only the calling thread survives the fork, so its
				   * tpending is the only per-LWP set to clear. */
					int gs;

					for (gs = 0; gs < 32; gs++) {
						Pending[gs] = 0;
						Cur->tpending[gs] = 0;
						memset(&GSI[gs], 0, sizeof GSI[gs]);
					}

					SigRaised = 0;
				}

				if (Gptrace) {	/* a forked child is untraced and is nobody's tracer
						* yet: drop inherited channels/table (real ptrace has
						* no TRACEFORK here) so it starts clean
						*/
					int fi;

					for (fi = 0; fi < PtFdN; fi++)
						close(PtFd[fi]);

					PtFdN = 0;
					PtListen = -1;
					PtToTracer = -1;
					Traced = 0;
					TraceStep = 0;
					pt_init_tracer_state();
				}
			}
			else {
				R[0] = pid;
				R[1] = 0;
			} /* parent: child pid */

			CC_C = 0;

			if (TraceSys)
				fprintf(stderr, " -> fork %s\n", pid == 0 ? "child" : "parent");

			return;
		}

		case 7: { /* old (4.1) wait(&status) -- blocking, any child */
			int st;
			pid_t pid;

			if (Gptrace) {
				int rp, rc = pt_wait(-1, &st, 0, &rp);

				if (rc == -1) {
					e = EINTR;
					break;
				}

				if (rc == -2) {
					e = ECHILD;
					break;
				}

				if (rc == 1) {
					R[0] = rp;
					R[1] = wait_status_42(st);
					CC_C = 0;
					return;
				}
			}

			pid = blk_waitpid(-1, &st, 0);

			if (pid < 0) {
				e = errno;
				break;
			}

			R[0] = pid;
			R[1] = wait_status_42(st);
			CC_C = 0;

			if (TraceSys)
				fprintf(stderr, " -> pid %d st %x\n", pid, R[1]);

			return;
		}

		case 84: { /* wait(&status) / wait3(&status, options, &rusage).  The 4.2/4.3
				* kernel distinguishes wait3 by all condition codes set on entry
				* (libc's `bispsw $0xf`): then options are in r0, &rusage in r1.
				*/
			int st, opts = 0;
			uint32_t rup = 0;
			pid_t pid;

			if (CC_N && CC_Z && CC_V && CC_C) {
				opts = (int)R[0] & (WNOHANG | WUNTRACED);
				rup = R[1];
			}

			if (Gptrace) {
				int rp, rc = pt_wait(-1, &st, opts, &rp);

				if (rc == -1) {
					e = EINTR;
					break;
				}

				if (rc == -2) {
					e = ECHILD;
					break;
				}

				if (rc == 1) {
					if (rup) {
						char z[72];

						memset(z, 0, sizeof z);
						guest_write(rup, z, sizeof z);
					}

					R[0] = rp;
					R[1] = (rp == 0) ? 0 : wait_status_42(st);
					CC_C = 0;
					return;
				}
			}

			pid = blk_waitpid(-1, &st, opts);

			if (pid < 0) {
				e = errno;
				break;
			}

			if (rup) {
				char z[72];

				memset(z, 0, sizeof z);
				guest_write(rup, z, sizeof z);
			} /* rusage: zeroed */

			R[0] = pid;
			R[1] = (pid == 0) ? 0 : wait_status_42(st);
			CC_C = 0; /* WNOHANG: pid 0 = none ready */

			if (TraceSys)
				fprintf(stderr, " -> pid %d st %x\n", pid, R[1]);

			return;
		}

		case 42: { /* pipe -> r0=readfd, r1=writefd */
			int fds[2];

			if (pipe(fds) < 0) {
				e = errno;
				break;
			}

			R[0] = fds[0];
			R[1] = fds[1];
			CC_C = 0;

			if (TraceSys)
				fprintf(stderr, " -> pipe %d,%d\n", fds[0], fds[1]);

			return;
		}

		case 11: /* exec(path, argv) -- envp inherited (kept as current) */
			e = do_execve(sysarg(argbase, 0), sysarg(argbase, 1), 0);

			if (e == 0)
				return; /* new image running */

			break;

		case 59: /* execve(path, argv, envp) */
			e = do_execve(sysarg(argbase, 0), sysarg(argbase, 1), sysarg(argbase, 2));

			if (e == 0)
				return;

			break;

		case 43: { /* times(buf) [V7..4.3]  /  getegid [NetBSD] */
			uint32_t buf;
			clock_t c;

			if (Knetbsd) {
				rv = Ggid;
				break;
			}

			buf = sysarg(argbase, 0);
			c = clock();
			w32(buf + 0, (uint32_t)c);
			w32(buf + 4, 0);
			w32(buf + 8, 0);
			w32(buf + 12, 0);
			rv = (long)time(0) * 60;
			break;
		}

		/* ---- 4.2BSD reliable-signal API (sigvec/sigblock/sigsetmask/sigreturn) */

		case 108: { /* sigvec(sig, vec, ovec): struct sigvec{sv_handler,sv_mask,sv_onstack} */
			int sig = sysarg(argbase, 0);
			uint32_t vec = sysarg(argbase, 1), ovec = sysarg(argbase, 2);

			if (sig < 1 || sig >= 32) {
				e = EINVAL;
				break;
			}

			if (ovec) {
				w32(ovec + 0, Gsig[sig]);
				w32(ovec + 4, Gsig_mask[sig]);
				w32(ovec + 8, Gsig_onstack[sig] ? 1 : 0);
			}

			if (vec) {
				uint32_t svf = r32(vec + 8);

				Gsig[sig] = r32(vec + 0);
				Gsig_mask[sig] = r32(vec + 4);
				Gsig_reliable[sig] = 1;
				Gsig_onstack[sig] = (svf & 0x0001);	  /* SV_ONSTACK */
				Gsig_flags[sig] = (svf & 0x0002) ? 0 : 2; /* SV_INTERRUPT off
									* = 4.2 default: restart
									*/
				sync_sigign(sig);
			}

			rv = 0;
			break;
		}

		case 109: { /* sigblock(mask) -> old mask */
			uint32_t old = Gsigmask;

			Gsigmask |= sysarg(argbase, 0);
			rv = old;
			sync_tty_sigs();
			break;
		}

		case 110: { /* sigsetmask(mask) -> old mask */
			uint32_t old = Gsigmask;

			Gsigmask = sysarg(argbase, 0);
			rv = old;
			SigRaised = 1; /* unblocking may make a pending signal deliverable */
			sync_tty_sigs();
			break;
		}

		case 103:
		case 139: { /* sigreturn(scp): 103 in 4.3, 139 in 4.2 (libc trampoline) */
			uint32_t scp = sysarg(argbase, 0);

			if (SigDepth <= 0) {
				e = EINVAL;
				break;
			}

			do_sigreturn(scp); /* context fully replaced -- no syscall_ret */

			if (TraceSys)
				fprintf(stderr, " -> sigreturn\n");

			return;
		}

		case 111: /* sigpause(mask): unblock per mask and wait for a signal.  The
			* pre-suspend mask is restored by the woken handler's return
			* (susp_restore), not here -- see sig_suspend().
			*/
			sig_suspend(sysarg(argbase, 0));
			SigRaised = 1;
			e = EINTR;
			break;

		case 112: { /* sigstack(ss, oss): struct sigstack{ char *ss_sp; int ss_onstack } */
			uint32_t ss = sysarg(argbase, 0), oss = sysarg(argbase, 1);

			if (oss) {
				w32(oss + 0, AltSp);
				w32(oss + 4, Gonstack ? 1 : 0);
			}

			if (ss) {
				/* 4.2BSD sigstack names the usable stack POINTER
				 * directly rather than a base and a size, so there
				 * is no size to record; a later __sigaltstack14
				 * query reports what this set, with size 0. */
				AltSp = AltBase = r32(ss + 0);
				AltSize = 0;
			}

			rv = 0;
			break;
		}

		/* ---- 4.2BSD stat family (new 64-byte struct stat) ---- */

		case 38: { /* stat(path, buf) */
			struct stat st;
			char *p = hostpath(sysarg(argbase, 0));

			if (stat(p, &st) < 0)
				e = errno;
			else if (K44stat)
				put_guest_stat44(sysarg(argbase, 1), &st);
			else
				put_guest_stat42(sysarg(argbase, 1), &st);

			break;
		}

		case 40: { /* lstat(path, buf) */
			struct stat st;
			char *p = hostpath_nf(sysarg(argbase, 0));

			if (lstat(p, &st) < 0)
				e = errno;
			else if (K44stat)
				put_guest_stat44(sysarg(argbase, 1), &st);
			else
				put_guest_stat42(sysarg(argbase, 1), &st);

			break;
		}

		case 62: { /* fstat(fd,buf) [BSD]  /  fcntl(fd,cmd,arg) [System III] */
			struct stat st;

			if (Ksys3) {
				rv = fcntl(sysarg(argbase, 0), sysarg(argbase, 1), sysarg(argbase, 2));

				if (rv < 0)
					e = errno;

				break;
			}

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else if (K44stat)
				put_guest_stat44(sysarg(argbase, 1), &st);
			else
				put_guest_stat42(sysarg(argbase, 1), &st);

			break;
		}

		case 63: { /* ulimit(cmd, newlimit) -- System III user limits (BSD leaves 63 unused) */
			int cmd = (int)sysarg(argbase, 0);

			if (cmd == 1 || cmd == 2)
				rv = 0x7fffffff; /* max file size, 512-blocks */
			else if (cmd == 3)
				rv = 0x40000000; /* max break value */
			else if (cmd == 4)
				rv = 64; /* max open files */
			else
				e = EINVAL;

			break;
		}

		/* ---- System V IPC (VAX11_UNIVERSE=svr2): all reserved/nosys in BSD ---- */

		case 160: /* Ultrix plock(op) -- same call, its own number */
		case 45:  /* lock/plock(flag) -- lock process in memory (needs privilege) */
			if (code == 45 ? !Ksvr2 : !Kultrix) {
				e = code == 45 ? EINVAL : ENOSYS;
				break;
			}

			e = EPERM;
			break; /* faithful: unprivileged guest can't lock */

		case 159:      /* Ultrix shmsys(which, ...) -- same shape, own number */
		case 52: {     /* shmsys(id, ...) : calls[] = {shmat, shmctl, shmdt, shmget}
				*
				* The one DEC did NOT break out: Ultrix keeps the shared
				* memory calls multiplexed exactly as System V R2 does and
				* merely moves the entry point to 159, so unlike msgsys
				* and semsys above there is no argument shift -- only a
				* second number reaching the same body.
				*/
			int id;

			/* Under K44 the only way to reach 52 is the remap from
			 * 4.4-Lite1's shmsys(171); Lite1 multiplexes it exactly
			 * as SVR2 does, so the same body serves both. */
			if (code == 52 ? (!Ksvr2 && !K44 && !Knet2) : !Kultrix) {
				e = code == 52 ? EINVAL : ENOSYS;
				break;
			}

			id = (int)sysarg(argbase, 0);

			if (id == 3) { /* shmget(key, size, shmflg) */
				rv = shmget((key_t)sysarg(argbase, 1), (size_t)sysarg(argbase, 2), (int)sysarg(argbase, 3));

				if (rv < 0)
					e = errno;

				break;
			}

			if (id == 0) { /* shmat(shmid, addr, shmflg) -> attach address */
				int sid = (int)sysarg(argbase, 1);
				uint32_t addr = sysarg(argbase, 2);
				int fl = (int)sysarg(argbase, 3);
				struct shmid_ds hs;
				void *hp;
				uint32_t npg, k, gva;
				int slot;

				if (shmctl(sid, IPC_STAT, &hs) < 0) {
					e = errno;
					break;
				}

				npg = ((uint32_t)hs.shm_segsz + PGMASK) >> PGBITS;

				if (!npg)
					npg = 1;

				for (slot = 0; slot < SHMATT_MAX && Shmatt[slot].host; slot++)
					;

				if (slot == SHMATT_MAX) {
					e = EMFILE;
					break;
				}

				if (addr) {
					if (fl & 020000)
						addr &= ~PGMASK; /* SHM_RND */
					else if (addr & PGMASK) {
						e = EINVAL;
						break;
					}

					gva = addr;
				}
				else {
					gva = Shm_next;
					Shm_next += (npg << PGBITS) + PGSZ;
				}

				for (k = 0; k < npg; k++) /* refuse overlap with a live attachment */

					if (shm_att_of(gva + (k << PGBITS)) >= 0)
						break;

				if (k < npg) {
					e = EINVAL;
					break;
				}

				/* Always attach the HOST side read-write: apsim has no per-page
				* protection, and a host-RO page would turn a guest store into a
				* host SIGSEGV.  SHM_RDONLY thus reads correctly but does not
				* trap guest writes -- same class of fiction as mprotect.
				*/
				hp = shmat(sid, 0, 0);

				if (hp == (void *)-1) {
					e = errno;
					break;
				}

				for (k = 0; k < npg; k++)
					set_page(gva + (k << PGBITS), (unsigned char *)hp + (k << PGBITS));

				Shmatt[slot].gva = gva;
				Shmatt[slot].npg = npg;
				Shmatt[slot].host = (unsigned char *)hp;
				Shmatt[slot].id = sid;
				rv = gva;
				break;
			}

			if (id == 2) { /* shmdt(addr) */
				uint32_t addr = sysarg(argbase, 1);
				int a = shm_att_of(addr);
				uint32_t k;

				if (a < 0 || Shmatt[a].gva != addr) {
					e = EINVAL;
					break;
				}

				for (k = 0; k < Shmatt[a].npg; k++)
					set_page(Shmatt[a].gva + (k << PGBITS), 0);

				shmdt(Shmatt[a].host);
				Shmatt[a].host = 0;
				rv = 0;
				break;
			}

			if (id == 1) { /* shmctl(shmid, cmd, buf) */
				int sid = (int)sysarg(argbase, 1), cmd = (int)sysarg(argbase, 2);
				uint32_t bp = sysarg(argbase, 3);
				struct shmid_ds hs;

				if (cmd == 2) { /* IPC_STAT */
					if (shmctl(sid, IPC_STAT, &hs) < 0) {
						e = errno;
						break;
					}

					if (bp)
						shmid_h2g(bp, &hs);

					rv = 0;
					break;
				}

				if (cmd == 1) { /* IPC_SET */
					if (shmctl(sid, IPC_STAT, &hs) < 0) {
						e = errno;
						break;
					} /* seed */

					if (bp)
						ipcperm_g2h(bp + 0, &hs.shm_perm);

					if (shmctl(sid, IPC_SET, &hs) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 0) { /* IPC_RMID */
					if (shmctl(sid, IPC_RMID, 0) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 3 || cmd == 4) {
					rv = 0;
					break;
				} /* SHM_LOCK/UNLOCK */

				e = EINVAL;
				break;
			}

			e = EINVAL;
			break;
		}

		case 151:      /* Ultrix msgctl(msqid, cmd, buf)                  */
		case 152:      /* Ultrix msgget(key, msgflg)                      */
		case 153:      /* Ultrix msgrcv(msqid, msgp, msgsz, msgtyp, flag) */
		case 154:      /* Ultrix msgsnd(msqid, msgp, msgsz, msgflg)       */
		case 49: {     /* msgsys(id, ...) : calls[] = {msgget, msgctl, msgrcv, msgsnd}
				*
				* Two doors into one room.  System V R2 multiplexes the
				* message calls through msgsys with a leading selector;
				* Ultrix, from 1.2 on, gives each its own number and no
				* selector.  Same arguments otherwise, one slot earlier,
				* so `as' shifts them and the selector is supplied here
				* rather than read from the frame.
				*/
			int id, as = 0;

			if (code == 49) {
				if (!Ksvr2) {
					e = EINVAL;
					break;
				}

				id = (int)sysarg(argbase, 0);
			}
			else {
				if (!Kultrix) {
					e = ENOSYS;
					break;
				}

				id = code == 152 ? 0 : code == 151 ? 1 : code == 153 ? 2 : 3;
				as = -1;
			}

			if (id == 0) { /* msgget(key, msgflg) */
				rv = msgget((key_t)sysarg(argbase, as + 1), (int)sysarg(argbase, as + 2));

				if (rv < 0)
					e = errno;

				break;
			}

			if (id == 3) { /* msgsnd(msqid, msgp, msgsz, msgflg) */
				int qid = (int)sysarg(argbase, as + 1);
				uint32_t mp = sysarg(argbase, as + 2);
				long sz = (int32_t)sysarg(argbase, as + 3);
				int fl = (int)sysarg(argbase, as + 4);
				char *hb;

				if (sz < 0) {
					e = EINVAL;
					break;
				}

				hb = gbuf(sizeof(long) + (size_t)sz);

				if (!hb) {
					e = EINVAL; /* guest msg size too large */
					break;
				}

				*(long *)hb = (int32_t)r32(mp); /* mtype (guest 4-byte long) */

				if (sz)
					guest_read(mp + 4, hb + sizeof(long), sz);

				gil_block_enter();

				if (msgsnd(qid, hb, sz, fl) < 0)
					e = errno;
				else
					rv = 0;

				gil_block_leave();
				free(hb);
				break;
			}

			if (id == 2) { /* msgrcv(msqid, msgp, msgsz, msgtyp, msgflg) */
				int qid = (int)sysarg(argbase, as + 1);
				uint32_t mp = sysarg(argbase, as + 2);
				long sz = (int32_t)sysarg(argbase, as + 3), typ = (int32_t)sysarg(argbase, as + 4);
				int fl = (int)sysarg(argbase, as + 5);
				char *hb;
				long n;

				if (sz < 0) {
					e = EINVAL;
					break;
				}

				hb = gbuf(sizeof(long) + (size_t)sz);

				if (!hb) {
					e = EINVAL; /* guest msg size too large */
					break;
				}

				gil_block_enter();
				n = msgrcv(qid, hb, sz, typ, fl);

				if (n < 0)
					e = errno;

				gil_block_leave();

				if (n < 0) {
					free(hb);
					break;
				}

				w32(mp, (uint32_t) * (long *)hb); /* mtype back into guest */

				if (n)
					guest_write(mp + 4, hb + sizeof(long), n);

				rv = n;
				free(hb);
				break;
			}

			if (id == 1) { /* msgctl(msqid, cmd, buf) */
				int qid = (int)sysarg(argbase, as + 1), cmd = (int)sysarg(argbase, as + 2);
				uint32_t bp = sysarg(argbase, as + 3);
				struct msqid_ds m;

				if (cmd == 2) { /* IPC_STAT */
					if (msgctl(qid, IPC_STAT, &m) < 0) {
						e = errno;
						break;
					}

					if (bp)
						msqid_h2g(bp, &m);

					rv = 0;
					break;
				}

				if (cmd == 1) { /* IPC_SET */
					if (msgctl(qid, IPC_STAT, &m) < 0) {
						e = errno;
						break;
					} /* seed */

					if (bp)
						msqid_g2h(bp, &m);

					if (msgctl(qid, IPC_SET, &m) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 0) { /* IPC_RMID */
					if (msgctl(qid, IPC_RMID, 0) < 0)
						e = errno;
					else
						rv = 0;

					break;
				}

				e = EINVAL;
				break;
			}

			e = EINVAL;
			break;
		}

		case 155:      /* Ultrix semctl(semid, semnum, cmd, arg) */
		case 156:      /* Ultrix semget(key, nsems, semflg)      */
		case 157:      /* Ultrix semop(semid, sops, nsops)       */
		case 53: {     /* semsys(id, ...) : calls[] = {semctl, semget, semop}
				* Multiplexed for SVR2, one number each for Ultrix -- see
				* the msgsys case above for what `as' is doing.
				*/
			int id, as = 0;

			if (code == 53) {
				if (!Ksvr2) {
					e = EINVAL;
					break;
				}

				id = (int)sysarg(argbase, 0);
			}
			else {
				if (!Kultrix) {
					e = ENOSYS;
					break;
				}

				id = code == 155 ? 0 : code == 156 ? 1 : 2;
				as = -1;
			}


			if (id == 1) { /* semget(key, nsems, semflg) */
				rv = semget((key_t)sysarg(argbase, as + 1), (int)sysarg(argbase, as + 2), (int)sysarg(argbase, as + 3));

				if (rv < 0)
					e = errno;

				break;
			}

			if (id == 2) { /* semop(semid, sops, nsops) */
				int sid = (int)sysarg(argbase, as + 1);
				uint32_t sp = sysarg(argbase, as + 2);

				unsigned n = sysarg(argbase, as + 3), i;
				struct sembuf *hb;

				if (n == 0) {
					rv = 0;
					break;
				}

				hb = gbuf_n(n, sizeof *hb); /* guest sembuf = 6 bytes each */

				if (!hb) {
					e = EINVAL; /* guest op count too large */
					break;
				}

				for (i = 0; i < n; i++) {
					hb[i].sem_num = r16(sp + i * 6 + 0);
					hb[i].sem_op = (int16_t)r16(sp + i * 6 + 2);
					hb[i].sem_flg = (int16_t)r16(sp + i * 6 + 4);
				}

				gil_block_enter(); /* semop can block on the semaphore */
				if (semop(sid, hb, n) < 0)
					e = errno;
				else
					rv = 0;

				gil_block_leave();
				free(hb);
				break;
			}

			if (id == 0) { /* semctl(semid, semnum, cmd, arg) */
				int sid = (int)sysarg(argbase, as + 1), num = (int)sysarg(argbase, as + 2);
				int cmd = (int)sysarg(argbase, as + 3);
				uint32_t arg = sysarg(argbase, as + 4);
				int hc = semcmd_g2h(cmd);
				union semun_h su;
				struct semid_ds sd;

				su.val = 0;

				if (hc < 0) {
					e = EINVAL;
					break;
				}

				if (cmd == 2) { /* IPC_STAT */
					su.buf = &sd;

					if (semctl(sid, 0, IPC_STAT, su) < 0) {
						e = errno;
						break;
					}

					if (arg)
						semid_h2g(arg, &sd);

					rv = 0;
					break;
				}

				if (cmd == 1) { /* IPC_SET */
					su.buf = &sd;

					if (semctl(sid, 0, IPC_STAT, su) < 0) {
						e = errno;
						break;
					}

					if (arg) {
						ipcperm_g2h(arg + 0, &sd.sem_perm);
					}

					if (semctl(sid, 0, IPC_SET, su) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 0) { /* IPC_RMID */
					if (semctl(sid, 0, IPC_RMID, su) < 0)
						e = errno;
					else
						rv = 0;

					break;
				}

				if (cmd == 8) { /* SETVAL: arg = int value */
					su.val = (int)arg;

					if (semctl(sid, num, SETVAL, su) < 0)
						e = errno;
					else
						rv = 0;

					break;
				}

				if (cmd == 6 || cmd == 9) { /* GETALL / SETALL: arg -> ushort[nsems] */
					unsigned short *arr;
					int ns, k;

					su.buf = &sd;

					if (semctl(sid, 0, IPC_STAT, su) < 0) {
						e = errno;
						break;
					}

					ns = (int)sd.sem_nsems;
					arr = gbuf_n(ns ? ns : 1, sizeof(short));

					if (!arr) {
						e = ENOMEM;
						break;
					}

					if (cmd == 9) {
						for (k = 0; k < ns; k++)
							arr[k] = r16(arg + k * 2);
					}

					su.array = arr;

					if (semctl(sid, 0, hc, su) < 0) {
						e = errno;
						free(arr);
						break;
					}

					if (cmd == 6) {
						for (k = 0; k < ns; k++)
							w16(arg + k * 2, arr[k]);
					}

					free(arr);
					rv = 0;
					break;
				}

				int r = semctl(sid, num, hc, su); /* GETVAL/GETPID/GETNCNT/GETZCNT */

				if (r < 0)
					e = errno;
				else
					rv = r;

				break;
			}

			e = EINVAL;
			break;
		}

		/* ---- BSD sockets (opt-in via APSIM_NET; AF_UNIX + AF_INET) ---- */

		case 97: { /* socket(domain, type, protocol) */
			int hdom, htype;

			if (!Gnet) {
				e = EAFNOSUPPORT;
				break;
			}

			if (sock_g2h(sysarg(argbase, 0), sysarg(argbase, 1), &hdom, &htype, &e) < 0)
				break;

			rv = socket(hdom, htype, sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;
		}

		case 135: { /* socketpair(domain, type, protocol, sv[2]) */
			int sv[2], hdom, htype;

			if (!Gnet) {
				e = EAFNOSUPPORT;
				break;
			}

			if (sock_g2h(sysarg(argbase, 0), sysarg(argbase, 1), &hdom, &htype, &e) < 0)
				break;

			if (socketpair(hdom, htype, sysarg(argbase, 2), sv) < 0) {
				e = errno;
				break;
			}

			uint32_t p = sysarg(argbase, 3);

			w32(p, sv[0]);
			w32(p + 4, sv[1]);
			rv = 0;
			break;
		}

		case 104: { /* bind(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			int hl = sockaddr_g2h(sysarg(argbase, 1), &ss);

			if (hl < 0) {
				e = EAFNOSUPPORT;
				break;
			}

			if (bind(sysarg(argbase, 0), (struct sockaddr *)&ss, hl) < 0)
				e = errno;

			break;
		}

		case 98: { /* connect(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			int hl = sockaddr_g2h(sysarg(argbase, 1), &ss);

			if (hl < 0) {
				e = EAFNOSUPPORT;
				break;
			}

			gil_block_enter();

			if (connect(sysarg(argbase, 0), (struct sockaddr *)&ss, hl) < 0)
				e = errno;

			gil_block_leave();
			break;
		}

		case 106: /* listen(fd, backlog) */
			if (listen(sysarg(argbase, 0), sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 99: { /* accept(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;

			gil_block_enter();
			rv = accept(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv < 0) {
				break;
			}

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 101: { /* send(fd, buf, len, flags) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3);
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			guest_read(b, t, n);
			gil_block_enter(); /* a full socket/pipe blocks -> drop the GIL */
			rv = send(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();
			free(t);
			break;
		}

		case 102: { /* recv(fd, buf, len, flags) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3);
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			gil_block_enter();
			rv = recv(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0)
				guest_write(b, t, rv);

			free(t);
			break;
		}

		case 133: { /* sendto(fd, buf, len, flags, to, tolen) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3), to = sysarg(argbase, 4);
			struct sockaddr_storage ss;
			int hl = to ? sockaddr_g2h(to, &ss) : 0;
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			guest_read(b, t, n);
			gil_block_enter(); /* a full socket blocks -> drop the GIL */
			rv = sendto(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl, (to && hl >= 0) ? (struct sockaddr *)&ss : 0, hl > 0 ? hl : 0);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			free(t);
			break;
		}

		case 125: { /* recvfrom(fd, buf, len, flags, from, fromlen) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3), from = sysarg(argbase, 4), flp = sysarg(argbase, 5);
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			gil_block_enter();
			rv = recvfrom(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl, (struct sockaddr *)&ss, &sl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0) {
				guest_write(b, t, rv);

				if (from)
					sockaddr_h2g((struct sockaddr *)&ss, from, flp);
			}

			free(t);
			break;
		}

		case 134: /* shutdown(fd, how) */
			if (shutdown(sysarg(argbase, 0), sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 150: { /* getsockname(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;

			if (getsockname(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl) < 0) {
				e = errno;
				break;
			}

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 141: { /* getpeername(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;

			if (getpeername(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl) < 0) {
				e = errno;
				break;
			}

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 105: { /* setsockopt(fd, level, optname, optval, optlen) */
			int hl, ho;
			uint32_t fd = sysarg(argbase, 0), val = sysarg(argbase, 3), len = sysarg(argbase, 4);
			char buf[64];

			if (sockopt_g2h((int)sysarg(argbase, 1), (int)sysarg(argbase, 2), &hl, &ho) < 0) {
				rv = 0;
				break;
			}

			if (len > sizeof buf)
				len = sizeof buf;

			guest_read(val, buf, len);

			if (setsockopt(fd, hl, ho, buf, len) < 0)
				e = errno;

			break;
		}

		case 118: { /* getsockopt(fd, level, optname, optval, optlenp) */
			int hl, ho;
			uint32_t fd = sysarg(argbase, 0), val = sysarg(argbase, 3), lp = sysarg(argbase, 4);
			socklen_t sl;
			char buf[64];

			if (sockopt_g2h((int)sysarg(argbase, 1), (int)sysarg(argbase, 2), &hl, &ho) < 0) {
				if (val && lp) {
					uint32_t l = r32(lp);
					char z[4] = {0, 0, 0, 0};

					guest_write(val, z, l > 4 ? 4 : l);
				}

				rv = 0;
				break;
			}

			sl = lp ? r32(lp) : 0;

			if (sl > sizeof buf)
				sl = sizeof buf;

			if (getsockopt(fd, hl, ho, buf, &sl) < 0) {
				e = errno;
				break;
			}

			if (val)
				guest_write(val, buf, sl);

			if (lp)
				w32(lp, sl);

			break;
		}

		case 114: { /* sendmsg(fd, msghdr, flags) -- iov gathered; msg_name + msg_accrights (SCM_RIGHTS) */
			uint32_t fd = sysarg(argbase, 0), mp = sysarg(argbase, 1), fl = sysarg(argbase, 2);
			uint32_t np = r32(mp + 0), iovp = r32(mp + 8), iovc = r32(mp + 12), arp = r32(mp + 16), arl = r32(mp + 20);
			struct msghdr mh;
			struct iovec iv;
			struct sockaddr_storage ss;
			char *gb;
			long total;
			int hl;

			/* _Alignas: a bare char[] is not guaranteed to satisfy struct cmsghdr /
			 * int alignment (UB / a fault on strict-alignment hosts). */
			_Alignas(struct cmsghdr) char cbuf[CMSG_SPACE(16 * sizeof(int))];
			memset(&mh, 0, sizeof mh);
			gb = iov_gather(iovp, iovc, &total);
			iv.iov_base = gb;
			iv.iov_len = total;
			mh.msg_iov = &iv;
			mh.msg_iovlen = 1;

			if (np) {
				hl = sockaddr_g2h(np, &ss);

				if (hl >= 0) {
					mh.msg_name = &ss;
					mh.msg_namelen = hl;
				}
			}

			if (arp && arl > 0) {
				int gfds[16], nfds = 0, k;

				if (Knetbsd) {
					/* NetBSD msg_control: walk the guest cmsg buffer for a
					 * SOL_SOCKET/SCM_RIGHTS record (cmsghdr = {len,level,type},
					 * 4-byte aligned) and lift its fds. */
					uint32_t off = 0;

					while (off + 12 <= arl && nfds < 16) {
						uint32_t clen = r32(arp + off + 0);
						int lvl = (int)r32(arp + off + 4);
						int typ = (int)r32(arp + off + 8);

						if (clen < 12)
							break;

						if (lvl == 0xffff && typ == 1) { /* SOL_SOCKET, SCM_RIGHTS */
							uint32_t d = 12;

							while (d + 4 <= clen && nfds < 16) {
								gfds[nfds++] = (int)r32(arp + off + d);
								d += 4;
							}
						}

						off += (clen + 3u) & ~3u; /* CMSG_ALIGN */
					}
				}
				else { /* 4.3 msg_accrights: a raw array of fds */
					int n = (int)(arl / 4);

					if (n > 16)
						n = 16;

					for (k = 0; k < n; k++)
						gfds[nfds++] = (int)r32(arp + k * 4);
				}

				if (nfds > 0) {
					struct cmsghdr *c = (struct cmsghdr *)cbuf;
					int *fds;

					mh.msg_control = cbuf;
					mh.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
					c->cmsg_level = SOL_SOCKET;
					c->cmsg_type = SCM_RIGHTS;
					c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
					fds = (int *)CMSG_DATA(c);

					for (k = 0; k < nfds; k++)
						fds[k] = gfds[k];
				}
			} /* guest fd == host fd */

			gil_block_enter(); /* a full socket blocks -> drop the GIL */
			rv = sendmsg(fd, &mh, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			free(gb);
			break;
		}

		case 113: { /* recvmsg(fd, msghdr, flags) */
			uint32_t fd = sysarg(argbase, 0), mp = sysarg(argbase, 1), fl = sysarg(argbase, 2);
			uint32_t np = r32(mp + 0), iovp = r32(mp + 8), iovc = r32(mp + 12), arp = r32(mp + 16), arl = r32(mp + 20);
			struct msghdr mh;
			struct iovec iv;
			struct sockaddr_storage ss;
			char *rb;
			size_t total = 0;
			uint32_t i;

			/* _Alignas: a bare char[] is not guaranteed to satisfy struct cmsghdr /
			 * int alignment (UB / a fault on strict-alignment hosts). */
			_Alignas(struct cmsghdr) char cbuf[CMSG_SPACE(16 * sizeof(int))];
			memset(&mh, 0, sizeof mh);

			if (iovc > 1024)
				iovc = 1024;

			for (i = 0; i < iovc; i++) {
				int32_t l = (int32_t)r32(iovp + i * 8 + 4); /* checked, capped sum */

				if (l <= 0)
					continue;

				if ((size_t)l > GIOMAX - total) {
					total = GIOMAX;
					break;
				}

				total += (size_t)l;
			}

			rb = malloc(total ? total : 1);

			if (!rb) {
				e = ENOMEM;
				break;
			}

			iv.iov_base = rb;
			iv.iov_len = total;
			mh.msg_iov = &iv;
			mh.msg_iovlen = 1;

			if (np) {
				mh.msg_name = &ss;
				mh.msg_namelen = sizeof ss;
			}

			if (arp && arl > 0) {
				mh.msg_control = cbuf;
				mh.msg_controllen = sizeof cbuf;
			}

			gil_block_enter();
			rv = recvmsg(fd, &mh, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv < 0) {
				free(rb);
				break;
			}

			iov_scatter(iovp, iovc, rb, rv);
			free(rb);

			if (np)
				sockaddr_h2g((struct sockaddr *)&ss, np, mp + 4); /* addr + msg_namelen */

			if (arp) {
				int hfds[16], got = 0, k;
				struct cmsghdr *c;

				for (c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))

					if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
						int n = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)), j;
						int *fds = (int *)CMSG_DATA(c);

						for (j = 0; j < n; j++)
							if (got < 16)
								hfds[got++] = fds[j];
							else
								close(fds[j]); /* can't track it: close so it doesn't leak */
					}

				if (Knetbsd) {
					/* Write a NetBSD SCM_RIGHTS cmsg into msg_control (arp),
					 * bounded by the guest's msg_controllen (arl); set
					 * msg_controllen and msg_flags (MSG_CTRUNC if an fd didn't
					 * fit).  cmsghdr = {len,level,type}, fds follow at +12. */
					int fit = arl >= 12 ? (int)((arl - 12) / 4) : 0;

					if (fit > got)
						fit = got;

					for (k = fit; k < got; k++)
						close(hfds[k]); /* didn't fit: close so the host fd doesn't leak */

					if (fit > 0) {
						w32(arp + 0, 12u + (uint32_t)fit * 4); /* cmsg_len   */
						w32(arp + 4, 0xffff);		       /* SOL_SOCKET */
						w32(arp + 8, 1);		       /* SCM_RIGHTS */

						for (k = 0; k < fit; k++)
							w32(arp + 12 + k * 4, (uint32_t)hfds[k]);

						w32(mp + 20, 12u + (uint32_t)fit * 4); /* msg_controllen */
					}
					else
						w32(mp + 20, 0);

					w32(mp + 24, msgfl_h2g(mh.msg_flags) | (fit < got ? 0x20u : 0)); /* msg_flags */
				}
				else { /* 4.3 msg_accrights: a raw fd array at msg_accrights */
					int wr = 0;

					for (k = 0; k < got; k++)
						if ((uint32_t)(wr * 4) < arl) {
							w32(arp + wr * 4, (uint32_t)hfds[k]);
							wr++;
						}
						else
							close(hfds[k]);

					w32(mp + 20, wr * 4);
				}
			}

			break;
		}

		/* ---- 4.2BSD filesystem / process syscalls (host passthrough) ---- */

		case 14: /* mknod(path, mode, dev) */
			if (mknod(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1), sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 16: /* chown(name, uid, gid) */
			if (chown(hostpath(sysarg(argbase, 0)), (uid_t)sysarg(argbase, 1), (gid_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 30: { /* utime(file, time_t timep[2]) -- {actime, modtime}, or 0 = now */
			uint32_t tp = sysarg(argbase, 1);
			char *p = hostpath(sysarg(argbase, 0));

			if (tp) {
				struct timeval tv[2];

				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = 0;
				tv[1].tv_sec = (int32_t)r32(tp + 4);
				tv[1].tv_usec = 0;

				if (utimes(p, tv) < 0)
					e = errno;
			}
			else if (utimes(p, 0) < 0)
				e = errno;

			break;
		}

		case 35: { /* ftime(struct timeb *) -- {time, millitm, timezone, dstflag} */
			uint32_t tp = sysarg(argbase, 0), sec, ms = 0;
			char *ep = getenv("APSIM_EPOCH");

			if (ep)
				sec = (uint32_t)strtoul(ep, 0, 0);
			else if (getenv("APSIM_DET"))
				sec = 1000000000;
			else {
				struct timeval htv;

				gettimeofday(&htv, 0);
				sec = (uint32_t)htv.tv_sec;
				ms = (uint32_t)(htv.tv_usec / 1000);
			}

			if (tp) {
				w32(tp + 0, sec);
				w16(tp + 4, ms);
				w16(tp + 6, 0);
				w16(tp + 8, 0);
			}

			rv = 0;
			break;
		}

		case 44: /* profil(buff, bufsiz, offset, scale) -- accepted (no PC sampling) */
			rv = 0;
			break;

		case 57:	     /* symlink(target,linkpath) [BSD]  /  utssys(cbuf,mv,type) [System III] */
			if (Ksys3) { /* type 0 = uname (36-byte utsname), type 2 = ustat */
				uint32_t cb = sysarg(argbase, 0);
				int type = sysarg(argbase, 2);

				if (type == 0) {
					char u[36], hn[65];

					memset(u, 0, sizeof u);
					memcpy(u, "sys3", 4);

					if (gethostname(hn, sizeof hn) == 0) {
						hn[8] = 0;
						memcpy(u + 9, hn, strlen(hn));
					}
					else
						memcpy(u + 9, "apsim", 5);

					memcpy(u + 18, "3.0", 3);
					memcpy(u + 27, "1", 1);
					guest_write(cb, u, sizeof u);
					rv = 0;
				}
				else
					e = EINVAL;

				break;
			}

			if (symlink(gstr(sysarg(argbase, 0)), hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 58: { /* readlink(path, buf, bufsiz) -> byte count */
			char tmp[1024];
			uint32_t bs = sysarg(argbase, 2);
			int n = readlink(hostpath_nf(sysarg(argbase, 0)), tmp, sizeof tmp);

			if (n < 0) {
				e = errno;
				break;
			}

			if ((uint32_t)n > bs)
				n = bs;

			guest_write(sysarg(argbase, 1), tmp, n);
			rv = n;
			break;
		}

		/* 4.4 arrives here from 200/201 with a quad length: the low
		 * longword first, then the high one, little-endian like the
		 * machine.  Everything before it passed a single long.
		 */
		case 129: /* truncate(path, length) */
			if (truncate(hostpath(sysarg(argbase, 0)),
				     K44quad ? (off_t)((uint64_t)sysarg(argbase, 1)
						       | ((uint64_t)sysarg(argbase, 2) << 32))
					     : (off_t)(int32_t)sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 130: /* ftruncate(fd, length) */
			if (ftruncate(sysarg(argbase, 0),
				      K44quad ? (off_t)((uint64_t)sysarg(argbase, 1)
							| ((uint64_t)sysarg(argbase, 2) << 32))
					      : (off_t)(int32_t)sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 136: /* mkdir(path, mode) */
			if (mkdir(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 137: /* rmdir(path) */
			if (rmdir(hostpath(sysarg(argbase, 0))) < 0)
				e = errno;

			break;

		case 120: { /* readv(fd, iov, iovcnt) -- one host read, then scatter */
			uint32_t fd = sysarg(argbase, 0), iovp = sysarg(argbase, 1), n = sysarg(argbase, 2), i;
			size_t total = 0;
			char *buf;

			if (n > 1024)
				n = 1024;

			for (i = 0; i < n; i++) { /* GIOMAX-bounded total capacity */
				int32_t len = (int32_t)r32(iovp + i * 8 + 4);

				if (len <= 0)
					continue;

				if ((size_t)len > GIOMAX - total) {
					total = GIOMAX;
					break;
				}

				total += (size_t)len;
			}

			buf = malloc(total ? total : 1);

			if (!buf) {
				e = ENOMEM;
				break;
			}

			gil_block_enter(); /* one host read, GIL dropped once */
			rv = read((int)fd, buf, total);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0)
				iov_scatter(iovp, n, buf, rv);

			free(buf);
			break;
		}

		case 117: { /* getrusage(who, rusage) -- zero-filled 72-byte 4.2 struct */
			uint32_t rp = sysarg(argbase, 1);
			char z[72];

			memset(z, 0, sizeof z);

			if (rp)
				guest_write(rp, z, sizeof z);

			rv = 0;
			break;
		}

		case 83: { /* setitimer(which, newval, oldval) -- ITIMER_REAL via host */
			int which = sysarg(argbase, 0);
			uint32_t np = sysarg(argbase, 1), op = sysarg(argbase, 2);
			struct itimerval nv, ov;

			if (which != ITIMER_REAL) {
				rv = 0;
				break;
			} /* VIRTUAL/PROF: accept as no-op */

			memset(&nv, 0, sizeof nv);

			if (np) {
				nv.it_interval.tv_sec = (int32_t)r32(np + 0);
				nv.it_interval.tv_usec = (int32_t)r32(np + 4);
				nv.it_value.tv_sec = (int32_t)r32(np + 8);
				nv.it_value.tv_usec = (int32_t)r32(np + 12);
			}

			if (setitimer(ITIMER_REAL, &nv, &ov) < 0) {
				e = errno;
				break;
			}

			if (op) {
				w32(op + 0, ov.it_interval.tv_sec);
				w32(op + 4, ov.it_interval.tv_usec);
				w32(op + 8, ov.it_value.tv_sec);
				w32(op + 12, ov.it_value.tv_usec);
			}

			rv = 0;
			break;
		}

		case 86: { /* getitimer(which, val) */
			int which = sysarg(argbase, 0);
			uint32_t vp = sysarg(argbase, 1);
			struct itimerval ov;

			if (which != ITIMER_REAL) {
				if (vp) {
					int k;

					for (k = 0; k < 16; k += 4)
						w32(vp + k, 0);
				}

				rv = 0;
				break;
			}

			if (getitimer(ITIMER_REAL, &ov) < 0) {
				e = errno;
				break;
			}

			if (vp) {
				w32(vp + 0, ov.it_interval.tv_sec);
				w32(vp + 4, ov.it_interval.tv_usec);
				w32(vp + 8, ov.it_value.tv_sec);
				w32(vp + 12, ov.it_value.tv_usec);
			}

			rv = 0;
			break;
		}

		/* ---- more 4.2/4.3 user-mode syscalls ---- */

		case 95: /* fsync(fd) */
			gil_block_enter(); /* can block on disk/network fs */
			if (fsync((int)sysarg(argbase, 0)) < 0)
				e = errno;

			gil_block_leave();
			break;

		case 123: /* fchown(fd, uid, gid) */
			if (fchown(sysarg(argbase, 0), (uid_t)sysarg(argbase, 1), (gid_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 124: /* fchmod(fd, mode) */
			if (fchmod(sysarg(argbase, 0), sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 131: /* flock(fd, op) -- BSD LOCK_SH/EX/NB/UN match Linux */
			gil_block_enter();

			if (flock(sysarg(argbase, 0), sysarg(argbase, 1)) < 0)
				e = errno;

			gil_block_leave();
			break;

		case 138: { /* utimes(file, struct timeval[2]) -- microsecond file times */
			uint32_t tp = sysarg(argbase, 1);
			char *p = hostpath(sysarg(argbase, 0));

			if (tp) {
				struct timeval tv[2];

				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = (int32_t)r32(tp + 4);
				tv[1].tv_sec = (int32_t)r32(tp + 8);
				tv[1].tv_usec = (int32_t)r32(tp + 12);

				if (utimes(p, tv) < 0)
					e = errno;
			}
			else if (utimes(p, 0) < 0)
				e = errno;

			break;
		}

		case 146: { /* killpg(pgrp, sig) */
			int pg = (int)sysarg(argbase, 0), gsig = (int)sysarg(argbase, 1);
			int hs = (gsig >= 1 && gsig < 32) ? sig_g2h(gsig) : gsig;

			if (killpg(pg, hs ? hs : gsig) < 0)
				e = errno;

			break;
		}

		case 96: /* setpriority(which, who, prio) */
			if (setpriority(sysarg(argbase, 0), sysarg(argbase, 1), (int)(int32_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 100: /* getpriority(which, who) */
			errno = 0;
			rv = getpriority(sysarg(argbase, 0), sysarg(argbase, 1));

			if (rv == -1 && errno)
				e = errno;

			break;

		case 79: { /* getgroups(gidsetsize, gidset) -- one group (the guest gid) */
			uint32_t sz = sysarg(argbase, 0), gp = sysarg(argbase, 1);

			if (sz > 0 && gp)
				w32(gp, Ggid);

			rv = 1;
			break;
		}

		case 80: /* setgroups -- accepted (no-op in the sandbox) */
			rv = 0;
			break;

		case 144: { /* getrlimit(resource, rlp) -> unlimited */
			uint32_t rlp = sysarg(argbase, 1);

			if (rlp) {
				w32(rlp + 0, 0x7fffffff);
				w32(rlp + 4, 0x7fffffff);
			}

			rv = 0;
			break;
		}

		case 145: /* setrlimit -- accepted */
			rv = 0;
			break;

		case 87: { /* gethostname(name, namelen) */
			uint32_t np = sysarg(argbase, 0), nl = sysarg(argbase, 1);
			char h[256];
			uint32_t l;

			if (gethostname(h, sizeof h) < 0) {
				e = errno;
				break;
			}

			h[sizeof h - 1] = 0;
			l = strlen(h) + 1;

			if (l > nl)
				l = nl;

			if (np)
				guest_write(np, h, l);

			rv = 0;
			break;
		}

		case 88: /* sethostname -- accepted (no-op) */
			rv = 0;
			break;

		case 142: /* gethostid -> 0 */
			rv = 0;
			break;

		case 143: /* sethostid -- accepted */
			rv = 0;
			break;

		/* ---- NetBSD/vax (ELF) personality: numbers that diverge from BSD ---- */

		case 197: { /* mmap(addr,len,prot,flags,fd,pad,off_t pos) -- NetBSD 6-arg+pad */
			uint32_t addr = sysarg(argbase, 0), len = sysarg(argbase, 1);
			int flags = (int)sysarg(argbase, 3), fd = (int)sysarg(argbase, 4);

			uint32_t alog = Knetbsd ? ((uint32_t)flags >> 24) & 0xff : 0; /* NetBSD MAP_ALIGNED(n): align to 1<<n.
									* jemalloc requires chunk-aligned chunks and computes
									* every pointer->metadata lookup by masking with the
									* chunk alignment -- ignoring this corrupts the heap.
									*/

			if (!Kvm) { /* addr,len,prot,flags,fd + padded quad offset; the
				     * pre-4.4 eras have no mmap.  MAP_ANON 0x1000, MAP_FIXED
				     * 0x10 across 4.4/Net2/NetBSD/OpenBSD. */
				e = EINVAL;
				break;
			}

			len = (len + PGMASK) & ~PGMASK;

			if (alog) {
				uint32_t align;

				if (alog < PGBITS)
					alog = PGBITS;

				if (alog > 28) {
					e = ENOMEM;
					break;
				} /* >256MB alignment: refuse */

				align = 1u << alog;
				NB_mmap_next = (NB_mmap_next + align - 1) & ~(align - 1);

				if (Dbg)
					fprintf(stderr, "{mmap MAP_ALIGNED(%u) -> 0x%08x}\n", alog, NB_mmap_next);
			}

			/* Address selection and content population are independent:
			* MAP_FIXED picks the caller's address but the file (or the
			* zero-fill for MAP_ANON) must still land there -- ld.elf_so
			* maps every library's data segment MAP_FIXED inside the range
			* it reserved, and the old "honor the address, load nothing"
			* handed rtld an image whose data segment read as zeros.
			*/

			if (flags & 0x10)
				rv = addr; /* MAP_FIXED */
			else {
				rv = NB_mmap_next;
				NB_mmap_next += len;
			}

			clear_pages(rv, len); /* discard any stale private pages in the range:
					       * a fresh mapping is a no-op (never touched), a
					       * MAP_FIXED remap or an rtld bss overlay on a file
					       * map's tail drops whatever was there.  The range
					       * now reads as zero until the guest writes it. */

			if (flags & 0x1000) {
				/* MAP_ANON: nothing more -- the cleared range already reads as
				 * zero and stores allocate on demand, so an anonymous mapping
				 * costs no host memory until the guest actually touches it. */
			}
			else if (fd >= 0) { /* file-backed: copy the content in, one bounded
						* chunk at a time.  The temp buffer is capped at
						* GIOMAX rather than malloc'd at the full mapping
						* size, so a huge len can't demand a multi-gigabyte
						* host alloc (which would also NULL-deref pread on
						* failure).  The tail past the file content stays
						* cleared, i.e. reads as zero.
						*/
				off_t pos;
				unsigned char *tmp;
				long got;
				uint32_t o, n;
				size_t chunk = len > GIOMAX ? GIOMAX : (len ? len : 1);

				pos = (off_t)sysarg(argbase, 6) | ((off_t)sysarg(argbase, 7) << 32);
				tmp = gbuf(chunk);

				if (!tmp) {
					e = ENOMEM;
					break;
				}

				for (o = 0; o < len; o += (uint32_t)got) {
					n = len - o > chunk ? (uint32_t)chunk : len - o;
					gil_block_enter(); /* file read can block; guest_write below needs the GIL */
					got = pread(fd, tmp, n, pos + o);

					if (got < 0)
						e = errno;

					gil_block_leave();

					if (got < 0)
						break;

					if (got == 0) /* EOF: the rest stays cleared (zero) */
						break;

					guest_write(rv + o, (char *)tmp, got);
				}

				free(tmp);

				if (e)
					break;
			}
			else
				e = EINVAL;

			break;
		}

		case 72: /* vadvise(param) -- 4.2BSD's paging hint, which 4.3 already
			  * called "old" and every later header still marks as such.
			  * Accepted and ignored, and that is not a stub: the call is
			  * ADVICE about reference patterns, free for a kernel to
			  * disregard, and apsim has no page replacement to advise.
			  * The one caller in the corpus is fp(1), the FP interpreter,
			  * on Ultrix 1.0 -- the sole miss across its 217 binaries.
			  *
			  * Not gated on Kultrix: 72 is generic 4.2BSD, not a DEC
			  * addition.  Gated away from the AT&T personalities, whose
			  * numbering has no relationship to this one -- the same
			  * reason 73/74/75 below are gated.
			  */
			if (Ksys3 || Ksvr2) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 73: { /* munmap(addr, len) -- release the private pages in the range */
			uint32_t addr = sysarg(argbase, 0), len = sysarg(argbase, 1);

			if (!Kvm) {
				e = EINVAL;
				break;
			}

			clear_pages(addr, (len + PGMASK) & ~PGMASK);
			rv = 0;
			break;
		}

		case 74: /* mprotect -- accept (no per-page protection emulated) */
			if (!Kvm) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 75: /* madvise -- accept */
			if (!Kvm) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 273: /* minherit -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 202: { /* __sysctl(name,namelen,old,oldlenp,new,newlen) */
			uint32_t namep = sysarg(argbase, 0), nlen = sysarg(argbase, 1);
			uint32_t oldp = sysarg(argbase, 2), oldlenp = sysarg(argbase, 3);
			uint32_t top, sub, want, i;
			static uint32_t sctl_seed = 0x2545f491u;

			/* 4.4BSD (K44) also uses __sysctl for getpagesize()/gethostname()
			 * etc. via direct MIBs (CTL_HW.HW_PAGESIZE, ...) -- the same nodes
			 * this handler answers.  Without this, 4.4's phkmalloc spins on a
			 * failed getpagesize().  (K44 issues plain MIBs, never NetBSD's
			 * CTL_QUERY sysctlnode walk, so that path stays NetBSD-only.) */
			if (!Kvm) {
				e = EINVAL;
				break;
			}

			top = nlen >= 1 ? r32(namep) : 0;
			sub = nlen >= 2 ? r32(namep + 4) : 0;
			want = oldlenp ? r32(oldlenp) : 0;

			/* CTL_QUERY (-2) as the LAST path element enumerates that node's
			 * children -- how sysctlbyname() resolves a name to a MIB. */
			if (nlen >= 1 && nlen <= 2 && (int32_t)r32(namep + (nlen - 1) * 4) == -2) {
				int par = nlen == 1 ? 0 : (int)top; /* {-2} = root, {N,-2} = node N */
				uint32_t need = 0, off = 0;
				size_t j, qq;

				for (j = 0; j < sizeof Sysctl_tab / sizeof Sysctl_tab[0]; j++)
					if (Sysctl_tab[j].parent == par)
						need += SC_NODESZ;

				if (oldp && want >= need)
					for (j = 0; j < sizeof Sysctl_tab / sizeof Sysctl_tab[0]; j++)
						if (Sysctl_tab[j].parent == par) {
							int kids = 0;

							if (Sysctl_tab[j].type == SC_NODE)
								for (qq = 0; qq < sizeof Sysctl_tab / sizeof Sysctl_tab[0]; qq++)
									if (Sysctl_tab[qq].parent == Sysctl_tab[j].num)
										kids++;

							sysctl_put_node(oldp + off, &Sysctl_tab[j], kids);
							off += SC_NODESZ;
						}

				if (oldlenp)
					w32(oldlenp, need);

				if (oldp && want < need) {
					e = ENOMEM; /* the caller sizes its buffer from *oldlenp */
					break;
				}

				rv = 0;
				break;
			}

			if (top == 1 && sub == 81) { /* CTL_KERN.KERN_ARND -> random bytes (stack guard) */
				for (i = 0; oldp && i < want; i++) {
					sctl_seed = sctl_seed * 1103515245u + 12345u;
					wb(oldp + i, (sctl_seed >> 16) & 0xff);
				}

				if (oldlenp)
					w32(oldlenp, want);

				rv = 0;
				break;
			}

			/* CTL_HW.HW_PHYSMEM/USERMEM (5/6, int) and their 64-bit forms
			 * (13/14, quad).  apsim has no memory of its own to report, so it
			 * states a plausible fixed size for a large VAX; the value is
			 * cosmetic (ps computes %MEM from it).  It matters that SOMETHING
			 * is reported: unknown sysctl nodes below succeed with an empty
			 * result, so ps read total memory as 0 and divided by it -- which
			 * silently produced nonsense until the floating divide-by-zero
			 * became the fault the architecture requires. */
			if (top == 6 && (sub == 5 || sub == 6)) {
				if (oldp && want >= 4)
					w32(oldp, 64u * 1024 * 1024);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && (sub == 13 || sub == 14)) { /* ..._PHYSMEM64/USERMEM64 */
				if (oldp && want >= 8) {
					w32(oldp, 64u * 1024 * 1024);
					w32(oldp + 4, 0);
				}

				if (oldlenp)
					w32(oldlenp, 8);

				rv = 0;
				break;
			}

			if (top == 6 && sub == 4) { /* CTL_HW.HW_BYTEORDER -- VAX is little-endian */
				if (oldp && want >= 4)
					w32(oldp, 1234);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && sub == 11) { /* CTL_HW.HW_ALIGNBYTES (VAX: longword) */
				if (oldp && want >= 4)
					w32(oldp, 3);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			/* Nodes apsim has genuinely NO data for.  An empty result is what
			 * a machine with no disks and no tty accounting reports, and it
			 * is what vmstat renders as "no drives attached" -- so answer
			 * them explicitly rather than letting them fall through to the
			 * unknown-node path, which cannot tell "nothing to report" from
			 * "not implemented".
			 *   6.9  HW_IOSTATS   -- no disks
			 *   1.59 KERN_TKSTAT  -- no tty character counters
			 *   2.1  VM_METER     -- legacy vmmeter
			 */
			if ((top == 6 && sub == 9) || (top == 1 && sub == 59) ||
			    (top == 2 && sub == 1)) {
				if (oldlenp)
					w32(oldlenp, 0);

				rv = 0;
				break;
			}

			/* CTL_KERN.KERN_CLOCKRATE (12) -- struct clockinfo {hz, tick,
			 * tickadj, stathz, profhz}.  Programs DIVIDE by hz (and by tick)
			 * to turn ticks into time, so an unimplemented node handed them a
			 * zero divisor: the same shape as the KERN_FSCALE bug in ps.  100
			 * Hz is what NetBSD/vax runs at. */
			if (top == 1 && sub == 12) {
				if (oldp && want >= 20) {
					w32(oldp + 0, 100);   /* hz      */
					w32(oldp + 4, 10000); /* tick = 1e6/hz */
					w32(oldp + 8, 40);    /* tickadj */
					w32(oldp + 12, 100);  /* stathz  */
					w32(oldp + 16, 100);  /* profhz  */
				}

				if (oldlenp)
					w32(oldlenp, 20);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 18) { /* KERN_NGROUPS */
				if (oldp && want >= 4)
					w32(oldp, 16);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 22) { /* KERN_DOMAINNAME (unset) */
				if (oldp && want >= 1)
					wb(oldp, 0);

				if (oldlenp)
					w32(oldlenp, 1);

				rv = 0;
				break;
			}

			/* CTL_KERN.KERN_CP_TIME (51) -- five uint64 tick counters
			 * (user, nice, sys, intr, idle).  Consumers sample twice and
			 * divide by the DELTA, so a constant (or zero) reply is a
			 * divide-by-zero waiting to happen; derive it from the monotonic
			 * clock and this process's own CPU time so it always advances. */
			if (top == 1 && sub == 51) {
				struct timespec mts;
				struct rusage ru;
				uint64_t total, user = 0, sys2 = 0, idle;

				clock_gettime(CLOCK_MONOTONIC, &mts);
				total = (uint64_t)mts.tv_sec * 100 + (uint64_t)mts.tv_nsec / 10000000;

				if (getrusage(RUSAGE_SELF, &ru) == 0) {
					user = (uint64_t)ru.ru_utime.tv_sec * 100 + (uint64_t)ru.ru_utime.tv_usec / 10000;
					sys2 = (uint64_t)ru.ru_stime.tv_sec * 100 + (uint64_t)ru.ru_stime.tv_usec / 10000;
				}

				idle = total > user + sys2 ? total - (user + sys2) : 0;

				if (oldp && want >= 40) {
					int k;
					uint64_t cp[5];

					cp[0] = user;
					cp[1] = 0;
					cp[2] = sys2;
					cp[3] = 0;
					cp[4] = idle;

					for (k = 0; k < 5; k++) {
						w32(oldp + k * 8, (uint32_t)cp[k]);
						w32(oldp + k * 8 + 4, (uint32_t)(cp[k] >> 32));
					}
				}

				if (oldlenp)
					w32(oldlenp, 40);

				rv = 0;
				break;
			}

			/* CTL_VM.VM_LOADAVG (2.2) -- struct loadavg {fixpt_t ldavg[3];
			 * long fscale}.  The struct carries its OWN divisor, so an empty
			 * reply gives fscale 0 and every consumer (w, uptime, top) divides
			 * by it.  Report the host's real load in NetBSD's FSCALE units. */
			if (top == 2 && sub == 2) {
				double lav[3] = {0, 0, 0};
				int k;

				(void)getloadavg(lav, 3);

				if (oldp && want >= 16) {
					for (k = 0; k < 3; k++)
						w32(oldp + k * 4, (uint32_t)(lav[k] * 2048.0));

					w32(oldp + 12, 2048); /* fscale */
				}

				if (oldlenp)
					w32(oldlenp, 16);

				rv = 0;
				break;
			}

			/* CTL_VM.VM_UVMEXP2 (2.5) -- struct uvmexp_sysctl, 89 int64
			 * fields.  ps and top take page counts from here; npages of zero
			 * is another silent divisor. */
			if (top == 2 && sub == 5) {
				uint32_t need = 89 * 8, k;
				uint64_t npages = (64u * 1024 * 1024) / PGSZ;

				if (oldp && want >= need) {
					for (k = 0; k < need; k += 4)
						w32(oldp + k, 0);

					w32(oldp + 0, PGSZ);	   /* pagesize  */
					w32(oldp + 8, PGSZ - 1);   /* pagemask  */
					w32(oldp + 16, PGBITS);	   /* pageshift */
					w32(oldp + 24, (uint32_t)npages);     /* npages */
					w32(oldp + 32, (uint32_t)(npages / 2)); /* free */
				}

				if (oldlenp)
					w32(oldlenp, need);

				rv = 0;
				break;
			}

			if (top == 2 && (sub == 9 || sub == 10)) { /* VM_MAXSLP / VM_USPACE */
				if (oldp && want >= 4)
					w32(oldp, sub == 9 ? 20 : 8192);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			/* CTL_KERN.KERN_FSCALE (49) and KERN_CCPU (50): the fixed-point
			 * scale and load-decay constants.  ps divides p_pctcpu by fscale
			 * to get a percentage -- with the node unimplemented it read zero
			 * and divided by it, which produced silent nonsense until the
			 * floating divide-by-zero became the fault the VAX requires.
			 * NetBSD's values: FSCALE = 1<<FSHIFT = 2048, and ccpu is
			 * exp(-1/20) in that scale = 0.95122942 * 2048 = 1948. */
			if (top == 1 && (sub == 49 || sub == 50)) {
				if (oldp && want >= 4)
					w32(oldp, sub == 49 ? 2048 : 1948);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && sub == 7) { /* CTL_HW.HW_PAGESIZE */
				if (oldp && want >= 4)
					w32(oldp, PGSZ);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && (sub == 3 || sub == 16)) { /* CTL_HW.HW_NCPU / HW_NCPUONLINE:
									* exactly one CPU everywhere, so libc's
									* hardware_concurrency() is 1 and thread pools
									* (gdb's DWARF workers) don't fan out
									*/

				if (oldp && want >= 4)
					w32(oldp, 1);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 47) { /* KERN_PROC2: {op, arg, elemsz, count} */
				uint32_t op = nlen >= 3 ? r32(namep + 8) : 0;
				uint32_t arg = nlen >= 4 ? r32(namep + 12) : 0;
				uint32_t esz = nlen >= 5 ? r32(namep + 16) : KP2_SZ;
				uint32_t cnt = nlen >= 6 ? r32(namep + 20) : ~0u;

				static struct hostproc hp[128];
				int n, k, m = 0;

				if (esz == 0 || esz > 4096) {
					e = EINVAL;
					break;
				}

				n = hostproc_scan(hp, 128);

				for (k = 0; k < n; k++) {
					struct hostproc *h = &hp[k];
					int keep = 1;

					switch (op) {
						case 1:
							keep = ((uint32_t)h->pid == arg);
							break; /* PID */
						case 2:
							keep = ((uint32_t)h->pgrp == arg);
							break; /* PGRP */
						case 3:
							keep = ((uint32_t)h->sess == arg);
							break; /* SESSION */
						case 4:
							keep = (arg == 0xffffffffu) ? (h->tty == 0) /* TTY; NODEV */
											: ((uint32_t)h->tty == arg);
							break;
						case 5:
						case 6:
							keep = (arg == (uint32_t)Guid);
							break; /* UID/RUID */
						default:
							break; /* ALL */
					}

					if (!keep)
						continue;

					if (oldp && (uint32_t)(m + 1) * esz <= want && (!cnt || (uint32_t)m < cnt))
						kp2_fill(oldp + (uint32_t)m * esz, h, esz);

					m++;
				}

				if (oldp && cnt && (uint32_t)m > cnt)
					m = cnt;

				/* the count limit caps the copy-out only; the
				* SIZING call (kvm_getproc2 passes count 0 with
				* a null buffer) must still report everything
				*/

				if (oldlenp)
					w32(oldlenp, (uint32_t)m * esz + (oldp ? 0 : esz));

				/* sizing call: pad by one entry, as the kernel
				* does, so ps's buffer absorbs new arrivals
				*/

				rv = 0;
				break;
			}

			if (top == 1 && sub == 64) { /* KERN_LWP: {pid, elemsz, count} -- one LWP
							* per process in apsim; ps cross-checks these
							* against KERN_PROC2 and rejects a process
							* whose LWP list is missing or inconsistent
							*/
				int32_t qpid = nlen >= 3 ? (int32_t)r32(namep + 8) : -1;
				uint32_t esz = nlen >= 4 ? r32(namep + 12) : 128;
				static struct hostproc hp[128];
				int n, k, m = 0;
				static char zl[128];

				if (esz == 0 || esz > 4096) {
					e = EINVAL;
					break;
				}

				n = hostproc_scan(hp, 128);

				for (k = 0; k < n; k++) {
					struct hostproc *h = &hp[k];
					unsigned char st;
					uint32_t cl, o;

					if (qpid > 0 && h->pid != qpid)
						continue;

					if (oldp && (uint32_t)(m + 1) * esz <= want) {
						uint32_t gl = oldp + (uint32_t)m * esz;

						for (o = 0; o < esz; o += sizeof zl)
							guest_write(gl + o, zl, esz - o < sizeof zl ? esz - o : sizeof zl);

						switch (h->st) {
							case 'R':
								st = 7;
								break;
							case 'T':
							case 't':
								st = 4;
								break;
							case 'Z':
								st = 5;
								break;
							default:
								st = 3;
								break;
						}

						if (32 + 4 <= esz)
							w32(gl + 32, 1); /* l_lid */

						if (36 + 4 <= esz)
							w32(gl + 36, 0x80); /* l_flag: L_SINTR */

						if (58 < esz)
							wb(gl + 58, st); /* l_stat */

						if (64 + 5 <= esz && st == 3)
							guest_write(gl + 64, "wait", 5); /* l_wmesg */

						if (104 + 4 <= esz)
							w32(gl + 104, (uint32_t)h->pid);

						cl = (uint32_t)strlen(h->comm);

						if (cl > 19)
							cl = 19;

						if (108 + cl <= esz)
							guest_write(gl + 108, h->comm, cl);
					}

					m++;
				}

				if (oldlenp)
					w32(oldlenp, (uint32_t)m * esz + (oldp ? 0 : esz));

				rv = 0;
				break;
			}

			if (top == 1 && sub == 48) { /* KERN_PROC_ARGS: {pid, op} */
				int32_t qpid = nlen >= 3 ? (int32_t)r32(namep + 8) : -1;
				uint32_t op = nlen >= 4 ? r32(namep + 12) : 1;
				char cm[64];
				FILE *cf;
				uint32_t l;

				if (qpid < 0)
					qpid = getpid();

				snprintf(cm, sizeof cm, "/proc/%d/comm", qpid);
				cf = fopen(cm, "r");
				cm[0] = 0;

				if (cf) {
					if (fgets(cm, sizeof cm, cf)) {
						char *nl = strchr(cm, '\n');

						if (nl)
							*nl = 0;
					}

					fclose(cf);
				}

				if (op == 2 || op == 4) { /* NARGV/NENV: an int */
					if (oldp && want >= 4)
						w32(oldp, op == 2 ? 1 : 0);

					if (oldlenp)
						w32(oldlenp, 4);

					rv = 0;
					break;
				}

				l = strlen(cm) + 1; /* ARGV/PATHNAME: one string */

				if (op == 3)
					l = 0; /* ENV: empty */

				if (oldp && l) {
					uint32_t nn = want < l ? want : l;

					guest_write(oldp, cm, nn);
				}

				if (oldlenp)
					w32(oldlenp, l);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 83) { /* KERN_BOOTTIME: struct timeval {sec64,usec} */
				FILE *uf = fopen("/proc/uptime", "r");
				double up = 0;
				int64_t bt;

				if (uf) {
					if (fscanf(uf, "%lf", &up) != 1)
						up = 0;

					fclose(uf);
				}

				bt = (int64_t)time(0) - (int64_t)up;

				if (oldp && want >= 12) {
					w32(oldp, (uint32_t)bt);
					w32(oldp + 4, (uint32_t)(bt >> 32));
					w32(oldp + 8, 0);
				}

				if (oldlenp)
					w32(oldlenp, 12);

				rv = 0;
				break;
			}

			{ /* string nodes: hostname + the uname family */
				const char *s = 0;
				char hn[256];

				if (top == 1 && sub == 10) { /* KERN_HOSTNAME */
					if (gethostname(hn, sizeof hn))
						strcpy(hn, "apsim");

					hn[sizeof hn - 1] = 0;
					s = hn;
				}
				else if (top == 1 && sub == 1)
					s = "NetBSD"; /* KERN_OSTYPE */
				else if (top == 1 && sub == 2)
					s = "10.0"; /* KERN_OSRELEASE */
				else if (top == 1 && sub == 4)
					s = "NetBSD 10.0 (APSIM)"; /* KERN_VERSION */
				else if (top == 6 && sub == 1)
					s = "vax"; /* HW_MACHINE */
				else if (top == 6 && sub == 2)
					s = "VAX 11/780 (apsim)"; /* HW_MODEL */
				else if (top == 6 && sub == 12)
					s = "vax"; /* HW_MACHINE_ARCH */
				else if (top == 7 && sub == 4)
					s = "/netbsd"; /* CPU_BOOTED_KERNEL */

				if (s) {
					uint32_t l = strlen(s) + 1;

					if (oldp) {
						uint32_t n = want < l ? want : l;

						guest_write(oldp, s, n);
					}

					if (oldlenp)
						w32(oldlenp, l);

					rv = 0;
					break;
				}
			}

			/* Unknown node: succeed with an empty result.  That is right for
			 * the nodes apsim genuinely has no data for -- HW_IOSTATS (no
			 * disks), KERN_TKSTAT (no tty counters), VM_METER -- where a real
			 * kernel also reports nothing, and returning ENOENT instead would
			 * make callers fail rather than print "no drives attached".
			 *
			 * But it is silent, and that silence is a bug CONCEALER: a caller
			 * cannot tell "nothing to report" from "apsim does not implement
			 * this", so it reads an untouched buffer and uses it.  That is how
			 * ps came to divide by a zero KERN_FSCALE and w/uptime to print
			 * load averages in the tens of thousands from a zero fscale.  Log
			 * the miss under the debug/trace flags so the next such gap is
			 * findable instead of silently wrong. */
			if (Dbg || TraceSys)
				fprintf(stderr, "apsim: sysctl node %u.%u unimplemented -> empty result\n",
					(unsigned)top, (unsigned)sub);

			if (oldlenp)
				w32(oldlenp, 0);

			rv = 0;
			break;
		}

		case 26: { /* ptrace(request, pid, addr, data) -- opt-in APSIM_PTRACE.
				* syscall 26 = ptrace in both the BSD a.out lineage and NetBSD,
				* so this serves every personality (struct reg order matches).
				*/
			int req = (int)sysarg(argbase, 0), pid = (int)sysarg(argbase, 1);
			uint32_t addr = sysarg(argbase, 2), data = sysarg(argbase, 3);
			long prv = 0;
			int er;

			if (!Gptrace) {
				e = EINVAL;
				break;
			}

			if (req == PT_TRACE_ME) {
				Traced = 1;
				PtTracerPid = (int)getppid(); /* the tracer is our parent now;
							       * capture its pid while it is alive
							       * so a later connect can detect its
							       * death (getppid changes on reparent)
							       * instead of retrying forever */
				rv = 0;
				break;
			} /* tracee declares itself */

			er = pt_tracer_op(req, pid, addr, data, &prv);

			if (er) {
				e = er;
				break;
			}

			rv = prv;
			break;
		}

		case 344:
		case 455: { /* kqueue() / kqueue1(flags) */
			int i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			for (i = 0; i < KQ_MAX && Kq[i].fd > 0; i++)
				;

			if (i == KQ_MAX) {
				e = EMFILE;
				break;
			}

			rv = open("/dev/null", O_RDONLY | (code == 455 && (sysarg(argbase, 0) & 0x400000) ? O_CLOEXEC : 0));

			if (rv < 0) {
				e = errno;
				break;
			}

			Kq[i].fd = (int)rv;
			memset(Kq[i].ev, 0, sizeof Kq[i].ev);
			break;
		}

		case 435:
		case 501: { /* __kevent50/__kevent100(kq, chg, nchg, evl, nev, ts) */
			struct kq *kqp;
			uint32_t chg, nchg, evl, nev, tsp, i, nout = 0;
			int64_t deadline = -1;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			kqp = kq_find((int)sysarg(argbase, 0));

			if (!kqp) {
				e = EBADF;
				break;
			}

			chg = sysarg(argbase, 1);
			nchg = sysarg(argbase, 2);
			evl = sysarg(argbase, 3);
			nev = sysarg(argbase, 4);
			tsp = sysarg(argbase, 5);

			if (nchg > 64 || nev > 64) {
				e = EINVAL;
				break;
			}

			if (tsp)
				deadline = now_ms() + (int64_t)(int32_t)r32(tsp) * 1000 + (int32_t)r32(tsp + 8) / 1000000;

			for (i = 0; i < nchg; i++) { /* apply the changelist */
				uint32_t c = chg + i * 28, id = r32(c), fil = r32(c + 4), fl = r32(c + 8);
				int k, free_ = -1, found = -1;

				for (k = 0; k < KQEV_MAX; k++) {
					if (kqp->ev[k].live && kqp->ev[k].ident == id && kqp->ev[k].filter == fil)
						found = k;
					else if (!kqp->ev[k].live && free_ < 0)
						free_ = k;
				}

				if (fl & 0x0002) {
					if (found >= 0)
						kqp->ev[found].live = 0;

					continue;
				} /* EV_DELETE */

				if (!(fl & 0x0001))
					continue; /* !EV_ADD */

				k = found >= 0 ? found : free_;

				if (k < 0)
					continue;

				kqp->ev[k].live = 1;
				kqp->ev[k].ident = id;
				kqp->ev[k].filter = fil;
				kqp->ev[k].flags = fl;
				kqp->ev[k].fflags = r32(c + 12);
				kqp->ev[k].udata = r32(c + 24);

				if (fil == 3) {
					struct stat st; /* VNODE: baseline */

					if (fstat((int)id, &st) == 0) {
						kqp->ev[k].vsize = st.st_size;
						kqp->ev[k].vmtime = st.st_mtime;
						kqp->ev[k].vnlink = st.st_nlink;
					}
				}

				if (fil == 6) {
					int64_t iv = (int64_t)(int32_t)r32(c + 16); /* TIMER: ms */

					kqp->ev[k].tival_ms = iv > 0 ? iv : 1;
					kqp->ev[k].tnext_ms = now_ms() + kqp->ev[k].tival_ms;
				}
			}

			for (;;) { /* poll loop until an event or the timeout */
				int k;

				for (k = 0; k < KQEV_MAX && nout < nev; k++) {
					struct kqev *v = &kqp->ev[k];
					uint32_t trig = 0;
					int64_t data = 0;

					if (!v->live)
						continue;

					if (v->filter == 0 || v->filter == 1) { /* READ/WRITE */
						struct pollfd pf;

						pf.fd = (int)v->ident;
						pf.events = v->filter == 0 ? POLLIN : POLLOUT;
						pf.revents = 0;

						if (poll(&pf, 1, 0) > 0 && (pf.revents & (pf.events | POLLHUP))) {
							trig = 1;

							if (v->filter == 0) {
								int na = 0;

								if (ioctl(pf.fd, FIONREAD, &na) == 0)
									data = na;
							}
						}
					}
					else if (v->filter == 3) { /* VNODE */
						struct stat st;

						if (fstat((int)v->ident, &st) < 0 || st.st_nlink == 0) {
							if (v->fflags & 0x0001) {
								trig = 0x0001;
							} /* NOTE_DELETE */
						}
						else {
							uint32_t ff = 0;

							if (st.st_size > v->vsize && (v->fflags & (0x0002 | 0x0004)))
								ff |= 0x0002 | 0x0004;
							else if (st.st_mtime != v->vmtime && (v->fflags & 0x0002))
								ff |= 0x0002;

							if (ff) {
								trig = ff & v->fflags;
								v->vsize = st.st_size;
								v->vmtime = st.st_mtime;
							}
						}
					}
					else if (v->filter == 6) { /* TIMER */
						if (now_ms() >= v->tnext_ms) {
							trig = 1;
							data = 1;
							v->tnext_ms += v->tival_ms;
						}
					}

					if (trig) {
						uint32_t o = evl + nout * 28;

						w32(o, v->ident);
						w32(o + 4, v->filter);
						w32(o + 8, v->flags & 0x0020);
						w32(o + 12, v->filter == 3 ? trig : 0);
						w32(o + 16, (uint32_t)data);
						w32(o + 20, (uint32_t)(data >> 32));
						w32(o + 24, v->udata);

						if (v->flags & 0x0010)
							v->live = 0; /* EV_ONESHOT */

						nout++;
					}
				}

				if (nout || nev == 0)
					break;

				if (deadline >= 0 && now_ms() >= deadline)
					break;

				struct timespec del = {0, 100000000};

				int rc, se; /* 100ms tick */
				gil_block_enter();
				rc = nanosleep(&del, 0);
				se = errno;
				gil_block_leave();

				if (rc < 0 && se == EINTR) {
					e = EINTR;
					break;
				}

				if (SigRaised) {
					e = EINTR;
					break;
				}
			}

			if (!e)
				rv = nout;

			break;
		}

		case OBSD(7): { /* OpenBSD getentropy(void *buf, size_t nbyte) -> 0.
				 * libc calls this at startup for the malloc/stack-guard
				 * canaries; any bytes satisfy it.  OpenBSD caps nbyte at
				 * 256 and returns -1/EIO above that. */
			uint32_t buf = sysarg(argbase, 0);
			uint32_t n = sysarg(argbase, 1);
			unsigned char rb[256];
			uint32_t i;

			if (n > sizeof rb) {
				e = EIO;
				break;
			}
			/* a small LCG seeded from the call count: deterministic under
			 * APSIM_DET, non-zero, good enough for canaries (not crypto). */
			for (i = 0; i < n; i++) {
				static uint32_t s = 0x9e3779b9u;
				s = s * 1103515245u + 12345u;
				rb[i] = (unsigned char)(s >> 16);
			}
			guest_write(buf, rb, n);
			rv = 0;
			break;
		}

		case OBSD(8): /* __tfork -- real threads; apsim is single-LWP for
			       * OpenBSD, so refuse cleanly (pthread'd programs only) */
			e = ENOSYS;
			break;

		case OBSD(18): { /* getdtablecount -> number of open fds.  Cheap honest
				  * count via fcntl(F_GETFD) up to the soft table size. */
			int fd, cnt = 0, max = (int)sysconf(_SC_OPEN_MAX);

			if (max <= 0 || max > 4096)
				max = 256;
			for (fd = 0; fd < max; fd++)
				if (fcntl(fd, F_GETFD) != -1)
					cnt++;
			rv = cnt;
			break;
		}

		case OBSD(263): { /* OpenBSD pipe(int fdp[2]) -- fds written to *fdp,
				   * returns 0 (unlike the 4.x pipe that returns them in
				   * r0/r1). */
			uint32_t fdp = sysarg(argbase, 0);
			int fds[2];

			if (pipe(fds) < 0) {
				e = errno;
				break;
			}
			w32(fdp + 0, (uint32_t)fds[0]);
			w32(fdp + 4, (uint32_t)fds[1]);
			rv = 0;
			break;
		}

		case OBSD(38): { /* stat(path, buf) -- shaped: put_guest_stat_obsd picks
				  * the 96-byte (2.7-5.4) or 128-byte (5.5+) layout */
			struct stat st;
			char *p = hostpath(sysarg(argbase, 0));

			if (stat(p, &st) < 0)
				e = errno;
			else
				put_guest_stat_obsd(sysarg(argbase, 1), &st);
			break;
		}

		case OBSD(40): { /* lstat(path, buf) */
			struct stat st;
			char *p = hostpath_nf(sysarg(argbase, 0));

			if (lstat(p, &st) < 0)
				e = errno;
			else
				put_guest_stat_obsd(sysarg(argbase, 1), &st);
			break;
		}

		case OBSD(53): { /* fstat(fd, buf) */
			struct stat st;

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat_obsd(sysarg(argbase, 1), &st);
			break;
		}

		case OBSD(67): { /* gettimeofday(tvp, tzp) -- shaped: OpenBSD's timeval is
				  * {long sec; long usec} at 2.7-5.4, {int64 sec; long usec}
				  * at 5.5+.  Pick the layout, don't remap to a 32-bit-only id. */
			uint32_t tvp = sysarg(argbase, 0);
			struct timeval tv;

			if (tvp) {
				gettimeofday(&tv, 0);
				if (Kobsd64) {
					w32(tvp + 0, (uint32_t)tv.tv_sec); /* tv_sec, quad */
					w32(tvp + 4, 0);
					w32(tvp + 8, (uint32_t)tv.tv_usec);
				} else {
					w32(tvp + 0, (uint32_t)tv.tv_sec); /* tv_sec, long */
					w32(tvp + 4, (uint32_t)tv.tv_usec);
				}
			}
			rv = 0;
			break;
		}

		case OBSD(329): /* __set_tcb(void *tcb) -- stash the thread-control-block
				 * pointer libc installs at startup */
			OpenbsdTcb = sysarg(argbase, 0);
			rv = 0;
			break;

		case OBSD(330): /* __get_tcb(void) -> the stashed TCB pointer */
			rv = OpenbsdTcb;
			break;

		case 305: /* issetugid -> 0 (not set-id) */
			if (!Knetbsd && !Kopenbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 311: /* _lwp_self -> current lwp id */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = Cur ? Cur->lid : 1;
			break;

		case 316: /* _lwp_getprivate -> stored TCB pointer */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = NB_lwp_private;
			break;

		case 317: /* _lwp_setprivate(ptr) -- store TLS/TCB pointer */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			NB_lwp_private = sysarg(argbase, 0);
			rv = 0;
			break;

		/* ---- libpthread LWP park/unpark.  _lwp_park blocks the calling LWP
		* until another LWP unparks it or the timeout elapses; an unpark that
		* arrives first is kept as a token, so the next park returns at once.
		* A park may itself unpark a target LWP in the same call (the `unpark'
		* arg).  ___lwp_park60(clockid, flags, ts, unpark, hint, unparkhint):
		* ts at arg2 = {sec64, nsec}.
		*/

		case 478:
		case 320:
		case 434: { /* _lwp_park: block until unparked/timeout.
				* ___lwp_park60(clockid, flags, ts, unpark, hint, unparkhint);
				* compat forms put ts@arg0, unpark-lid@arg1.  A park can also
				* unpark another LWP in the same call (the `unpark` arg).
				*/
			uint32_t tsp, uarg;
			int64_t ms = -1;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			if (code == 478) {
				tsp = sysarg(argbase, 2);
				uarg = sysarg(argbase, 3);

				if (tsp)
					ms = (int64_t)(int32_t)r32(tsp) * 1000 + (int32_t)r32(tsp + 8) / 1000000;
			}
			else {
				tsp = sysarg(argbase, 0);
				uarg = sysarg(argbase, 1);

				if (tsp)
					ms = (int64_t)(int32_t)r32(tsp) * 1000 + (int32_t)r32(tsp + (code == 434 ? 8 : 4)) / 1000000;
			}

			if (uarg)
				lwp_unpark_lid((int)uarg);

			if (Cur->unpark) {
				Cur->unpark = 0;
				rv = 0;
				break;
			} /* a token was waiting */

			Cur->state = LWP_PARK;
			Cur->waitlid = -1;
			Cur->deadline = (ms >= 0) ? lwp_now_ms() + ms : -1;
			int w = lwp_park_wait();

			if (w)
				e = w;
			else
				rv = 0;

		   /* blocks this thread; EINTR
			* flows through the ERESTART filter (re-park or deliver)
			*/
			break;
		}

		case 321: { /* _lwp_unpark(lwp, hint) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();
			lwp_unpark_lid((int)sysarg(argbase, 0));
			rv = 0;
			break;
		}

		case 322: { /* _lwp_unpark_all(targets, ntargets, hint) -> count */
			uint32_t lp = sysarg(argbase, 0), n = sysarg(argbase, 1), i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			if (lp)

				for (i = 0; i < n && i < 1024; i++)
					lwp_unpark_lid((int)r32(lp + i * 4));

			rv = n;
			break;
		}

		case 313:
		case 314: /* _lwp_suspend / _lwp_continue -- accept as a no-op (not modelled) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 310: /* _lwp_exit -- terminate the current LWP (this host thread ends) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			if (Nlwp <= 1)
				exit(0); /* last LWP: the process exits */

			Nlwp--;
			Cur->state = Cur->detached ? LWP_FREE : LWP_ZOMB;
			LDBG("exit lid=%d Nlwp=%d\n", Cur->lid, Nlwp);
			lwp_wake_waiters(Cur->lid);
			gil_drop(); /* release the GIL, then leave the thread */
			pthread_exit(0);
			/* NOTREACHED */

		case 312: { /* _lwp_wait(lid, &departed) -- reap/await a departed LWP */
			int wlid = (int)sysarg(argbase, 0);
			uint32_t dep = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			for (;;) { /* claim a departed LWP, or block until one departs and retry */
				struct glwp *z = 0;
				int i, w;

				for (i = 0; i < NLWP; i++) /* claim atomically under the GIL */

					if (Lwp[i].state == LWP_ZOMB && (wlid == 0 || Lwp[i].lid == wlid)) {
						z = &Lwp[i];
						break;
					}

				if (z) {
					if (dep)
						w32(dep, (uint32_t)z->lid);

					z->state = LWP_FREE; /* reaped exactly once */
					rv = 0;
					break;
				}

				if (wlid && !lwp_by_lid(wlid)) { /* target gone (never existed / already reaped) */
					e = ESRCH;
					break;
				}

				Cur->state = LWP_PARK; /* block until a departure rouses us, then retry the claim */
				Cur->deadline = -1;
				Cur->waitlid = wlid;
				Cur->waitdep = 0; /* the claim above writes *departed, not the waker */
				w = lwp_park_wait();

				if (w) { /* interrupted by a signal */
					e = w;
					break;
				}
			}

			break;
		}

		case 318: { /* _lwp_kill(lwp, sig) -- deliver sig to a specific LWP */
			int tl = (int)sysarg(argbase, 0), gs = (int)sysarg(argbase, 1);
			struct glwp *t;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (gs < 0 || gs >= 32) {
				e = EINVAL;
				break;
			}

			lwp_main_init();
			t = (tl <= 0) ? Cur : lwp_by_lid(tl); /* <=0 targets the caller (lwpid 0/self) */

			if (!t) {
				e = ESRCH;
				break;
			}

			if (gs == 0) {
				rv = 0;
				break;
			} /* sig 0: existence check only */

			t->tpending[gs] = 1;
			SigRaised = 1; /* thread-directed: delivered on t, its mask */
			lwp_poke(t);   /* rouse t if parked or blocked in a syscall */
			rv = 0;
			break;
		}

		case 323: /* _lwp_setname -- accept */
		case 319: /* _lwp_detach -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 324: /* _lwp_getname(lwp, name, len) -> "" */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			uint32_t nb = sysarg(argbase, 1), nl = sysarg(argbase, 2);

			if (nb && nl)
				wb(nb, 0);

			rv = 0;
			break;

		case 325: { /* _lwp_ctl(features, &addr) -- per-LWP fast-info area.
				* struct lwpctl { volatile int lc_curcpu, lc_pctr; }; hand back
				* a small guest region with lc_curcpu = 0 (cpu 0, not NONE).
				*/
			uint32_t ap2 = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!NB_lwpctl) {
				NB_lwpctl = NB_mmap_next;
				NB_mmap_next += PGSZ;
				w32(NB_lwpctl, 0);
				w32(NB_lwpctl + 4, 0);
			}

			if (ap2)
				w32(ap2, NB_lwpctl);

			rv = 0;
			break;
		}

		case 346: /* _sched_setparam -- accept as a no-op (scheduling is the host's) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 416: /* __posix_fadvise50(fd, PAD, off64, len64, advice) -- advisory
			* I/O hint (xz issues it); nothing to model, accept
			*/

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 309: { /* _lwp_create(ucontext, flags, &new_lwp) -- spawn an LWP (a
				* real host thread) sharing the guest address space.  The start
				* context's machine state (gregs at ucp+36: r0-r11, ap, fp, sp,
				* pc, psl) becomes the new LWP's registers; _UC_TLSBASE means the
				* TLS pointer sits at [sp] (pop it, as cpu_setmcontext does).
				*/
			uint32_t ucp = sysarg(argbase, 0), flags = sysarg(argbase, 1), nlp = sysarg(argbase, 2), fl, psl;
			struct glwp *l;
			int i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();
			l = lwp_alloc();

			if (!l) {
				e = EAGAIN;
				break;
			}

			for (i = 0; i < 12; i++)
				l->start_R[i] = r32(ucp + 36 + 4 * i);

			l->start_R[12] = r32(ucp + 36 + 48);
			l->start_R[13] = r32(ucp + 36 + 52);
			l->start_R[14] = r32(ucp + 36 + 56);
			l->start_R[15] = r32(ucp + 36 + 60);
			psl = r32(ucp + 36 + 64);
			l->start_cc[0] = (psl >> 3) & 1;
			l->start_cc[1] = (psl >> 2) & 1;
			l->start_cc[2] = (psl >> 1) & 1;
			l->start_cc[3] = psl & 1;
			fl = r32(ucp + 0);

			if (fl & 0x00080000) {
				l->start_priv = r32(l->start_R[14]);
				l->start_R[14] += 4;
			} /* _UC_TLSBASE */

			l->start_sigmask = Gsigmask;
			l->waitlid = -1;
			l->detached = (flags & 1) ? 1 : 0; /* LWP_DETACHED */
			l->state = LWP_RUN;
			Nlwp++;

			if (nlp)
				w32(nlp, (uint32_t)l->lid);

			if (pthread_create(&l->th, 0, lwp_thread_main, l) != 0) { /* spawn the host thread */
				l->state = LWP_FREE;
				Nlwp--;
				e = EAGAIN;
				break;
			}

			pthread_detach(l->th); /* never joined; LWP lifecycle is via glwp */
			LDBG("create lid=%d Nlwp=%d\n", l->lid, Nlwp);
			rv = 0;
			break;
		}

		case 418: { /* __gettimeofday50(tv, tz) -- 64-bit time_t */
			uint32_t tvp = sysarg(argbase, 0);
			struct timeval tv;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gettimeofday(&tv, 0);

			if (tvp) {
				w32(tvp + 0, (uint32_t)tv.tv_sec);
				w32(tvp + 4, (uint32_t)((uint64_t)tv.tv_sec >> 32));
				w32(tvp + 8, tv.tv_usec);
			}

			rv = 0;
			break;
		}

		case 430: { /* __nanosleep50(rqtp, rmtp) -- timespec {time_t64, long nsec} */
			uint32_t rq = sysarg(argbase, 0), rm = sysarg(argbase, 1);
			struct timespec req, rem;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			req.tv_sec = (int32_t)r32(rq + 0);
			req.tv_nsec = (int32_t)r32(rq + 8);
			int rc;

			gil_block_enter();
			rc = nanosleep(&req, &rem);
			e = rc < 0 ? errno : 0;
			gil_block_leave();

			if (e) { /* EINTR: report remaining */
				if (rm) {
					w32(rm + 0, (uint32_t)rem.tv_sec);
					w32(rm + 4, 0);
					w32(rm + 8, rem.tv_nsec);
				}
			}

			break;
		}

		case 425:
		case 426: { /* __setitimer50(which,new,old) / __getitimer50(which,val)
				* NetBSD alarm(3) is setitimer(ITIMER_REAL) in libc, so every
				* timeout user (ftp, ping, ...) lands here.  itimerval is a
				* pair of 64-bit-time_t timevals: {sec64@0, usec@8} = 12 each,
				* interval@0 value@12.  VIRTUAL/PROF tick on host CPU time,
				* which runs hot relative to emulated instructions -- fine for
				* their profiling role.
				*/
			int which = (int)sysarg(argbase, 0), hw;
			uint32_t np, op;
			struct itimerval nv, ov;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			hw = which == 0 ? ITIMER_REAL : which == 1 ? ITIMER_VIRTUAL
						: which == 2	   ? ITIMER_PROF
								: -1;

			if (hw < 0) {
				e = EINVAL;
				break;
			}

			memset(&ov, 0, sizeof ov);

			if (code == 426) {
				op = sysarg(argbase, 1);

				if (getitimer(hw, &ov) < 0) {
					e = errno;
					break;
				}
			}
			else {
				np = sysarg(argbase, 1);
				op = sysarg(argbase, 2);

				if (!np) {
					e = EFAULT;
					break;
				}

				memset(&nv, 0, sizeof nv);
				nv.it_interval.tv_sec = (int32_t)r32(np + 0);
				nv.it_interval.tv_usec = (int32_t)r32(np + 8);
				nv.it_value.tv_sec = (int32_t)r32(np + 12);
				nv.it_value.tv_usec = (int32_t)r32(np + 20);

				if (setitimer(hw, &nv, &ov) < 0) {
					e = errno;
					break;
				}
			}

			if (op) {
				w32(op + 0, (uint32_t)ov.it_interval.tv_sec);
				w32(op + 4, 0);
				w32(op + 8, (uint32_t)ov.it_interval.tv_usec);
				w32(op + 12, (uint32_t)ov.it_value.tv_sec);
				w32(op + 16, 0);
				w32(op + 20, (uint32_t)ov.it_value.tv_usec);
			}

			rv = 0;
			break;
		}

		case 427: { /* __clock_gettime50(clk, ts) -- 64-bit time_t */
			int clk = (int)sysarg(argbase, 0);
			uint32_t tsp = sysarg(argbase, 1);
			struct timespec ts;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			clock_gettime(clk == 3 ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);

			if (tsp) {
				w32(tsp + 0, (uint32_t)ts.tv_sec);
				w32(tsp + 4, (uint32_t)((uint64_t)ts.tv_sec >> 32));
				w32(tsp + 8, ts.tv_nsec);
			}

			rv = 0;
			break;
		}
		/* ---- Ultrix-32: DEC's additions above the 4.2BSD numbering ----
		 * Gated on Kultrix because this range is not free in the other
		 * personalities -- NetBSD numbers 151-170 for its own calls, and
		 * System V R2 reaches the same IPC functionality through the
		 * multiplexed msgsys/semsys/shmsys at 49/53/52 instead.  Numbers
		 * are from the distribution's own syscall.h, and are stable across
		 * the Ultrix VAX line: 2.0 and 4.5 agree on all of them.
		 *
		 * They are stable only ON THE VAX.  Ultrix 4.x also ran on MIPS
		 * DECstations, and its syscall.h gives that port a DIFFERENT set
		 * behind #ifdef __mips -- uname 179, getdirentries 159,
		 * get/setdomainname 165/166 -- while the VAX arm keeps 158/164/
		 * 169/170 and spends 159 on shmsys.  Reading the MIPS arm as a
		 * later revision of the VAX one is a mistake worth naming here,
		 * because the header presents both without a version in sight.
		 */

		case 158: { /* uname(buf) [Ultrix] -- the System V utsname, which
				* Ultrix gives its own number instead of routing
				* through utssys(57).
				*
				* The five fields are SYS_NMLN = 32 bytes each, not
				* the 9 that System III and early System V used, so
				* the struct is 160 bytes.  Both 2.0 and 4.5 agree on
				* 32 (2.0 gets it from <limits.h>, 4.5 from its own
				* __SYS_NMLN).  Getting this wrong is quiet rather
				* than loud: sysname sits at offset 0 under EITHER
				* width, so a `uname' that prints the system name
				* looks perfectly correct while every later field is
				* read from the wrong place -- and the untouched tail
				* of the guest's struct is whatever was there before.
				*/
			char u[5 * 32], hn[65];
			size_t n;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			memset(u, 0, sizeof u);
			memcpy(u, "ULTRIX", 6); /* sysname */

			if (gethostname(hn, sizeof hn) != 0)
				strcpy(hn, "apsim");

			hn[31] = 0;
			memcpy(u + 32, hn, strlen(hn)); /* nodename */

			n = strlen(Urelease); /* release; see APSIM_ULTRIX */

			if (n > 31)
				n = 31;

			memcpy(u + 64, Urelease, n);
			memcpy(u + 96, "0", 1);	    /* version */
			memcpy(u + 128, "VAX", 3);  /* machine -- what else */
			guest_write(sysarg(argbase, 0), u, sizeof u);
			rv = 0;
			break;
		}

		case 164: { /* getdirentries(fd, buf, nbytes, basep) [Ultrix]
				*
				* 4.2BSD read a directory with read(2); Ultrix added
				* this call, and its getwd() uses it -- which is why
				* pwd(1) was the first thing to fail.  apsim already
				* snapshots a directory into the guest's own record
				* format when it is opened (apsim_io.c dir_build), and
				* read() serves from that snapshot, so this is the same
				* buffer handed out through a different door.
				*
				* basep receives the offset the read STARTED at, which
				* is what a caller rewinds to; the snapshot offset is
				* that position.
				*/
			uint32_t fd = sysarg(argbase, 0), buf = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2), basep = sysarg(argbase, 3);
			struct dirsnap *ds;
			long avail;

			if (!Kvm && !Kultrix) {
				e = ENOSYS;
				break;
			}

			ds = dir_find((int)fd);

			if (!ds) { /* not a directory, or never opened as one */
				e = ENOTDIR;
				break;
			}

			if (basep)
				w32(basep, (uint32_t)ds->off);

			avail = ds->len - ds->off;

			if (avail <= 0)
				n = 0;
			else if ((uint64_t)n > (uint64_t)avail)
				n = (uint32_t)avail;

			guest_write(buf, ds->buf + ds->off, n);
			ds->off += n;
			rv = n;
			break;
		}

		case 161: { /* lockf(fd, function, size) [Ultrix 1.2+]
				*
				* System V record locking, on the segment starting at the
				* CURRENT file offset -- not at 0, which is the mistake
				* this comment exists to prevent: l_whence is SEEK_CUR.
				* size 0 means "to the end of the file", which fcntl
				* spells l_len = 0 too, so it passes straight through.
				*/
			int fd = (int)sysarg(argbase, 0), fn = (int)sysarg(argbase, 1);
			int32_t sz = (int32_t)sysarg(argbase, 2);
			struct flock fl;
			int cmd, r;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			memset(&fl, 0, sizeof fl);
			fl.l_whence = SEEK_CUR;
			fl.l_start = 0;
			fl.l_len = sz;

			switch (fn) {
			case 0:	 /* F_ULOCK */
				fl.l_type = F_UNLCK;
				cmd = F_SETLK;
				break;

			case 1:	 /* F_LOCK -- blocks until it can take the lock */
				fl.l_type = F_WRLCK;
				cmd = F_SETLKW;
				break;

			case 2:	 /* F_TLOCK -- take it or fail */
				fl.l_type = F_WRLCK;
				cmd = F_SETLK;
				break;

			case 3:	 /* F_TEST -- is anyone else holding it? */
				fl.l_type = F_WRLCK;
				cmd = F_GETLK;
				break;

			default:
				e = EINVAL;
				goto lockf_done;
			}

			if (cmd == F_SETLKW) {
				gil_block_enter(); /* waits on another process's lock */
				r = fcntl(fd, cmd, &fl);
				gil_block_leave();
			}
			else
				r = fcntl(fd, cmd, &fl);

			if (r < 0) {
				e = errno;
				break;
			}

			if (fn == 3) { /* F_TEST reports through the struct, not the rv */
				if (fl.l_type != F_UNLCK) {
					e = EACCES;
					break;
				}
			}

			rv = 0;
lockf_done:
			break;
		}

		case 162: { /* ustat(dev, buf) [Ultrix 1.2+] -- free space by device
				*
				* Ultrix's struct ustat is NOT the classic System V one:
				* f_fname is 512 bytes here, not 6, so the struct is 526
				* and f_fpack sits at 520.  Taken from the distribution's
				* own <sys/ustat.h> rather than from what the name implies.
				*
				* dev is ignored for the same reason getmnt reports one
				* filesystem: apsim presents a single namespace, so there
				* is only one answer to give.  f_fname and f_fpack are the
				* superblock's own labels, which apsim has none of, and
				* are left NUL rather than filled with something invented.
				*/
			uint32_t bp = sysarg(argbase, 1);
			struct statvfs sv;
			char u[526];

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			if (statvfs(Root ? Root : "/", &sv)) {
				e = errno;
				break;
			}

			memset(u, 0, sizeof u);
			guest_write(bp, u, sizeof u); /* NUL the whole 526 bytes first */
			w32(bp + 0, (uint32_t)sv.f_bfree); /* f_tfree, in fs blocks */
			w32(bp + 4, (uint32_t)sv.f_ffree); /* f_tinode */
			rv = 0;
			break;
		}

		case 171: { /* sigpending(set) [Ultrix 3.0+]
				*
				* "the set of signals that are blocked from delivery and
				* pending", per the distribution's own sigpending(2).  Both
				* halves matter: apsim tracks arrivals in Pending[] and the
				* per-LWP block mask in Gsigmask, and reporting the first
				* without the second would name signals that are on their
				* way in rather than held back.
				*
				* sigset_t is `int' on Ultrix -- a 32-bit mask, bit (sig-1),
				* the same shape sigblock(109) already uses.
				*/
			uint32_t sp = sysarg(argbase, 0);
			uint32_t m = 0;
			int i;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			for (i = 1; i < 32; i++)
				if (Pending[i])
					m |= 1u << (i - 1);

			w32(sp, m & Gsigmask);
			rv = 0;
			break;
		}

		case 165: /* nfs_biod()  [Ultrix 2.0+] */
		case 166: /* nfs_getfh(fd, fhp) */
		case 167: /* nfs_svc(sock) -- become an NFS server thread */
			/* The NFS server group, refused for the reason exportfs below
			 * is: apsim is one process serving one guest, with nothing for
			 * a remote client to reach.  nfs_svc in particular never
			 * returns on a real system -- it becomes a kernel server
			 * thread -- so answering it would hang the guest in a loop
			 * waiting for requests that cannot arrive.
			 */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 233: /* utc_gettime(tsp, tvp) [Ultrix 4.5, "same as OSF/1"] */
		case 234: /* utc_adjtime(...) */
			/* Left unimplemented deliberately rather than by omission.
			 * These arrived with 4.5 and the distribution documents them
			 * nowhere: no man page, no header beyond the syscall.h line
			 * naming them.  Guessing an argument layout for a call that
			 * hands back a timestamp is how a guest ends up with a
			 * plausible wrong clock, which is worse than no clock -- and
			 * nothing in the 4.5 corpus asks for either.
			 */
			e = ENOSYS;
			break;

		case 252: /* audcntl(cmd, ...) [Ultrix 4.5] */
		case 253: /* audgen(event, tokenp, argp) */
			/* The security auditing subsystem, which chfn and chsh want
			 * before they will edit a password file.  apsim keeps no audit
			 * trail, and a guest told its audit record was written when
			 * none was is worse off than one told auditing is unavailable.
			 */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 254: /* startcpu(cpu) [Ultrix 4.5] */
		case 255: /* stopcpu(cpu) */
			/* Multiprocessor control.  apsim has no CPUs to start or stop
			 * -- the guest's LWPs are host threads -- so this is refused
			 * rather than faked.  The only callers are the commands of the
			 * same name, whose entire job is this call.
			 */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 257: /* setsysinfo(op, buffer, nbytes, arg, flag) [Ultrix 3.0+]
			   *
			   * The counterpart to getsysinfo(256).  Accepted and
			   * discarded, which is the right shape here where it was the
			   * wrong one for exportfs: everything it sets is read back
			   * through getsysinfo, and getsysinfo answers from apsim's
			   * own fixed view rather than from stored state, so a guest
			   * never sees a value it set come back changed.  What it
			   * would set -- machine-check handling, UAC fixup policy --
			   * has no meaning without an MMU or a real CPU underneath.
			   */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			rv = 0;
			break;

		case 168: /* exportfs(name, rootuid, exflags) [Ultrix 2.2 and later]
			   *
			   * Makes a local filesystem mountable by a remote NFS
			   * client.  Refused, and deliberately: apsim is one
			   * process serving one guest, with no NFS server and no
			   * mount table, so there is nothing for a client to
			   * reach.  This is the one place where accepting and
			   * discarding -- what setdomainname below does -- would
			   * be the wrong shape.  That works because a guest reads
			   * its domain back through getdomainname and gets a
			   * consistent answer; an export has no read-back, its
			   * only effect is on machines that cannot exist here, so
			   * success would be a claim rather than a simplification.
			   * mountd(8) would then answer MOUNT requests for a
			   * filesystem nothing can serve.
			   *
			   * EPERM, not ENOSYS: Ultrix has this call.  Refusing on
			   * privilege is both true for an unprivileged guest and
			   * the answer mountd is written to cope with -- it is
			   * what a non-root invocation gets on real hardware.
			   *
			   * Gated like the rest: NetBSD spends 168 on
			   * __futex_get_robust_list.
			   */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 169: /* getdomainname(name, namelen) [Ultrix] */
		case 170: { /* setdomainname(name, namelen) [Ultrix] -- accepted and
				* discarded: the host's domain is not the guest's to
				* set, and a guest that sets one only ever reads it
				* back through 169, which answers from the same place.
				*/
			uint32_t np = sysarg(argbase, 0);
			int dnl = (int)sysarg(argbase, 1);
			const char *dom = getenv("APSIM_DOMAIN");
			size_t dl;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			if (code == 170) { /* accept, do not apply */
				rv = 0;
				break;
			}

			if (!dom)
				dom = "";

			dl = strlen(dom) + 1;

			if (dnl < 0 || (size_t)dnl < dl) {
				e = EINVAL;
				break;
			}

			guest_write(np, dom, dl);
			rv = 0;
			break;
		}

		case 163: { /* getmnt(start, buf, nbytes, mode, path) [Ultrix]
				*
				* What df(1) uses -- 4.2BSD had no statfs, so DEC
				* added this instead, and it was the one call left
				* unimplemented across a sweep of all 327 command
				* binaries in the 3.0 userland.
				*
				* mode picks the question, not just the freshness:
				* *_ONE names a path, *_FD names a descriptor, and
				* *_MANY walks the mount table from *start, which the
				* caller seeds with 0 and the kernel advances.  The
				* NOSTAT_ forms promise not to block, which costs
				* apsim nothing -- statvfs is a local call either way.
				*
				* mode 0 is the call as it stood BEFORE 3.0 added the
				* argument -- 2.0 has no STAT_/NOSTAT_ constants at
				* all, and its df passes 0 there and means "walk the
				* table".  Reading that as an invalid mode is what made
				* 2.0's df report "cannot get mount info" while 3.0's
				* worked, so 0 is the walk.
				*
				* The return value is a COUNT of fs_data structures,
				* and 0 is how *_MANY says the walk is finished.
				*/
			uint32_t sp = sysarg(argbase, 0), buf = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2), mode = sysarg(argbase, 3);
			uint32_t pa = sysarg(argbase, 4);
			int many = (mode <= 2);		      /* NOSTAT/STAT_MANY, and
						               * 0 == the pre-3.0 call */
			int byfd = (mode == 5 || mode == 6);  /* NOSTAT/STAT_FD   */
			int one = (mode == 3 || mode == 4);   /* NOSTAT/STAT_ONE  */

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			if ((!many && !byfd && !one) || n < UL_FS_DATA_SZ) {
				e = EINVAL;
				break;
			}

			if (many) {
				/* apsim presents one filesystem, so the walk is
				 * one entry long: report it when *start is 0 and
				 * say "done" on the call after. */
				if (sp && r32(sp)) {
					rv = 0;
					break;
				}

				e = put_ultrix_fs_data(buf, Root ? Root : "/", -1);

				if (e)
					break;

				if (sp)
					w32(sp, 1);
			}
			else {
				e = byfd ? put_ultrix_fs_data(buf, 0, (int)pa)
					 : put_ultrix_fs_data(buf, hostpath(pa), -1);

				if (e)
					break;
			}

			rv = 1;
			break;
		}

		case 256: { /* getsysinfo(op, buffer, nbytes, start, arg) [Ultrix]
				*
				* DEC's own introspection call, in the "Ultrix
				* Private" range above 250.  It arrived with 3.0 --
				* 2.0's syscall.h stops at 170 and has no sysinfo of
				* any kind -- and by 4.x the startup code asks it for
				* GSI_PROG_ENV before main() runs, which is why every
				* 4.5 binary, pwd and ls included, stopped here
				* rather than somewhere more meaningful.  Answering
				* it for a 2.0 guest costs nothing: a 2.0 binary
				* never makes the call.
				*
				* The contract is a COUNT, not a status: 1 means the
				* buffer was filled, 0 means "no such information on
				* this system", -1 is a real error.  0 is therefore a
				* truthful answer for everything apsim has nothing to
				* say about, and a caller that treats it as fatal would
				* do so on real hardware lacking the feature too.
				*/
			uint32_t op = sysarg(argbase, 0), buf = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2);

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			switch (op) {
			case 1: /* GSI_PROG_ENV -- the process's compatibility mode.
				 * A_BSD (0) from <sys/exec.h>: "all pre-V2.4 a.outs
				 * and BSD", which is exactly what apsim loads.  It
				 * is not A_POSIX (2); claiming that would change how
				 * libc handles signals and pathname limits. */
				if (n < 4) {
					e = EINVAL;
					break;
				}

				w32(buf, 0);
				rv = 1;
				break;

			default:
				rv = 0; /* not available -- the documented answer */
				break;
			}

			break;
		}

		/* ---- calls the personalities define that apsim had left silent -------
		 * Split three ways, and the split is the point.  Some are real work the
		 * host can do; some are privileged operations an unprivileged guest
		 * would be refused on real hardware, where EPERM is the faithful answer
		 * and not a shrug; the rest stay ENOSYS because nothing here can stand
		 * in for them, and those are listed in docs/syscalls/ rather than given
		 * an empty case that only looks like an implementation.
		 */

		case 69: { /* sbrk(incr) -- 4.2BSD gives this its own number beside
			    * break(17).  Returns the OLD break, which is what makes it
			    * usable as an allocator: the caller gets the base of the
			    * region it just asked for.
			    */
			int32_t incr = (int32_t)sysarg(argbase, 0);
			uint32_t old = Brk;

			if (incr < 0 && (uint32_t)(-incr) > Brk) {
				e = EINVAL;
				break;
			}

			Brk = (uint32_t)((int64_t)Brk + incr);
			rv = (long)old;
			break;
		}

		case 76: /* vhangup() -- revoke every other reference to this LWP's
			  * controlling terminal.  apsim gives the guest the host's tty
			  * directly and keeps no table of its own references to revoke,
			  * so there is nothing to do and nothing to report: login(1)
			  * calls this for hygiene and carries on either way.
			  */
			rv = 0;
			break;

		case 78: { /* mincore(addr, len, vec) -- one byte per page, low bit set
			    * if the page is resident.  apsim never pages anything out,
			    * so every page that is mapped is resident and the answer is
			    * all-ones; the useful half of the call is the ENOMEM, which
			    * is how a caller learns the range is not mapped at all.
			    */
			uint32_t a = sysarg(argbase, 0), len = sysarg(argbase, 1);
			uint32_t vec = sysarg(argbase, 2), off;

			for (off = 0; off < len; off += 512)
				if (!va_valid(a + off)) {
					e = ENOMEM;
					break;
				}

			if (e)
				break;

			for (off = 0; off < len; off += 512)
				wb(vec + off / 512, 1);

			rv = 0;
			break;
		}

		case 132: /* mkfifo(path, mode) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (mkfifo(hostpath_nf(sysarg(argbase, 0)),
					sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 241: /* fdatasync(fd) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_enter(); /* a flush to a real disk blocks */
			rv = fdatasync((int)sysarg(argbase, 0));
			gil_block_leave();

			if (rv < 0)
				e = errno;

			break;

		case 270: /* __posix_rename(from, to) [NetBSD] -- rename(2) with the
			   * POSIX semantics NetBSD's own 128 predates.  The host has
			   * only the POSIX one, so both numbers land on it.
			   */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (rename(hostpath_nf(sysarg(argbase, 0)),
					hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 283: /* __posix_chown(path, uid, gid) [NetBSD] */
		case 285: /* __posix_lchown(path, uid, gid) -- does not follow links */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = (code == 283 ? chown : lchown)(hostpath_nf(sysarg(argbase, 0)),
							(uid_t)sysarg(argbase, 1),
							(gid_t)sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;

		case 284: /* __posix_fchown(fd, uid, gid) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = fchown((int)sysarg(argbase, 0), (uid_t)sysarg(argbase, 1),
					(gid_t)sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;

		case 289:      /* preadv(fd, iov, iovcnt, PAD, off_t off) [NetBSD] */
		case 290: {    /* pwritev(fd, iov, iovcnt, PAD, off_t off)
				* The PAD is real: off_t is a quadword and the ABI aligns
				* it, so the offset starts at argument 4, not 3.  Gathered
				* into one buffer the way writev(121) does rather than
				* looping per iovec, so the host sees one call.
				*/
			uint32_t fd = sysarg(argbase, 0), iovp = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2);
			off_t off = (off_t)sq64_arg(argbase, 4);
			long total = 0;
			char *buf;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (code == 290) {
				buf = iov_gather(iovp, n, &total);

				if (!buf) {
					e = ENOMEM;
					break;
				}

				gil_block_enter();
				rv = pwrite((int)fd, buf, (size_t)total, off);
				gil_block_leave();

				if (rv < 0)
					e = errno;

				free(buf);
				break;
			}

			/* preadv: size the buffer from the iovecs, read once, scatter */
			if (iov_gather(iovp, n, &total) == NULL) {
				e = ENOMEM;
				break;
			}

			buf = malloc((size_t)total ? (size_t)total : 1);

			if (!buf) {
				e = ENOMEM;
				break;
			}

			gil_block_enter();
			rv = pread((int)fd, buf, (size_t)total, off);
			gil_block_leave();

			if (rv < 0)
				e = errno;
			else
				iov_scatter(iovp, n, buf, rv);

			free(buf);
			break;
		}

		case 292: { /* __sigpending14(set) [NetBSD] -- blocked and pending, the
			     * same answer Ultrix's 171 gives, into NetBSD's four-word
			     * sigset_t of which apsim uses word 0.
			     */
			uint32_t sp = sysarg(argbase, 0), m = 0;
			int i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			for (i = 1; i < 32; i++)
				if (Pending[i])
					m |= 1u << (i - 1);

			w32(sp, m & Gsigmask);
			w32(sp + 4, 0);
			w32(sp + 8, 0);
			w32(sp + 12, 0);
			rv = 0;
			break;
		}

		case 350: /* sched_yield() [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_leave(); /* yielding while holding the GIL yields nothing */
			sched_yield();
			gil_block_enter();
			rv = 0;
			break;

		case 354: /* fsync_range(fd, flags, off_t start, off_t length) [NetBSD]
			   * Flushed whole rather than by range: the host offers no
			   * portable partial-flush with these semantics, and syncing
			   * MORE than asked is safe where syncing less would not be.
			   */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_enter();
			rv = fsync((int)sysarg(argbase, 0));
			gil_block_leave();

			if (rv < 0)
				e = errno;

			break;

		case 454: /* dup3(from, to, flags) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = dup3((int)sysarg(argbase, 0), (int)sysarg(argbase, 1),
					(sysarg(argbase, 2) & 0x00400000) ? O_CLOEXEC : 0);

			if (rv < 0)
				e = errno;

			break;

		case 459: /* mkfifoat(fd, path, mode) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			/* -100 is NetBSD's AT_FDCWD; the *at family below defines
			 * ATFD for the same test, but its macro is scoped there. */
			rv = mkfifoat((int32_t)sysarg(argbase, 0) == -100
					? AT_FDCWD : (int)sysarg(argbase, 0),
					hostpath_nf(sysarg(argbase, 1)),
					sysarg(argbase, 2) & 07777);

			if (rv < 0)
				e = errno;

			break;

		case 472: { /* futimens(fd, const struct timespec times[2]) [NetBSD]
			     * timespec is {time_t64, long nsec}, so 12 bytes each and
			     * the second starts at +12.  A null pointer means "now".
			     */
			uint32_t tp = sysarg(argbase, 1);
			struct timespec ts[2];

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				ts[0].tv_sec = (time_t)(((uint64_t)r32(tp + 4) << 32) | r32(tp));
				ts[0].tv_nsec = (long)r32(tp + 8);
				ts[1].tv_sec = (time_t)(((uint64_t)r32(tp + 16) << 32) | r32(tp + 12));
				ts[1].tv_nsec = (long)r32(tp + 20);
			}

			rv = futimens((int)sysarg(argbase, 0), tp ? ts : NULL);

			if (rv < 0)
				e = errno;

			break;
		}

		case 479: { /* posix_fallocate(fd, off_t pos, off_t len) [NetBSD] --
			     * returns the error directly rather than through errno,
			     * which is why this one does not set `e'.
			     */
			int r;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_enter();
			r = posix_fallocate((int)sysarg(argbase, 0),
					(off_t)sq64_arg(argbase, 2),
					(off_t)sq64_arg(argbase, 4));
			gil_block_leave();
			rv = r;
			break;
		}

		case 355: { /* uuidgen(struct uuid *store, int count) [NetBSD]
			     * Version-4 (random) UUIDs, 16 bytes each, laid out
			     * time_low(4) time_mid(2) time_hi_and_version(2)
			     * clock_seq_hi_and_reserved(1) clock_seq_low(1) node(6).
			     * The two variant fields are not free bits: version 4 goes
			     * in the top nibble of time_hi_and_version and the RFC 4122
			     * variant in the top two bits of clock_seq_hi, or what
			     * comes back is random bytes rather than a UUID.
			     */
			uint32_t st = sysarg(argbase, 0);
			int n = (int)sysarg(argbase, 1), i;
			unsigned char u[16];
			FILE *rf;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (n < 0) {
				e = EINVAL;
				break;
			}

			rf = fopen("/dev/urandom", "rb");

			if (!rf) {
				e = EIO;
				break;
			}

			for (i = 0; i < n; i++) {
				if (fread(u, 1, sizeof u, rf) != sizeof u) {
					e = EIO;
					break;
				}

				u[6] = (unsigned char)((u[6] & 0x0f) | 0x40); /* version 4 */
				u[8] = (unsigned char)((u[8] & 0x3f) | 0x80); /* RFC 4122   */
				guest_write(st + (uint32_t)i * 16, (char *)u, sizeof u);
			}

			fclose(rf);

			if (!e)
				rv = 0;

			break;
		}

		case 460: /* mknodat(fd, path, mode, dev) [NetBSD] -- the host decides
			   * whether it is allowed.  A FIFO or a plain file goes through
			   * unprivileged; a device node comes back EPERM from the host,
			   * which is the same answer real hardware gives, so no gate of
			   * apsim's own is needed or wanted here.
			   */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			/* (fd, path, mode, int PAD, dev_t dev) -- the PAD is in the
			 * vendor's own <sys/syscallargs.h>, and dev is a quadword,
			 * so dev starts at argument 4 and not 3. */
			rv = mknodat((int32_t)sysarg(argbase, 0) == -100
					? AT_FDCWD : (int)sysarg(argbase, 0),
					hostpath_nf(sysarg(argbase, 1)),
					sysarg(argbase, 2),
					(dev_t)sq64_arg(argbase, 4));

			if (rv < 0)
				e = errno;

			break;

		/* ---- privileged operations: EPERM is the faithful answer ------------
		 * Every one of these is root-only on the systems that define it, and
		 * apsim runs its guest unprivileged against a host filesystem it does
		 * not own.  ENOSYS would say "this kernel has no such call", which is
		 * false; EPERM says "not for you", which is both true and what the
		 * callers are written to handle.  Naming them here also stops the
		 * dispatcher's default from hiding a call somebody might want later.
		 */
		case 21:  /* mount(type, dir, flags, data) */
		case 22:  /* umount(path) */
		case 51:  /* acct(path) -- turn process accounting on */
		case 55:  /* reboot(howto) */
		case 61:  /* chroot(path) */
		case 85:  /* swapon(path) */
		case 122: /* settimeofday(tv, tz) */
		case 140: /* adjtime(delta, olddelta) */
		case 148: /* setquota(special, file) */
		case 149: /* quota(cmd, uid, arg, addr) */
		case 203: /* mlock(addr, len) */
		case 204: /* munlock(addr, len) */
		case 242: /* mlockall(flags) */
		case 243: /* munlockall() */
			e = EPERM;
			break;

		/* ---- the *at family (NetBSD 10 coreutils reach for these; ln was the
		* first to hit linkat).  dirfd passes through (AT_FDCWD is -100 on both
		* sides); an absolute path still takes the guest-root mapping, and a
		* host *at call ignores its dirfd for an absolute path, so both cases
		* compose.  The AT_* flag
		* bits differ: NetBSD EACCESS/NOFOLLOW/FOLLOW/REMOVEDIR =
		* 0x100/0x200/0x400/0x800 vs Linux 0x200/0x100/0x400/0x200. ----
		*/

	#define AT_G2H(f) (((f) & 0x100 ? AT_EACCESS : 0) | ((f) & 0x200 ? AT_SYMLINK_NOFOLLOW : 0) | ((f) & 0x400 ? AT_SYMLINK_FOLLOW : 0) | ((f) & 0x800 ? AT_REMOVEDIR : 0))

	/* The guest's AT_FDCWD and the host's are both -100 -- two constants that
	 * happen to agree rather than one shared one, which is why the conversion
	 * is written out instead of passing the value through.  Naming it keeps
	 * that reasoning in one place rather than restating -100 at each of the
	 * twelve call sites. */
	#define ATFD(f) ((int32_t)(f) == -100 ? AT_FDCWD : (int)(f))

		case 457: { /* linkat(fd1, name1, fd2, name2, flags) */
			int f1 = (int32_t)sysarg(argbase, 0), f2 = (int32_t)sysarg(argbase, 2);
			char *n1, *n2;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			n1 = strdup(hostpath(sysarg(argbase, 1)));
			n2 = strdup(hostpath(sysarg(argbase, 3)));

			if (!n1 || !n2) { /* OOM: never pass a NULL path to linkat */
				free(n1);
				free(n2);
				e = ENOMEM;
				break;
			}

			rv = linkat(ATFD(f1), n1, ATFD(f2), n2,
					AT_G2H(sysarg(argbase, 4)) & AT_SYMLINK_FOLLOW);

			if (rv < 0)
				e = errno;

			free(n1);
			free(n2);
			break;
		}

		case 458: { /* renameat(fromfd, from, tofd, to) */
			int f1 = (int32_t)sysarg(argbase, 0), f2 = (int32_t)sysarg(argbase, 2);
			char *n1, *n2;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			n1 = strdup(hostpath_nf(sysarg(argbase, 1)));
			n2 = strdup(hostpath_nf(sysarg(argbase, 3)));

			if (!n1 || !n2) { /* OOM: never pass a NULL path to renameat */
				free(n1);
				free(n2);
				e = ENOMEM;
				break;
			}

			rv = renameat(ATFD(f1), n1, ATFD(f2), n2);

			if (rv < 0)
				e = errno;

			free(n1);
			free(n2);
			break;
		}

		case 461: { /* mkdirat(fd, path, mode) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = mkdirat(ATFD(fd), hostpath(sysarg(argbase, 1)), sysarg(argbase, 2) & 07777);

			if (rv < 0)
				e = errno;

			break;
		}

		case 462: { /* faccessat(fd, path, mode, flag) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = faccessat(ATFD(fd), hostpath(sysarg(argbase, 1)),
					sysarg(argbase, 2), AT_G2H(sysarg(argbase, 3)));

			if (rv < 0)
				e = errno;

			break;
		}

		case 463: { /* fchmodat(fd, path, mode, flag) */
			int fd = (int32_t)sysarg(argbase, 0);
			uint32_t fl = sysarg(argbase, 3);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fl & 0x200) {
				rv = 0;
				break;
			} /* NOFOLLOW = lchmod: symlink modes are a no-op */

			rv = fchmodat(ATFD(fd), hostpath(sysarg(argbase, 1)), sysarg(argbase, 2) & 07777, 0);

			if (rv < 0)
				e = errno;

			break;
		}

		case 464: { /* fchownat(fd, path, uid, gid, flag) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = fchownat(ATFD(fd), hostpath(sysarg(argbase, 1)),
					(uid_t)sysarg(argbase, 2), (gid_t)sysarg(argbase, 3),
					AT_G2H(sysarg(argbase, 4)) & AT_SYMLINK_NOFOLLOW);

			if (rv < 0)
				e = errno;

			break;
		}

		case 466: { /* fstatat(fd, path, buf, flag) */
			int fd = (int32_t)sysarg(argbase, 0);
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fstatat(ATFD(fd), hostpath(sysarg(argbase, 1)), &st,
					AT_G2H(sysarg(argbase, 3)) & AT_SYMLINK_NOFOLLOW) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 2), &st);

			break;
		}

		case 467: { /* utimensat(fd, path, ts[2], flag) -- timespec {sec64, nsec}
				* = 12 bytes each; UTIME_NOW/OMIT values match Linux
				*/
			int fd = (int32_t)sysarg(argbase, 0);
			uint32_t tp = sysarg(argbase, 2);
			struct timespec ts[2];

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				ts[0].tv_sec = (int32_t)r32(tp + 0);
				ts[0].tv_nsec = (int32_t)r32(tp + 8);
				ts[1].tv_sec = (int32_t)r32(tp + 12);
				ts[1].tv_nsec = (int32_t)r32(tp + 20);
			}

			rv = utimensat(ATFD(fd), hostpath(sysarg(argbase, 1)), tp ? ts : 0,
					AT_G2H(sysarg(argbase, 3)) & AT_SYMLINK_NOFOLLOW);

			if (rv < 0)
				e = errno;

			break;
		}

		case 456: { /* paccept(s, name, anamelen, mask, flags) -- NetBSD's accept
			     * with SOCK_* creation flags and a signal mask applied for
			     * the duration of the wait */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;
			uint32_t mp = sysarg(argbase, 3);
			int hf = 0, fl = (int)sysarg(argbase, 4);
			uint32_t oldmask = Gsigmask;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fl & 0x10000000)
				hf |= SOCK_CLOEXEC; /* same high bits as socket(2) */

			if (fl & 0x20000000)
				hf |= SOCK_NONBLOCK;

			/* A non-null mask replaces the LWP's blocked set while the
			 * accept waits, exactly as pselect does; apsim keeps the
			 * guest set in word 0 of the sigset. */
			if (mp)
				Gsigmask = r32(mp);

			gil_block_enter();
			rv = accept4(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl, hf);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (mp)
				Gsigmask = oldmask;

			if (rv < 0)
				break;

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 468: { /* openat(fd, path, flags, mode) -- flags translated by the
			     * same open_flags_g2h() the open handler (case 5) uses */
			int fd = (int32_t)sysarg(argbase, 0);
			int lockmode, hf;
			char pbuf[2048];
			char *p;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			hf = open_flags_g2h(sysarg(argbase, 2), &lockmode);
			snprintf(pbuf, sizeof pbuf, "%s", hostpath(sysarg(argbase, 1)));
			p = pbuf;
			gil_block_enter(); /* blocks on a FIFO; see case 5 */
			rv = openat(ATFD(fd), p, hf, sysarg(argbase, 3) & 07777);
			gil_block_leave();

			if (rv >= 0 && open_apply_lock((int)rv, lockmode, hf) < 0)
				rv = -1; /* O_SHLOCK/O_EXLOCK denied: fd already closed */

			if (rv < 0)
				e = errno;
			else {
				struct stat st; /* snapshot directories for read() */

				if (fstat(rv, &st) == 0 && S_ISDIR(st.st_mode))
					dir_open((int)rv, p);
			}

			break;
		}

		case 469: { /* readlinkat(fd, path, buf, bufsiz) */
			int fd = (int32_t)sysarg(argbase, 0);
			char hb[1024];
			long n;
			uint32_t gb = sysarg(argbase, 2), gl = sysarg(argbase, 3);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (gl > sizeof hb)
				gl = sizeof hb;

			n = readlinkat(ATFD(fd), hostpath_nf(sysarg(argbase, 1)), hb, gl);

			if (n < 0) {
				e = errno;
				break;
			}

			guest_write(gb, hb, n);
			rv = n;
			break;
		}

		case 470: { /* symlinkat(target, fd, linkpath) */
			int fd = (int32_t)sysarg(argbase, 1);
			char *t, *l;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			t = strdup(gstr(sysarg(argbase, 0))); /* target is NOT root-mapped */
			l = strdup(hostpath_nf(sysarg(argbase, 2)));

			if (!t || !l) { /* OOM: never pass a NULL path to symlinkat */
				free(t);
				free(l);
				e = ENOMEM;
				break;
			}

			rv = symlinkat(t, ATFD(fd), l);

			if (rv < 0)
				e = errno;

			free(t);
			free(l);
			break;
		}

		case 471: { /* unlinkat(fd, path, flag) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = unlinkat(ATFD(fd), hostpath_nf(sysarg(argbase, 1)),
					AT_G2H(sysarg(argbase, 2)) & AT_REMOVEDIR);

			if (rv < 0)
				e = errno;

			break;
		}

		case 477: { /* clock_nanosleep(clock, flags, rqtp, rmtp) -- sleep(1) uses
				* this now; timespec is the 64-bit-time_t {sec64, nsec}
				*/
			int clk = (int)sysarg(argbase, 0), fl = (int)sysarg(argbase, 1), err;
			uint32_t rq = sysarg(argbase, 2), rm = sysarg(argbase, 3);
			struct timespec req, rem;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			req.tv_sec = (int32_t)r32(rq + 0);
			req.tv_nsec = (int32_t)r32(rq + 8);
			memset(&rem, 0, sizeof rem);
			gil_block_enter(); /* a sleep must not freeze sibling LWPs */
			err = clock_nanosleep(clk == 3 ? CLOCK_MONOTONIC : CLOCK_REALTIME,
						(fl & 1) ? TIMER_ABSTIME : 0, &req, &rem);
			gil_block_leave();

			if (err) {
				e = err;

				if (err == EINTR && rm && !(fl & 1)) {
					w32(rm + 0, (uint32_t)rem.tv_sec);
					w32(rm + 4, 0);
					w32(rm + 8, (uint32_t)rem.tv_nsec);
				}
			}
			else
				rv = 0;

			break;
		}

		/* stat30 struct: __stat30 is STD 387/388/389 on NetBSD 3.0-5.x (the
		 * number a real 5.x binary calls) and COMPAT_30 278/279/280 on 6.0+
		 * (kept for old binaries) -- same 100-byte layout, so both reach here. */
		case 278: case 387: { /* stat(path, buf) -> stat30 */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (stat(hostpath(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb30(sysarg(argbase, 1), &st);

			break;
		}

		case 279: case 388: { /* fstat(fd, buf) -> stat30 */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb30(sysarg(argbase, 1), &st);

			break;
		}

		case 280: case 389: { /* lstat(path, buf) -> stat30 */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (lstat(hostpath_nf(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb30(sysarg(argbase, 1), &st);

			break;
		}

		case 439: { /* __stat50(path, buf) */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (stat(hostpath(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 1), &st);

			break;
		}

		case 440: { /* __fstat50(fd, buf) */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 1), &st);

			break;
		}

		case 441: { /* __lstat50(path, buf) */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (lstat(hostpath_nf(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 1), &st);

			break;
		}

		case 390: { /* __getdents30(fd, buf, count) -- modern NetBSD dirent:
				* d_fileno u64 @0, d_reclen u16 @8, d_namlen u16 @10,
				* d_type u8 @12, name @13; reclen = (13+len+1+7)&~7
				*/
			int fd = (int)sysarg(argbase, 0);
			uint32_t gbuf = sysarg(argbase, 1), cnt = sysarg(argbase, 2);
			char hb[4096];
			long n, off;
			uint32_t out = 0;
			long long resume = -1;
			off_t before;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			before = lseek(fd, 0, SEEK_CUR);
			n = syscall(SYS_getdents64, fd, hb, sizeof hb);

			if (n < 0) {
				e = errno;
				break;
			}

			for (off = 0; off < n;) {
				uint64_t ino;
				int64_t doff;
				uint16_t hrl;
				unsigned char typ;
				char *nm;
				uint32_t nlen, rl, z;

				memcpy(&ino, hb + off, 8);
				memcpy(&doff, hb + off + 8, 8);
				memcpy(&hrl, hb + off + 16, 2);
				typ = hb[off + 18];
				nm = hb + off + 19;
				nlen = strlen(nm);
				rl = (13u + nlen + 1 + 7u) & ~7u;

				if (out + rl > cnt) { /* push unconsumed entries back to the kernel */
					lseek(fd, resume >= 0 ? (off_t)resume : before, SEEK_SET);

					if (out == 0)
						e = EINVAL;

					break;
				}

				w32(gbuf + out + 0, (uint32_t)ino);
				w32(gbuf + out + 4, (uint32_t)(ino >> 32));
				w16(gbuf + out + 8, (uint16_t)rl);
				w16(gbuf + out + 10, (uint16_t)nlen);
				wb(gbuf + out + 12, typ);
				guest_write(gbuf + out + 13, nm, nlen + 1);

				for (z = out + 13 + nlen + 1; z < out + rl; z++)
					wb(gbuf + z, 0);

				out += rl;
				resume = doff;
				off += hrl;
			}

			rv = out;
			break;
		}

		case 449: { /* __wait450(pid, status, options, rusage) */
			int pid, opts, st;
			uint32_t stp, rup;
			pid_t r;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			pid = (int)sysarg(argbase, 0);
			stp = sysarg(argbase, 1);
			opts = (int)sysarg(argbase, 2) & (WNOHANG | WUNTRACED);
			rup = sysarg(argbase, 3);

			if (Gptrace) {
				int rp, rc = pt_wait(pid, &st, opts, &rp);

				if (rc == -1) {
					e = EINTR;
					break;
				}

				if (rc == -2) {
					e = ECHILD;
					break;
				}

				if (rc == 1) {
					if (stp)
						w32(stp, rp ? wait_status_42(st) : 0);

					if (rup) {
						char z[80];

						memset(z, 0, sizeof z);
						guest_write(rup, z, sizeof z);
					}

					rv = rp;
					break;
				}
			}

			r = blk_waitpid(pid, &st, opts);

			if (r < 0) {
				e = errno;
				break;
			}

			if (stp)
				w32(stp, r ? wait_status_42(st) : 0);

			if (rup) {
				char z[80];

				memset(z, 0, sizeof z);
				guest_write(rup, z, sizeof z);
			} /* rusage50: 2 tv + 14 longs */

			rv = r;
			break;
		}

		case 293: { /* __sigprocmask14(how, set, oset) -- sigset_t = 4 words, we use word 0 */
			int how;
			uint32_t us, uo, old = Gsigmask;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			how = (int)sysarg(argbase, 0);
			us = sysarg(argbase, 1);
			uo = sysarg(argbase, 2);

			if (uo) {
				w32(uo, old);
				w32(uo + 4, 0);
				w32(uo + 8, 0);
				w32(uo + 12, 0);
			}

			if (us) {
				uint32_t m = r32(us);

				if (how == 1)
					Gsigmask |= m; /* SIG_BLOCK */
				else if (how == 2)
					Gsigmask &= ~m; /* SIG_UNBLOCK */
				else if (how == 3)
					Gsigmask = m; /* SIG_SETMASK */
				else {
					e = EINVAL;
					break;
				}

				Gsigmask &= ~(sigbit(9) | sigbit(17));
			} /* KILL/STOP unblockable */

			sync_tty_sigs(); /* a (un)blocked tty stop signal flips host disposition */
			SigRaised = 1;
			rv = 0;
			break;
		}

		case 294: { /* __sigsuspend14(set) -- like sigpause with the new sigset */
			uint32_t sp = sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			sig_suspend(sp ? r32(sp) : 0);
			SigRaised = 1;
			e = EINTR;
			break;
		}

		case 340: { /* __sigaction_sigtramp(sig, nsa, osa, tramp, vers)
				* struct sigaction: handler@0, sigset_t mask@4 (16 bytes), flags@20.
				* A vers-3 trampoline (libc __sigtramp_siginfo_3, the only vers
				* NetBSD 10/vax libc registers) switches delivery to the NATIVE
				* siginfo/ucontext frame; otherwise the synthetic path serves.
				*/
			int s;
			uint32_t nsa, osa, tramp, vers;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			s = (int)sysarg(argbase, 0);
			nsa = sysarg(argbase, 1);
			osa = sysarg(argbase, 2);
			tramp = sysarg(argbase, 3);
			vers = sysarg(argbase, 4);

			if (s < 1 || s > 31) {
				e = EINVAL;
				break;
			}

			if (osa) {
				w32(osa + 0, Gsig[s]);
				w32(osa + 4, Gsig_mask[s]);
				w32(osa + 8, 0);
				w32(osa + 12, 0);
				w32(osa + 16, 0);
				w32(osa + 20, Gsig_flags[s]);
			}

			if (nsa) {
				Gsig[s] = r32(nsa + 0);
				Gsig_mask[s] = r32(nsa + 4);
				Gsig_reliable[s] = 1;
				Gsig_flags[s] = r32(nsa + 20);	       /* sa_flags: RESTART/RESETHAND/NODEFER */
				Gsig_onstack[s] = (Gsig_flags[s] & 1); /* SA_ONSTACK */
				NbTramp[s] = (vers == 3 && Gsig[s] > 1) ? tramp : 0;
				sync_sigign(s);
			}

			if (TraceSys)
				fprintf(stderr, " [sig %d h=0x%08x fl=0x%x tramp=0x%08x v%u]",
					s, nsa ? Gsig[s] : 0xffffffffu, nsa ? Gsig_flags[s] : 0, tramp, vers);

			rv = 0;
			break;
		}

		case 308: { /* setcontext(ucp) -- the return half of native delivery: the
				* trampoline re-enters the kernel here after the handler, and
				* the whole CPU/mask/sigstack state comes from guest memory.
				*/
			uint32_t ucp = sysarg(argbase, 0), fl;
			int k;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!ucp) {
				e = EINVAL;
				break;
			}

			fl = r32(ucp + 0);

			if (fl & 0x04) { /* _UC_CPU */
				for (k = 0; k < 12; k++)
					R[k] = r32(ucp + 36 + 4 * k);

				R[AP] = r32(ucp + 36 + 48);
				R[FP] = r32(ucp + 36 + 52);
				R[SP] = r32(ucp + 36 + 56);
				R[PC] = r32(ucp + 36 + 60);
				unpack_ps(r32(ucp + 36 + 64));
			}

			if (fl & 0x01)
				Gsigmask = r32(ucp + 8) & ~(sigbit(9) | sigbit(17)); /* _UC_SIGMASK */

			if (fl & 0x00010000)
				Gonstack = 1; /* _UC_SETSTACK */

			if (fl & 0x00020000)
				Gonstack = 0; /* _UC_CLRSTACK */

			SigRaised = 1;	      /* mask change may free a pending signal */

			if (TraceSys)
				fprintf(stderr, " -> setcontext pc=0x%08x\n", R[PC]);

			return;
		} /* context fully replaced -- no syscall_ret */

		case 307: { /* getcontext(ucp) -- resuming the stored context re-returns
				* from getcontext with r0=0 (stored, not live)
				*/
			uint32_t ucp = sysarg(argbase, 0);
			int k;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			w32(ucp + 0, 0x01 | 0x02 | 0x04); /* _UC_SIGMASK|_UC_STACK|_UC_CPU */
			w32(ucp + 4, 0);
			w32(ucp + 8, Gsigmask);
			w32(ucp + 12, 0);
			w32(ucp + 16, 0);
			w32(ucp + 20, 0);
			w32(ucp + 24, AltBase); /* uc_stack {ss_sp, ss_size, ss_flags} */
			w32(ucp + 28, AltSize);
			w32(ucp + 32, (AltBase ? 0 : 4) | (Gonstack ? 1 : 0));
			w32(ucp + 36 + 0, 0);	      /* r0: success on resume */

			for (k = 1; k < 12; k++)
				w32(ucp + 36 + 4 * k, R[k]);

			w32(ucp + 36 + 48, R[AP]);
			w32(ucp + 36 + 52, R[FP]);
			w32(ucp + 36 + 56, R[SP]);
			w32(ucp + 36 + 60, R[PC]);
			w32(ucp + 36 + 64, pack_ps());
			rv = 0;
			break;
		}

		case 453: { /* pipe2(fildes[2], flags) -- NetBSD O_NONBLOCK=4, O_CLOEXEC=0x400000 */
			int hf = 0, fds[2];
			uint32_t gp, gfl;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gp = sysarg(argbase, 0);
			gfl = sysarg(argbase, 1);

			if (gfl & 4)
				hf |= O_NONBLOCK;

			if (gfl & 0x400000)
				hf |= O_CLOEXEC;

			if (pipe2(fds, hf) < 0) {
				e = errno;
				break;
			}

			w32(gp, fds[0]);
			w32(gp + 4, fds[1]);
			rv = 0;
			break;
		}

		case 209: { /* poll(fds, nfds, timeout) -- struct pollfd and event bits match */
			uint32_t gp = sysarg(argbase, 0), nf = sysarg(argbase, 1), i;
			int tmo = (int)(int32_t)sysarg(argbase, 2);
			struct pollfd *pf;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (nf > 256) {
				e = EINVAL;
				break;
			}

			pf = gbuf_n(nf, sizeof *pf);

			if (!pf) {
				e = ENOMEM;
				break;
			}

			for (i = 0; i < nf; i++) {
				pf[i].fd = (int32_t)r32(gp + i * 8);
				pf[i].events = r16(gp + i * 8 + 4);
				pf[i].revents = 0;
			}

			gil_block_enter(); /* drop the GIL so siblings run while we block */
			rv = poll(pf, nf, tmo);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0)

				for (i = 0; i < nf; i++)
					w16(gp + i * 8 + 6, pf[i].revents);

			free(pf);
			break;
		}

		case 25: /* geteuid [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = Guid;
			break;

		case 181: /* setgid  -- accept (guest identity model; see 11-threat-model) */
		case 182: /* setegid -- accept */
		case 183: /* seteuid -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 194: { /* getrlimit(res, rlp) -- NetBSD rlim_t is 64-bit: 2 x u64.
				* Resource-specific for the ones libc/libpthread actually read:
				* RLIMIT_STACK(3) must be a sane FINITE size or libpthread's
				* main-thread stack sizing rejects it ("Stacksize limit too
				* low"); RLIMIT_NOFILE(8) bounds fd scans.  Others: infinity.
				*/
			int res = (int)sysarg(argbase, 0);
			uint32_t rlp = sysarg(argbase, 1);
			uint32_t cl = 0xffffffff, ch = 0x7fffffff, ml = 0xffffffff, mh = 0x7fffffff;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (res == 3) {
				cl = 8u << 20;
				ch = 0;
				ml = 64u << 20;
				mh = 0;
			} /* stack 8M/64M */
			else if (res == 8) {
				cl = 1024;
				ch = 0;
				ml = 1024;
				mh = 0;
			} /* NOFILE */

			if (rlp) {
				w32(rlp + 0, cl);
				w32(rlp + 4, ch);
				w32(rlp + 8, ml);
				w32(rlp + 12, mh);
			}

			rv = 0;
			break;
		}
		case 195: /* setrlimit -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 485: { /* __fstatvfs190(fd, buf, flags) -- opendir() gates on this
				* (MNT_UNION / NFS detection); real host data, presented as ffs
				*/
			uint32_t bp = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (bp)
				e = put_guest_statvfs(bp, 0, (int)sysarg(argbase, 0));

			break;
		}

		case 484: { /* __statvfs190(path, buf, flags) */
			uint32_t bp = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (bp)
				e = put_guest_statvfs(bp, hostpath(sysarg(argbase, 0)), -1);

			break;
		}

		case 483: { /* __getvfsstat90(buf, bufsize, flags) -> number of mounts.
				* The guest sees exactly one mounted filesystem: its root.
				*/
			uint32_t bp = sysarg(argbase, 0), bs = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!bp) {
				rv = 1;
				break;
			} /* NULL: just the count */

			if (bs < NB_STATVFS_SZ) {
				rv = 0;
				break;
			} /* no room for any entry */

			e = put_guest_statvfs(bp, Root ? Root : "/", -1);

			if (!e)
				rv = 1;

			break;
		}

		case NBSYS_COMPAT:
			/* A NetBSD compat_* stub whose number the BSD/SysV switch uses for
			 * something unrelated (see the Knetbsd remap above).  ENOSYS is the
			 * honest answer and keeps the wrong handler from running. */
			fprintf(stderr, "apsim: NetBSD compat syscall %u unimplemented -> ENOSYS (pc=0x%08x)\n",
				ocode, R[PC]);
			e = ENOSYS;
			break;

		/* ---- 4.4BSD calls whose numbers the earlier lineage reuses ---- *
		 * Reached only through the K44 remap above, so nothing here can be
		 * hit by a 4.3 or SysV binary that happens to call the same number.
		 * Argument counts are syscalls.master's.
		 */

		case B44(46): { /* sigaction(sig, act, oact) -- 3 args.
				 * struct sigaction is {handler, sigset_t mask, int
				 * flags}: the same three words in the same order as
				 * 4.3's struct sigvec, and SA_ONSTACK/SA_RESTART are
				 * bit 0 and bit 1 exactly as SV_ONSTACK/SV_INTERRUPT
				 * were.  So this is 108's body, and a signal
				 * installed through it is reliable -- which is the
				 * whole point of sigaction over signal(3).
				 */
			int sig = sysarg(argbase, 0);
			uint32_t act = sysarg(argbase, 1), oact = sysarg(argbase, 2);

			if (sig < 1 || sig >= 32) {
				e = EINVAL;
				break;
			}

			if (oact) {
				w32(oact + 0, Gsig[sig]);
				w32(oact + 4, Gsig_mask[sig]);
				w32(oact + 8, (Gsig_onstack[sig] ? 0x0001 : 0)
						      | (Gsig_flags[sig] == 2 ? 0x0002 : 0));
			}

			if (act) {
				uint32_t fl = r32(act + 8);

				Gsig[sig] = r32(act + 0);
				Gsig_mask[sig] = r32(act + 4);
				Gsig_reliable[sig] = 1;
				Gsig_onstack[sig] = (fl & 0x0001); /* SA_ONSTACK */
				Gsig_flags[sig] = (fl & 0x0002) ? 2 : 0; /* SA_RESTART --
									  * note the sense
									  * is inverted from
									  * sigvec's
									  * SV_INTERRUPT */
				sync_sigign(sig);
			}

			rv = 0;
			break;
		}

		case B44(48): { /* sigprocmask(how, mask) -> old mask.  Both arguments
				 * are by value; libc does the pointer work.
				 */
			uint32_t old = Gsigmask, m = sysarg(argbase, 1);

			switch ((int)sysarg(argbase, 0)) {
				case 1: Gsigmask |= m; break;  /* SIG_BLOCK   */
				case 2: Gsigmask &= ~m; break; /* SIG_UNBLOCK */
				case 3: Gsigmask = m; break;   /* SIG_SETMASK */
				default: e = EINVAL; break;
			}

			if (!e) {
				rv = old;
				SigRaised = 1; /* unblocking may make one deliverable */
				sync_tty_sigs();
			}

			break;
		}

		case B44(52): { /* sigpending() -> mask, no arguments */
			uint32_t m = 0;
			int i;

			for (i = 1; i < 32; i++) {
				if (Pending[i])
					m |= sigbit(i);
			}

			rv = m & Gsigmask; /* "pending" means raised AND blocked */
			break;
		}

		case B44(111): /* sigsuspend(mask) -- by value; always returns EINTR */
			sig_suspend(sysarg(argbase, 0));
			e = EINTR;
			break;

		case B44(53): { /* sigaltstack(nss, oss): struct sigaltstack is
				 * {ss_sp, ss_size, ss_flags} where 4.3's sigstack
				 * was {ss_sp, ss_onstack}.  apsim tracks only
				 * whether a handler runs on the alternate stack,
				 * per signal, so the stack itself is accepted and
				 * remembered but never switched to -- the same
				 * treatment case 112 gives sigstack.
				 */
			uint32_t nss = sysarg(argbase, 0), oss = sysarg(argbase, 1);

			if (oss) {
				w32(oss + 0, AltSp);
				w32(oss + 4, AltSize);
				w32(oss + 8, Gonstack ? 0x0001 : 0); /* SS_ONSTACK */
			}

			if (nss) {
				AltBase = r32(nss + 0);
				AltSize = r32(nss + 4);
				AltSp = AltBase + AltSize; /* 4.4 names the base and a
							    * size where sigstack named
							    * the pointer */
			}

			rv = 0;
			break;
		}

		case B44(13): /* fchdir(fd) */
			if (fchdir((int)sysarg(argbase, 0)) < 0)
				e = errno;

			break;

		case B44(34): /* chflags(path, flags) */
		case B44(35): /* fchflags(fd, flags) -- no host equivalent worth
			       * forwarding; the guest's flags are accepted and
			       * dropped, and stat reports st_flags == 0, which is
			       * self-consistent.  Failing instead would stop
			       * install(1) and mtree(8) dead on a normal file.
			       */
			rv = 0;
			break;

		case B44(7): { /* wait4(pid, status, options, rusage) -- 4.4 gave
				* wait4 a number of its own, where 4.1's 7 was
				* wait() and told wait3 apart by condition codes.
				*/
			int st = 0;
			pid_t wp = (pid_t)(int32_t)sysarg(argbase, 0);
			uint32_t sp = sysarg(argbase, 1), ru = sysarg(argbase, 3);
			pid_t got = blk_waitpid(wp, &st, (int)sysarg(argbase, 2)
							 & (WNOHANG | WUNTRACED));

			if (got < 0) {
				e = errno;
				break;
			}

			if (sp && got)
				w32(sp, (uint32_t)wait_status_42(st));

			if (ru) {
				char z[72];

				memset(z, 0, sizeof z);
				guest_write(ru, z, sizeof z);
			} /* rusage: zeroed, as case 84 does */

			rv = got;
			break;
		}

		case B44(157):	/* statfs(path, buf)  */
		case B44(158): { /* fstatfs(fd, buf)   */
			struct statvfs sv;
			int ok;

			if (code == B44(157))
				ok = statvfs(hostpath(sysarg(argbase, 0)), &sv) == 0;
			else
				ok = fstatvfs((int)sysarg(argbase, 0), &sv) == 0;

			if (!ok) {
				e = errno;
				break;
			}

			put_guest_statfs44(sysarg(argbase, 1), &sv);
			break;
		}

		case B44(56): /* revoke(path) -- force all opens of a terminal shut.
			       * apsim has no shared terminal state to revoke, so
			       * there is nothing to do and nothing to report; the
			       * caller (login, init) proceeds correctly on 0.
			       */
			rv = 0;
			break;

		case B44(65): /* msync(addr, len) -- apsim's mmap serves private
			       * pages that were never file-backed, so they are
			       * already coherent with everything that can observe
			       * them.
			       */
			rv = 0;
			break;

		case B44(63):  /* getkerninfo -- 4.3-Reno's sysctl precursor  */
		case B44(160): /* async_daemon -- the NFS block-I/O daemon    */
		case B44(45):  /* ktrace   -- kernel trace facility */
		case B44(148): /* quotactl -- disk quotas          */
		case B44(155): /* nfssvc   -- NFS server           */
		case B44(161): /* getfh    -- NFS file handle      */
		case B44(171): /* shmsys under Lite2, which does not define it */
			e = ENOSYS;
			break;

		case NBSYS(49): { /* __getlogin(namebuf, namelen) -- NetBSD 49 */
			uint32_t lbuf = sysarg(argbase, 0), llen = sysarg(argbase, 1);
			const char *ln = guest_login();
			char login[GLOGIN_MAX];
			size_t k = strlen(ln);

			if (k > sizeof login - 1)
				k = sizeof login - 1;

			memset(login, 0, sizeof login);
			memcpy(login, ln, k);

			if (llen > sizeof login)
				llen = sizeof login; /* the kernel clamps to s_login's size */

			if (lbuf && llen)
				guest_write(lbuf, login, llen); /* NUL-padded, as copyout of s_login */

			rv = 0;
			break;
		}

		case 50: { /* __setlogin(namebuf) -- NetBSD 50 (unused by the a.out lineage) */
			const char *s;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			s = gstr(sysarg(argbase, 0));

			if (strlen(s) >= GLOGIN_MAX) { /* NetBSD maps ENAMETOOLONG to EINVAL */
				e = EINVAL;
				break;
			}

			memset(Glogin, 0, sizeof Glogin);
			memcpy(Glogin, s, strlen(s));
			Glogin_set = 1;
			rv = 0;
			break;
		}

		case 91: { /* getrandom(buf, buflen, flags) -- NetBSD 91.  The GRND_* bits
			    * (NONBLOCK 1, RANDOM 2, INSECURE 4) match the host's, so the
			    * flag word passes through unchanged. */
			uint32_t gb = sysarg(argbase, 0), n = sysarg(argbase, 1), fl = sysarg(argbase, 2);
			unsigned char *t;
			ssize_t got;

			if (!Knetbsd) {
				/* 91 is getdopt everywhere else -- a descriptor-
				 * options interface 4.3 reserved and never wrote.
				 * Its kernel function is an empty body, so the
				 * real system returns success and changes nothing.
				 */
				rv = 0;
				break;
			}

			if (!n) {
				rv = 0;
				break;
			}

			t = gbuf_n(n, 1); /* bounded: the length is guest-controlled */

			if (!t) {
				e = EINVAL;
				break;
			}

			got = getrandom(t, n, fl);

			if (got < 0)
				e = errno;
			else {
				if (got > 0)
					guest_write(gb, t, (size_t)got);

				rv = got;
			}

			free(t);
			break;
		}

		case 200: { /* truncate(path, PAD, off_t length) -- NetBSD 64-bit length */
			int64_t len;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			len = sq64_arg(argbase, 2);

			if (truncate(hostpath(sysarg(argbase, 0)), (off_t)len) < 0)
				e = errno;

			break;
		}

		case 201: { /* ftruncate(fd, PAD, off_t length) -- NetBSD 64-bit length */
			int64_t len;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			len = sq64_arg(argbase, 2);

			if (ftruncate((int)sysarg(argbase, 0), (off_t)len) < 0)
				e = errno;

			break;
		}

		case 199: { /* lseek(fd, pad, off_t offset, whence) -- 64-bit off_t;
				* returns the new offset in r0(lo)/r1(hi).  4.4 is
				* where this shape and this number began; NetBSD
				* inherited both.
				*/
			int fd, wh;
			int64_t off;
			off_t r;

			if (!Kvm) {
				e = EINVAL;
				break;
			}

			fd = (int)sysarg(argbase, 0);
			off = (int64_t)(((uint64_t)sysarg(argbase, 3) << 32) | sysarg(argbase, 2));
			wh = (int)sysarg(argbase, 4);
			r = lseek(fd, (off_t)off, wh);

			if (r < 0) {
				e = errno;
				break;
			}

			rv = (uint32_t)r;
			rv2 = (uint32_t)((uint64_t)r >> 32);
			break;
		}

		case 274: /* lchmod(path, mode) -- Linux has no lchmod; chmod unless symlink */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			struct stat lst;
			char *p = hostpath_nf(sysarg(argbase, 0));

			if (lstat(p, &lst) == 0 && S_ISLNK(lst.st_mode)) {
				rv = 0;
				break;
			} /* modes on symlinks: no-op */

			if (chmod(p, sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 275: /* lchown(path, uid, gid) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (lchown(hostpath_nf(sysarg(argbase, 0)), (uid_t)sysarg(argbase, 1), (gid_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 423:   /* __futimes50(fd, tv[2]) -- timeval50 {time_t64, usec32} = 12 bytes */
		case 424: { /* __lutimes50(path, tv[2]) */
			uint32_t tp = sysarg(argbase, 1);
			struct timeval tv[2], *tvp = 0;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = (int32_t)r32(tp + 8);
				tv[1].tv_sec = (int32_t)r32(tp + 12);
				tv[1].tv_usec = (int32_t)r32(tp + 20);
				tvp = tv;
			}

			if (code == 423) {
				if (futimes((int)sysarg(argbase, 0), tvp) < 0)
					e = errno;
			}
			else {
				if (lutimes(hostpath_nf(sysarg(argbase, 0)), tvp) < 0)
					e = errno;
			}

			break;
		}

		case 420: { /* __utimes50(path, tv[2]) */
			uint32_t tp = sysarg(argbase, 1);
			struct timeval tv[2], *tvp = 0;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = (int32_t)r32(tp + 8);
				tv[1].tv_sec = (int32_t)r32(tp + 12);
				tv[1].tv_usec = (int32_t)r32(tp + 20);
				tvp = tv;
			}

			if (utimes(hostpath(sysarg(argbase, 0)), tvp) < 0)
				e = errno;

			break;
		}

		case 173: { /* pread(fd, buf, nbyte, pad, off_t off) -- db(3) reads pwd.db this way */
			uint32_t gb = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *t;
			long got;
			off_t off;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			off = (off_t)(((uint64_t)sysarg(argbase, 5) << 32) | sysarg(argbase, 4));

			if (n > 0x100000) {
				e = EINVAL;
				break;
			}

			t = gbuf(n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			gil_block_enter(); /* pread can block */
			got = pread((int)sysarg(argbase, 0), t, n, off);

			if (got < 0)
				e = errno;

			gil_block_leave();

			if (got >= 0) {
				guest_write(gb, t, got);
				rv = got;
			}

			free(t);
			break;
		}

		case 174: { /* pwrite(fd, buf, nbyte, pad, off_t off) */
			uint32_t gb = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *t;
			long got;
			off_t off;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			off = (off_t)(((uint64_t)sysarg(argbase, 5) << 32) | sysarg(argbase, 4));

			if (n > 0x100000) {
				e = EINVAL;
				break;
			}

			t = gbuf(n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			guest_read(gb, t, n);
			gil_block_enter(); /* pwrite can block */
			got = pwrite((int)sysarg(argbase, 0), t, n, off);

			if (got < 0)
				e = errno;

			gil_block_leave();

			if (got >= 0)
				rv = got;

			free(t);
			break;
		}

		case 191:   /* pathconf(path, name) */
		case 192:   /* fpathconf(fd, name) */
		case 499: { /* lpathconf(path, name) -- ls -l probes _PC_ACL_EXTENDED */
			int name = (int)sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			switch (name) {
				case 1:
					rv = 32767;
					break; /* _PC_LINK_MAX */
				case 2:
					rv = 255;
					break; /* _PC_MAX_CANON */
				case 3:
					rv = 255;
					break; /* _PC_MAX_INPUT */
				case 4:
					rv = 255;
					break; /* _PC_NAME_MAX */
				case 5:
					rv = 1024;
					break; /* _PC_PATH_MAX */
				case 6:
					rv = 512;
					break; /* _PC_PIPE_BUF */
				case 7:
					rv = 1;
					break; /* _PC_CHOWN_RESTRICTED */
				case 8:
					rv = 1;
					break; /* _PC_NO_TRUNC */
				case 9:
					rv = 0xff;
					break; /* _PC_VDISABLE */
				case 11:
					rv = 32;
					break; /* _PC_FILESIZEBITS */
				case 12:
					rv = 1024;
					break; /* _PC_SYMLINK_MAX */
				default:
					rv = 0;
					break; /* ACL_EXTENDED etc: no */
			}

			break;
		}

		case 445: { /* __getrusage50(who, rusage) -- zero-filled: 2 x timeval50
				* {time_t64, suseconds32} + 14 longs = 80 bytes
				*/
			uint32_t rp = sysarg(argbase, 1);
			char z[80];

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			memset(z, 0, sizeof z);

			if (rp)
				guest_write(rp, z, sizeof z);

			rv = 0;
			break;
		}

		case 281: { /* __sigaltstack14(ss, oss) -- stack_t {ss_sp, ss_size,
				* ss_flags} at +0/+4/+8 (sys/sigtypes.h).
				*
				* The query half used to report the DERIVED top as
				* ss_sp and a fabricated 0x4000 as ss_size, so the
				* ordinary save-and-restore idiom
				*	sigaltstack(&new, &old); ...; sigaltstack(&old, 0);
				* did not restore anything -- it set the stack to
				* (base+size)+0x4000, drifting further every round.
				* And ss_flags never reported SS_ONSTACK, so a
				* handler could not find out it was running on the
				* alternate stack, which is the one question the
				* query form exists to answer.
				*/
			uint32_t ss = sysarg(argbase, 0), oss = sysarg(argbase, 1);
			uint32_t obase = AltBase, osize = AltSize;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (ss) {
				uint32_t sp = r32(ss + 0), sz = r32(ss + 4), fl = r32(ss + 8);

				/* Changing the stack out from under a handler that
				 * is standing on it would pull the rug out; the
				 * architecture of the call is to refuse. */
				if (Gonstack) {
					e = EPERM;
					break;
				}

				if (fl & ~4u) { /* only SS_DISABLE may be set */
					e = EINVAL;
					break;
				}

				if (fl & 4) { /* SS_DISABLE */
					AltSp = AltBase = AltSize = 0;
				}
				else {
					if (sz < 8192) { /* MINSIGSTKSZ */
						e = ENOMEM;
						break;
					}

					AltBase = sp;
					AltSize = sz;
					AltSp = sp + sz; /* the stack grows down */
				}
			}

			/* oss is filled from the state as it was BEFORE this call,
			 * so a single call that both sets and queries reports the
			 * stack being replaced rather than the replacement. */
			if (oss) {
				w32(oss + 0, obase);
				w32(oss + 4, osize);
				w32(oss + 8, (obase ? 0 : 4) | (Gonstack ? 1 : 0));
			} /* SS_DISABLE 4, SS_ONSTACK 1 */

			rv = 0;
			break;
		}

		case 343: /* rasctl(addr, len, op) -- restartable atomic sequences.
			* libc registers RAS windows to build atomic ops on CPUs
			* without them; with one LWP per guest process, registration
			* as a no-op preserves the semantics.
			*/

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 394: { /* __socket30(domain, type, protocol) */
			int hdom, htype;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!Gnet) {
				e = EAFNOSUPPORT;
				break;
			}

			if (sock_g2h(sysarg(argbase, 0), sysarg(argbase, 1), &hdom, &htype, &e) < 0)
				break;

			rv = socket(hdom, htype, sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;
		}

		case 296: { /* __getcwd(buf, len) */
			char hc[1024];
			uint32_t gb, gl, l;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gb = sysarg(argbase, 0);
			gl = sysarg(argbase, 1);

			if (!getcwd(hc, sizeof hc)) {
				e = errno;
				break;
			}

			if (Root && strncmp(hc, Root, strlen(Root)) == 0) { /* present the guest view */
				char *rp = hc + strlen(Root);

				memmove(hc, *rp ? rp : "/", strlen(*rp ? rp : "/") + 1);
			}

			l = strlen(hc) + 1;

			if (l > gl) {
				e = ERANGE;
				break;
			}

			guest_write(gb, hc, l);
			rv = 0;
			break;
		}
		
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
