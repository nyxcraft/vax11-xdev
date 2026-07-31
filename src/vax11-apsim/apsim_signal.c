#include "apsim.h"

/* apsim_signal.c -- despite the historical banner this file once carried, it
 * owns four subsystems, banner-delimited below:
 *   1. guest identity + address-space globals (Root, Brk, Guid/Ggid credentials)
 *   2. signal delivery -- both ABIs, the host-signal catcher + self-pipe,
 *      sigcontext/sigreturn, and the NetBSD native signal trampolines
 *   3. ptrace -- the opt-in cooperative debug channel (tracee and tracer sides)
 *   4. LWP scheduling -- one real host thread per guest LWP behind the GIL
 * The chmk syscall dispatcher itself lives in apsim_syscall.c, not here.
 */

/* ---- guest identity + address-space globals ---------------------------- */

const char *Root;	/* guest root dir (APSIM_ROOT) */
uint32_t Brk;		/* current guest program break */
uint32_t Gsig[32];	/* guest signal handlers (recorded) */
int Guid = 1, Ggid = 1; /* guest credentials (APSIM_UID/GID); map_uid/map_gid live in apsim_io.c */

/* ---- signal delivery (4.1 one-shot ssig + 4.2 reliable sigvec) --------- *
 * Gsig[s] is the guest's disposition for guest signal s: 0=SIG_DFL, 1=SIG_IGN,
 * else the handler address.  Gsig_reliable[s] distinguishes the two ABIs:
 *   - ssig (4.1): handler(sig, code, pc), one-shot (disposition reverts to
 *     SIG_DFL on delivery), no masking.
 *   - sigvec (4.2): handler(sig, code, scp) where scp -> a struct sigcontext
 *     we build on the guest stack; the handler stays installed, and the signal
 *     (plus sv_mask) is blocked while it runs.  On return the mask is restored
 *     and, for the reliable path, the (possibly handler-edited) sigcontext is
 *     honored -- so sigreturn(2) and handlers that adjust sc_pc/sc_sp work.
 *
 * A host catcher (on_host_signal) records async signals in Pending[]; the main
 * loop delivers between instructions, replicating sendsig(): call the handler
 * on the guest stack via the CPU call convention with a sentinel return PC, so
 * a plain `ret` (the kernel trampoline's job on real BSD) lands back in us.
 *
 * 4.xBSD VAX and Linux signal numbers agree for most of 1-15 but differ at
 * 7 (BSD EMT vs Linux SIGBUS), 10 (BSD BUS vs Linux SIGUSR1) and 12 (BSD SYS
 * vs Linux SIGSYS=31), so both directions translate explicitly.
 */


int Gsig_reliable[32];		    /* 1 = installed via sigvec (4.2 reliable) */
uint32_t Gsig_mask[32];		    /* sv_mask: extra signals blocked in the handler */
uint32_t Gsig_flags[32];	    /* per-signal flags, NetBSD sa_flags encoding:
				     * SA_RESTART=2 SA_RESETHAND=4 SA_NODEFER=0x10.
				     * sigvec's SV_INTERRUPT (also bit 2, inverse
				     * sense) is translated at the install site.
				     */

_Thread_local uint32_t ChmkPC;	    /* start address of the executing chmk: backing
				     * the PC up to it re-issues the syscall (the
				     * kernel's ERESTART)
				     */

uint32_t NbTramp[32];		    /* NetBSD per-signal trampoline (__sigaction_sigtramp
				     * vers 3): nonzero = deliver via the NATIVE frame
				     */

int ForceNetbsd;		    /* VAX11_UNIVERSE=netbsd: keep NetBSD ABI for an a.out */
_Thread_local uint32_t Gsigmask;	    /* current LWP blocked-signal mask (per-thread) */
_Thread_local int Gonstack;		    /* nonzero while running on the signal stack */
_Thread_local uint32_t AltSp;	    /* signal stack pointer (sigstack ss_sp), 0 = none */
/* sigaltstack(2) is defined in terms of the BASE and the SIZE, and its query
 * form has to give back exactly what was set -- a program that saves the old
 * stack and later restores it is the normal use, and it must be idempotent.
 * Only the delivery path wants the derived top (base+size, since the stack
 * grows down), so keep both rather than reconstructing either. */
_Thread_local uint32_t AltBase;
_Thread_local uint32_t AltSize;
int Gsig_onstack[32];		    /* per-signal SV_ONSTACK: run this handler on AltSp */
_Atomic sig_atomic_t Pending[32];  /* per-signal pending flags (set by catcher) */
_Atomic sig_atomic_t SigRaised;	   /* cheap "something may be deliverable" gate */
static int SigPipe[2] = {-1, -1};   /* self-pipe: the async catcher writes each
				     * signal's siginfo body here; deliver_one/trace_stop
				     * drain it synchronously (under the GIL), so the
				     * multi-field GSI[] slot is never written from
				     * async-handler context and cannot be torn by a
				     * concurrent reader on another LWP thread. */
int Gptrace;			    /* APSIM_PTRACE: ptrace debug channel enabled */
int Traced;			    /* this process is a tracee (parks on trace events) */
int Nlwp;			    /* live LWP count (shared, under the GIL) */
void exec(void);		    /* the interpreter loop (apsim_core.c) */
void gil_block_enter(void);	    /* GIL drop/re-take around a blocking host call */
void gil_block_leave(void);
int sig_deliverable_here(void); /* a signal is pending+unblocked on this LWP */
int LwpDbg;			/* APSIM_LWPDBG: trace LWP/fork/ptrace lifecycle */

#define LDBG(...)                                                        \
	do {                                                             \
		if (LwpDbg) {                                            \
			fprintf(stderr, "[lwp pid=%d] ", (int)getpid()); \
			fprintf(stderr, __VA_ARGS__);                    \
		}                                                        \
	}                                                                \
	while (0)

_Thread_local int TraceStep; /* single-step armed: trap after one instruction */
int PtInjectSig;	/* PT_CONTINUE(sig): deliver once, don't trace-stop */

_Thread_local struct sigsave SigSave[SIG_MAXNEST];
_Thread_local int SigDepth;

void do_call(uint32_t dest, uint32_t arglist, int is_calls, uint32_t argcount);

/* The guest-visible PSL: condition codes plus the four PSW trap enables.  This
 * pair is the single crossing point between apsim's PSW state and guest memory
 * -- sigcontext, ucontext (signal delivery, setcontext/getcontext, the
 * _lwp_create start context) and ptrace's register set all go through it -- so
 * carrying the trap enables here is what makes them survive a signal, a context
 * switch and a debugger's poke, rather than only the condition codes. */

uint32_t
pack_ps(void)
{
	return (CC_C ? 1 : 0) | (CC_V ? 2 : 0) | (CC_Z ? 4 : 0) | (CC_N ? 8 : 0) |
	       (PswTrap & PSW_TRAPS);
}

void
unpack_ps(uint32_t ps)
{
	CC_C = ps & 1;
	CC_V = (ps >> 1) & 1;
	CC_Z = (ps >> 2) & 1;
	CC_N = (ps >> 3) & 1;
	PswTrap = ps & PSW_TRAPS;
}

int
sig_g2h(int g) /* guest (BSD) signal -> Linux host (0=none) */
{
	switch (g) {
		case 1:
			return SIGHUP;
		case 2:
			return SIGINT;
		case 3:
			return SIGQUIT;
		case 4:
			return SIGILL;
		case 5:
			return SIGTRAP;
		case 6:
			return SIGABRT; /* IOT */
		case 7:
			return 0; /* EMT -- no Linux equivalent */
		case 8:
			return SIGFPE;
		case 9:
			return SIGKILL;
		case 10:
			return SIGBUS;
		case 11:
			return SIGSEGV;
		case 12:
			return SIGSYS;
		case 13:
			return SIGPIPE;
		case 14:
			return SIGALRM;
		case 15:
			return SIGTERM;
		case 16:
			return SIGURG;
		case 17:
			return SIGSTOP;
		case 18:
			return SIGTSTP;
		case 19:
			return SIGCONT;
		case 20:
			return SIGCHLD;
		case 21:
			return SIGTTIN;
		case 22:
			return SIGTTOU;
		case 23:
			return SIGIO;
		case 28:
			return SIGWINCH;
		case 24:
			return SIGXCPU;
		case 25:
			return SIGXFSZ;
		case 26:
			return SIGVTALRM;
		case 27:
			return SIGPROF;
		case 29:
			return SIGSTKFLT; /* SIGINFO (^T) has no Linux twin; bridge it
					* through the otherwise-unused SIGSTKFLT so
					* guest-to-guest kill -INFO round-trips
					*/
		case 30:
			return SIGUSR1;
		case 31:
			return SIGUSR2;
		default:
			return 0;
	}
}

static int
sig_h2g(int h) /* Linux host signal -> guest (BSD) (0=not forwarded) */
{
	if (h == SIGHUP)
		return 1;

	if (h == SIGINT)
		return 2;

	if (h == SIGQUIT)
		return 3;

	if (h == SIGILL)
		return 4;

	if (h == SIGTRAP)
		return 5;

	if (h == SIGABRT)
		return 6;

	if (h == SIGFPE)
		return 8;

	if (h == SIGKILL)
		return 9;

	if (h == SIGBUS)
		return 10;

	if (h == SIGSEGV)
		return 11;

	if (h == SIGSYS)
		return 12;

	if (h == SIGPIPE)
		return 13;

	if (h == SIGALRM)
		return 14;

	if (h == SIGTERM)
		return 15;

	if (h == SIGURG)
		return 16;

	if (h == SIGSTOP)
		return 17;

	if (h == SIGTSTP)
		return 18;

	if (h == SIGCONT)
		return 19;

	if (h == SIGCHLD)
		return 20;

	if (h == SIGTTIN)
		return 21;

	if (h == SIGTTOU)
		return 22;

	if (h == SIGIO)
		return 23;

	if (h == SIGWINCH)
		return 28;

	if (h == SIGXCPU)
		return 24;

	if (h == SIGXFSZ)
		return 25;

	if (h == SIGVTALRM)
		return 26;

	if (h == SIGPROF)
		return 27;

	if (h == SIGSTKFLT)
		return 29; /* the SIGINFO bridge */

	if (h == SIGUSR1)
		return 30;

	if (h == SIGUSR2)
		return 31;

	return 0;
}

/* Captured per-signal siginfo, guest numbering/layout: what the NATIVE frame's
 * siginfo_t body is filled from at delivery.  Sources: the host's own siginfo
 * (SA_SIGINFO catcher below), the guest kill self-raise path, and raise_fault.
 * A single slot per signal mirrors the kernel's own non-queued behaviour.
 */

struct gsiginfo GSI[32];

/* One record on the self-pipe: which guest signal, and its siginfo body. */
struct sigrec {
	int32_t g;
	struct gsiginfo gi;
};

/* (Re)create the self-pipe that carries siginfo from the async catcher to the
 * synchronous drain.  Called once at startup, and again in every fork child so
 * a child never shares the parent's pipe (their catchers would otherwise cross
 * signals into one buffer).  The ends are moved off the guest fd space (>=300),
 * CLOEXEC (so they don't leak into an in-process execve), and non-blocking (the
 * catcher must never block; the drain must never block when empty).
 */
void
sig_pipe_init(void)
{
	int p[2], i;
	sigset_t all, old;

	/* Block every signal while the descriptors are torn down and rebuilt, so an
	 * async catcher (on_host_signal) can never observe a half-updated SigPipe[]
	 * -- e.g. write to the old, now-closed (possibly reused) write fd during the
	 * fork child's rebuild.  A catcher only ever runs with signals unblocked,
	 * i.e. when SigPipe[] is consistent: both -1, or both the live pipe. */
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);

	if (SigPipe[0] >= 0)
		close(SigPipe[0]);

	if (SigPipe[1] >= 0)
		close(SigPipe[1]);

	SigPipe[0] = SigPipe[1] = -1;

	if (pipe(p) < 0) {
		pthread_sigmask(SIG_SETMASK, &old, 0);
		return; /* degrade: on_host_signal skips the body write (below) */
	}

	for (i = 0; i < 2; i++) {
		int h = fcntl(p[i], F_DUPFD_CLOEXEC, 300);

		if (h >= 0) {
			close(p[i]);
			p[i] = h;
		} else
			fcntl(p[i], F_SETFD, FD_CLOEXEC); /* keep CLOEXEC even if the
							  * relocation to >=300 failed */

		fcntl(p[i], F_SETFL, fcntl(p[i], F_GETFL, 0) | O_NONBLOCK);
	}

	SigPipe[0] = p[0];
	SigPipe[1] = p[1]; /* write end published last, immutable until the next rebuild */
	pthread_sigmask(SIG_SETMASK, &old, 0);
}

/* Drain queued siginfo into GSI[], synchronously, under the GIL.  Every write
 * is one whole record atomic (sizeof(struct sigrec) << PIPE_BUF), so a read of
 * exactly that size never straddles records.  Called from deliver_one and
 * trace_stop right before they read GSI[s]; because the catcher writes the
 * record BEFORE setting Pending[s], a delivery that observed Pending[s] is
 * guaranteed to find s's record here.
 */
static void
sig_drain(void)
{
	struct sigrec r;

	if (SigPipe[0] < 0)
		return;

	while (read(SigPipe[0], &r, sizeof r) == (ssize_t)sizeof r)

		if (r.g > 0 && r.g < 32)
			GSI[r.g] = r.gi;
}

static void
on_host_signal(int hs, siginfo_t *hi, void *uc)
{
	int g = sig_h2g(hs);
	int saved_errno = errno;
	struct gsiginfo gi;

	(void)uc;

	/* Save and restore errno across the whole handler.  It writes to the
	 * self-pipe, and write() sets errno on failure -- EAGAIN when the pipe is
	 * full is expected and ignored here.  The interrupted code is very often
	 * apsim reading errno from a syscall it just made: every blocking call
	 * does `r = read(...); se = errno; gil_block_leave(); errno = se;', and a
	 * signal landing between the call and the save would hand the guest this
	 * handler's errno instead of its own.  Found by ThreadSanitizer, which
	 * calls it "signal handler spoils errno".
	 */

	if (!g) {
		errno = saved_errno;
		return;
	}

	memset(&gi, 0, sizeof gi);

	if (hi) {
		gi.code = hi->si_code;
		gi.pid = hi->si_pid;
		gi.uid = hi->si_uid;

		if (g == 20) { /* SIGCHLD: status is an exit code for
				* CLD_EXITED, else a SIGNAL number that
				* must cross to guest numbering
				*/
			gi.status = hi->si_status;
			gi.utime = (int32_t)hi->si_utime; /* child CPU times (real host data) */
			gi.stime = (int32_t)hi->si_stime; /* ...forwarded to the guest _child */

			if (hi->si_code == CLD_KILLED || hi->si_code == CLD_DUMPED ||

			    hi->si_code == CLD_STOPPED || hi->si_code == CLD_CONTINUED) {
				int gs = sig_h2g(hi->si_status);

				if (gs)
					gi.status = gs;
			}
		}
		else if (hi->si_code == SI_KERNEL) {
			gi.code = -2; /* timer expiry: NetBSD SI_TIMER */
			gi.pid = 0;
			gi.uid = 0;
		}
		else if (hi->si_code < 0) { /* SI_TKILL etc: present as SI_USER */
			gi.code = 0;
		}
	}

	/* Hand the body to the synchronous drain instead of writing the shared
	 * multi-field GSI[g] from this async context.  Order matters: publish the
	 * record BEFORE flagging Pending[g], so any delivery that later observes
	 * Pending[g] is guaranteed to drain this record (deliver_one/sig_drain).
	 * write() is async-signal-safe and atomic for a record this small; a full
	 * pipe (never, in practice -- the drain runs every delivery) would just
	 * leave a stale body, and the signal is still delivered.
	 */
	if (SigPipe[1] >= 0) {
		struct sigrec r;
		ssize_t wn;

		r.g = g;
		r.gi = gi;
		wn = write(SigPipe[1], &r, sizeof r);
		(void)wn;
	}

	Pending[g] = 1;
	SigRaised = 1;
	errno = saved_errno;
}

/* SIG_DFL action for guest signal s: 0 = terminate, 1 = ignore, 2 = stop */

static int
sig_dfl_action(int s)
{
	switch (s) {
		case 16:
		case 19:
		case 20:
		case 23:
		case 28:
		case 29:
			return 1; /* URG CONT CHLD IO WINCH INFO */
		case 17:
		case 18:
		case 21:
		case 22:
			return 2; /* STOP TSTP TTIN TTOU */
		default:
			return 0;
	}
}

/* translate a host wait() status word to the guest's (exit<<8 | sig, or
 * stopsig<<8 | 0177 when stopped); signal numbers mapped host->guest.
 */

int
wait_status_42(int st)
{
	int s;

	if (WIFEXITED(st))
		return (WEXITSTATUS(st) & 0xff) << 8;

	if (WIFSIGNALED(st)) {
		s = sig_h2g(WTERMSIG(st));

		if (!s)
			s = WTERMSIG(st);

		return s & 0x7f;
	}

	if (WIFSTOPPED(st)) {
		s = sig_h2g(WSTOPSIG(st));

		if (!s)
			s = WSTOPSIG(st);

		return ((s & 0xff) << 8) | 0177;
	}

	return 0;
}

/* A host signal used purely to interrupt (EINTR) a target LWP's thread when it
 * is blocked in a host syscall, so a thread-directed guest signal (_lwp_kill /
 * pthread_kill) reaches it promptly instead of only when the syscall returns on
 * its own.  The handler does nothing; the interruption is the whole point.
 */

static void
on_wake_signal(int hs)
{
	(void)hs;
}

/* Catch the async terminal/kill/timer signals we forward to the guest.
 * Deliberately NOT the CPU-fault signals (SEGV/BUS/ILL/FPE/TRAP): catching
 * those would mask genuine apsim emulation bugs -- a guest fault handler is
 * reached from the emulated fault path instead, not from a host fault.
 */

void
install_signal_handlers(void)
{
	int hs[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGALRM, SIGPIPE,
		    SIGCHLD, SIGCONT, SIGTSTP, SIGTTIN, SIGTTOU, SIGWINCH,
		    SIGURG, SIGIO, SIGUSR1, SIGUSR2, SIGVTALRM, SIGPROF,
		    SIGXCPU, SIGXFSZ, SIGSTKFLT};

	/* SIGTTIN/SIGTTOU caught so the *guest's* disposition decides:
	 * a job-control shell sets them SIG_IGN while it hands the
	 * terminal around; if the host kept its default (stop), the
	 * shell would freeze the instant it touched a background tty.
	 */

	unsigned i;
	struct sigaction sa;

	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_host_signal;
	sigemptyset(&sa.sa_mask);

	sa.sa_flags = SA_SIGINFO; /* NO SA_RESTART: a forwarded signal must
				   * interrupt a blocking guest syscall (read on
				   * a tty, wait, ...) so the exec loop can deliver
				   * it -- otherwise e.g. ^Z never suspends a guest
				   * blocked in read().  signal() defaults to
				   * SA_RESTART on glibc, which silently ate this.
				   * SA_SIGINFO: the host's siginfo (child pid and
				   * status, sender pid) feeds the guest's.
				   */

	for (i = 0; i < sizeof hs / sizeof hs[0]; i++)
		sigaction(hs[i], &sa, 0);

	struct sigaction wa;

	memset(&wa, 0, sizeof wa); /* WAKESIG: no-op, no SA_RESTART */
	wa.sa_handler = on_wake_signal;
	sigemptyset(&wa.sa_mask);
	sigaction(WAKESIG, &wa, 0);
}

/* Keep the HOST's view of the tty job-control signals in step with the guest's.
 *
 * The host kernel consults its own state when a background process touches the
 * tty (read -> SIGTTIN, write/TIOCSPGRP -> SIGTTOU), and for an ORPHANED
 * process group it turns "would stop" into EIO/ENOTTY instead.  A job-control
 * shell -- whose pgrp is orphaned whenever it runs under a pty driver whose
 * parent sits in another session -- ignores SIGTTOU precisely so it may reclaim
 * the terminal with tcsetpgrp from the background; unless that reaches the
 * host, the kernel sees a caught (= not ignored) signal and fails the reclaim
 * with ENOTTY.  A shell that BLOCKS SIGTTOU around tcsetpgrp instead (csh does)
 * needs the same, or it livelocks: the host raises SIGTTOU on the tty op ->
 * EINTR -> ERESTART, and the guest can never deliver it (blocked), so the ioctl
 * re-issues forever.
 *
 * The two halves need DIFFERENT host mechanisms, because they have different
 * scope on both sides:
 *
 *   the DISPOSITION (guest SIG_IGN) is per-process on the guest and per-process
 *   on the host, so sigaction is exactly right;
 *
 *   the BLOCKED MASK is per-LWP on the guest and per-thread on the host, so it
 *   belongs in pthread_sigmask.
 *
 * Both used to go through sigaction, which meant one LWP blocking SIGTTOU set
 * the disposition to SIG_IGN for the whole process: every sibling then had its
 * background tty writes silently succeed, and the next sibling to touch its own
 * mask flipped the disposition back and returned the blocking LWP to the
 * livelock this function exists to prevent.  Routing the mask through the
 * thread mask is not a workaround for that -- it is what the host kernel
 * actually reads.  Linux's tty_check_change() tests the CALLING THREAD's
 * blocked set as well as the process-wide disposition, so the per-thread mask
 * produces the required "ignored or blocked" outcome at exactly the granularity
 * the guest specifies.
 *
 * It is also strictly better than the old mirror: SIG_IGN DISCARDS a real
 * SIGTTOU arriving from elsewhere, while a blocked signal stays pending on the
 * host and is delivered when the guest unblocks -- which is what the guest's
 * own blocked mask means.
 */

void
sync_sigign(int s)
{
	struct sigaction sa;
	sigset_t m;
	int hs;

	if (s != 18 && s != 21 && s != 22)
		return; /* TSTP TTIN TTOU */

	hs = sig_g2h(s);
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);

	if (Gsig[s] == 1) { /* guest SIG_IGN: process-wide, both sides */
		sa.sa_handler = SIG_IGN;
		sa.sa_flags = 0;
	}
	else {
		sa.sa_sigaction = on_host_signal;
		sa.sa_flags = SA_SIGINFO;
	}

	sigaction(hs, &sa, 0);

	/* guest blocked mask: per-LWP, so per-thread on the host */
	sigemptyset(&m);
	sigaddset(&m, hs);
	pthread_sigmask((Gsigmask & sigbit(s)) ? SIG_BLOCK : SIG_UNBLOCK, &m, 0);
}

/* Re-sync the tty stop signals after a mask change (sigprocmask/sigblock),
 * since blocking one now flips its host disposition to SIG_IGN (see above).
 */

void
sync_tty_sigs(void)
{
	sync_sigign(18);
	sync_sigign(21);
	sync_sigign(22);
}

/* sigsuspend/sigpause state: while a guest waits with a temporary mask, the
 * ORIGINAL mask must be reinstated only after the woken signal's handler runs
 * (not before it is even delivered) -- else the handler, delivered under the
 * restored mask, may be blocked and the guest spins re-issuing the wait.
 */

_Thread_local uint32_t Susp_mask;
_Thread_local int Susp_pending;

void
susp_restore(void)
{
	if (Susp_pending) {
		Gsigmask = Susp_mask;
		Susp_pending = 0;
	}
}

/* The wait itself: begin a suspend with `newmask`, blocking until a signal
 * deliverable under it is pending (returning at once if one already is -- the
 * atomic half a bare pause() lacks, which would hang when e.g. the SIGCHLD of
 * a just-stopped job arrived before the guest reached its wait).
 */

void
sig_suspend(uint32_t newmask)
{
	Susp_mask = Gsigmask;
	Susp_pending = 1;
	Gsigmask = newmask;

	for (;;) {
		if (sig_deliverable_here())
			return; /* process- or thread-directed, unblocked */

		gil_block_enter();
		{
			/* Bound the wait (50 ms, the same cap lwp_park_wait uses):
			 * a signal that raced the sig_deliverable_here() check above
			 * has already set Pending, but a bare pause() would then sleep
			 * for the NEXT signal and could hang forever.  Re-checking each
			 * cap catches it.  The forwarded signals still interrupt the
			 * sleep, so the common case wakes immediately.
			 */
			struct timespec ts = {0, 50 * 1000 * 1000};

			nanosleep(&ts, 0);
		}
		gil_block_leave(); /* a caught host signal sets Pending; drop the GIL so siblings run */
	}
}

/* NetBSD-native delivery (sendsig_sighelper + setupstack_siginfo3, vers 3).
 * The kernel does not call the handler: it enters the REGISTERED libc
 * trampoline (__sigtramp_siginfo_3) with fp = handler and sp = ap = a callg
 * argument list {3, sig, &siginfo, &ucontext} built on the stack above the
 * two structs.  The trampoline runs `callg (ap),(fp)` as ordinary guest code
 * and, when the handler returns, `setcontext(&uc)` -- so ALL delivery state
 * lives in guest memory and a handler that longjmps out simply abandons its
 * frame, exactly as on the real kernel.  (The synthetic SigSave path keeps a
 * host-side slot per delivery, which such a handler leaks -- interactive
 * sh's ^C-longjmp used to die after 16 of them.)
 *
 * ucontext_t (vax): flags@0 link@4 sigmask@8[16] stack@24[12]
 *                   mcontext@36 = r0-r11, ap, fp, sp, pc, psl  (= 104 bytes)
 * siginfo_t: 128 bytes, si_signo@0 si_code@4 si_errno@8.
 */

#define NB_UC_SZ 104
#define NB_SI_SZ 128

static void
deliver_native_nb(int s, uint32_t h)
{
	uint32_t oldmask = Susp_pending ? Susp_mask : Gsigmask;
	uint32_t sp, ucp, sip;
	int onstack = Gsig_onstack[s] && AltSp && !Gonstack;
	int k;

	Susp_pending = 0;
	sp = onstack ? AltSp : R[SP];
	sp -= NB_UC_SZ;
	ucp = sp;
	sp -= NB_SI_SZ;
	sip = sp;
	sp -= 16; /* struct trampoline3 */
	w32(sp + 0, 3);
	w32(sp + 4, (uint32_t)s);
	w32(sp + 8, sip);
	w32(sp + 12, ucp);

	for (k = 0; k < NB_SI_SZ; k += 4)
		w32(sip + k, 0);

	/* siginfo body: signo@0 code@4 errno@8, union@12 --
	 * _child{pid,uid,status} / _fault{addr,trap} / _rt{pid,uid,value}
	 */

	w32(sip + 0, (uint32_t)s);
	w32(sip + 4, (uint32_t)GSI[s].code);

	if (s == 20) { /* SIGCHLD: _child{pid,uid,status,utime,stime} */
		w32(sip + 12, (uint32_t)GSI[s].pid);
		w32(sip + 16, (uint32_t)GSI[s].uid);
		w32(sip + 20, (uint32_t)GSI[s].status);
		w32(sip + 24, (uint32_t)GSI[s].utime);
		w32(sip + 28, (uint32_t)GSI[s].stime);
	}
	else if (s == 4 || s == 5 || s == 8 || s == 10 || s == 11) { /* ILL TRAP FPE BUS SEGV */
		w32(sip + 12, GSI[s].addr);
		w32(sip + 16, 0);
	}
	else { /* kill-style: _rt */
		w32(sip + 12, (uint32_t)GSI[s].pid);
		w32(sip + 16, (uint32_t)GSI[s].uid);
	}

	memset(&GSI[s], 0, sizeof GSI[s]); /* one-shot, like the kernel */
	w32(ucp + 0, 0x01 | 0x04 | (Gonstack ? 0x00010000 : 0x00020000));

	/* _UC_SIGMASK|_UC_CPU + _UC_SETSTACK/_UC_CLRSTACK: whether the
	 * INTERRUPTED context ran on the signal stack
	 */

	w32(ucp + 4, 0); /* uc_link */
	w32(ucp + 8, oldmask);
	w32(ucp + 12, 0);
	w32(ucp + 16, 0);
	w32(ucp + 20, 0);
	w32(ucp + 24, 0);
	w32(ucp + 28, 0);
	w32(ucp + 32, 0); /* uc_stack (kernel zeroes it) */

	for (k = 0; k < 12; k++)
		w32(ucp + 36 + 4 * k, R[k]);

	w32(ucp + 36 + 4 * 12, R[AP]);
	w32(ucp + 36 + 4 * 13, R[FP]);
	w32(ucp + 36 + 4 * 14, R[SP]);
	w32(ucp + 36 + 4 * 15, R[PC]);
	w32(ucp + 36 + 4 * 16, pack_ps());

	/* The handler does not inherit the interrupted context's trace enable: the
	 * kernel builds a fresh PSL for it, so a program single-stepping itself
	 * steps its main line and not the handler it lands in.  Both bits are
	 * restored from the saved PSL when the handler returns. */
	PswTrap &= ~PSW_T;
	PswTP = 0;


	if (Gsig_flags[s] & 0x04)
		Gsig[s] = 0; /* SA_RESETHAND */

	Gsigmask |= Gsig_mask[s];

	if (!(Gsig_flags[s] & 0x10))
		Gsigmask |= sigbit(s); /* SA_NODEFER */

	if (onstack)
		Gonstack = 1;

	R[FP] = h;
	R[SP] = sp;
	R[AP] = sp;
	R[PC] = NbTramp[s];
}

/* Enter guest handler for signal s (sendsig()). */

void
deliver_one(int s)
{
	uint32_t h = Gsig[s], arglist, scp, isp, ifp, iap, ipc, ips;
	int k;

	sig_drain(); /* fill GSI[s] from the catcher's queued record before we read it */

	if (h == 1) {
		susp_restore();
		return;
	} /* SIG_IGN */

	if (h == 0) { /* SIG_DFL */
		int a = sig_dfl_action(s);

		if (a == 1) {
			susp_restore();
			return;
		} /* ignore */

		if (a == 2) {
			kill(getpid(), SIGSTOP);
			susp_restore();
			return;
		} /* stop; resumes on SIGCONT */

		fprintf(stderr, "apsim: terminated by guest signal %d (pc=0x%08x)\n", s, R[PC]);
		exit(128 + s);
	}

	if (Knetbsd && NbTramp[s]) {
		deliver_native_nb(s, h);
		return;
	}

	if (SigDepth >= SIG_MAXNEST)
		die("signal nesting too deep (sig %d)", s);

	isp = R[SP];
	ifp = R[FP];
	iap = R[AP];
	ipc = R[PC];
	ips = pack_ps();

	for (k = 0; k < 16; k++)
		SigSave[SigDepth].r[k] = R[k]; /* save interrupted context */

	SigSave[SigDepth].n = CC_N;
	SigSave[SigDepth].z = CC_Z;
	SigSave[SigDepth].v = CC_V;
	SigSave[SigDepth].c = CC_C;
	SigSave[SigDepth].psw = PswTrap;

	/* The handler does not inherit the interrupted context's trace enable: the
	 * kernel builds a fresh PSL for it, so a program single-stepping itself
	 * steps its main line and not the handler it lands in.  Both bits are
	 * restored from the saved PSL when the handler returns. */
	PswTrap &= ~PSW_T;
	PswTP = 0;

	/* If this signal is being delivered out of a sigsuspend/sigpause, the mask
	 * to reinstate when the handler returns is the pre-suspend one, not the
	 * temporary wait mask -- otherwise the wait mask leaks past the handler.
	 */

	SigSave[SigDepth].oldmask = Susp_pending ? Susp_mask : Gsigmask;
	Susp_pending = 0;

	if (Gsig_reliable[s]) { /* 4.2: block sig+sv_mask, build sigcontext */
		int was_onstack = Gonstack;

		Gsigmask |= Gsig_mask[s];

		if (!(Gsig_flags[s] & 0x10))
			Gsigmask |= sigbit(s); /* SA_NODEFER */

		if (Gsig_flags[s] & 0x04)
			Gsig[s] = 0; /* SA_RESETHAND */

		if (Gsig_onstack[s] && AltSp && !Gonstack) {
			R[SP] = AltSp;
			Gonstack = 1;
		} /* run on the signal stack */

		R[SP] -= 28;
		scp = R[SP]; /* struct sigcontext: 7 longs */
		w32(scp + 0, (uint32_t)was_onstack);
		w32(scp + 4, SigSave[SigDepth].oldmask);
		w32(scp + 8, isp);
		w32(scp + 12, ifp);
		w32(scp + 16, iap);
		w32(scp + 20, ipc);
		w32(scp + 24, ips);
		SigSave[SigDepth].scp = scp;
	}
	else { /* 4.1 one-shot: disposition reverts; arg3=pc */
		Gsig[s] = 0;
		scp = ipc;
		SigSave[SigDepth].scp = 0;
	}

	SigDepth++;

	/* handler(signo, code, scp): push args right-to-left + count, enter via
	 * the CPU call convention with a sentinel return PC.
	 */
	R[SP] -= 4;
	w32(R[SP], scp); /* arg3: scp (4.2) or interrupted pc (4.1) */
	R[SP] -= 4;
	w32(R[SP], /* arg2: code -- hardware subcode for
		    * the fault signals, 0 elsewhere as on
		    * the historical kernels
		    */
	    (s == 4 || s == 5 || s == 8 || s == 10 || s == 11) ? (uint32_t)GSI[s].code : 0);
	R[SP] -= 4;
	w32(R[SP], (uint32_t)s); /* arg1: signo */
	R[SP] -= 4;
	w32(R[SP], 3);
	arglist = R[SP];
	R[PC] = SIG_RET_MAGIC; /* do_call records this as the frame return PC */
	do_call(h, arglist, 1, 3);
}

/* ============ ptrace: cooperative debug channel (opt-in APSIM_PTRACE) ==== *
 * A traced guest process ("tracee") never host-stops; on a trace event it
 * parks inside apsim serving a control socket -- exactly as a real kernel
 * keeps a traced-stopped process inspectable.  The tracer (its parent) is
 * an apsim too: it discovers tracees when they connect to its abstract
 * listening socket @apsim.pt.<pid>, and its wait() reports their stops as a
 * synthetic WIFSTOPPED with no host stop occurring.  Because the tracee
 * serves its OWN guest memory and registers, PT_READ/WRITE/GETREGS/SETREGS
 * and single-step are local operations -- the parts that are hard in a real
 * kernel (cross-address-space access, hardware single-step) are trivial in
 * an interpreter, and the part trivial in a kernel (servicing a stopped
 * process) is what the park-and-serve channel provides.
 *
 * Wire protocol (both ends are the same apsim on one host -> native ints).
 * Request (tracer->tracee): {op, addr, data} = 3 int32.  Unsolicited STOP
 * (tracee->tracer) on connect and after every resume: {PT_MSG_STOP, pid,
 * signo}.  Reply to each non-resuming request: {err, val} (GETREGS appends
 * 17 regs; SETREGS's request is followed by 17 regs).  Resume ops
 * (CONTINUE/STEP/KILL/DETACH) get no reply.
 */

/* wire op-codes (PT_TRACE_ME / PT_READ_* / PT_WRITE_* / PT_CONTINUE / PT_STEP /
 * PT_GETREGS / PT_SETREGS / PT_MSG_STOP / PT_CH_IOR / PT_CH_IOW / PT_TRACEES ...)
 * are shared, so they live in apsim.h; the constants below are private here. */
#define PT_CONNECT_TRIES 500 /* pt_connect_tracer: ~10s cap (x 20ms) so a tracee
			      * whose tracer never listens gives up, not hangs */
#define PT_MSG_HELLO 0x48454c4f /* "HELO": auth preamble a tracee sends on connect */
#define PT_HELLO_MS 2000       /* accept-time handshake read timeout (ms): an
				* unauthenticated peer that connects but never
				* sends must not block the tracer indefinitely */

int PtToTracer = -1;  /* tracee's connection to its tracer */
int PtTracerPid = -1; /* pid of our tracer (its channel host pid) */
int PtListen = -1;    /* tracer's abstract listening socket */

/* Shared secret authenticating channel peers.  Seeded once in the root apsim
 * (pt_seed_nonce, before any guest fork) so every descendant inherits the same
 * value; an unrelated local process -- even one running as the same user that
 * guesses the predictable @apsim.pt.<pid> address -- cannot know it and so
 * cannot register a spoofed tracee.  Combined with the SO_PEERCRED check in
 * pt_admit(), a connection is admitted only if the kernel-reported peer is the
 * same uid, its real pid matches the pid it claims, and it presents the nonce.
 */
static uint64_t PtNonce;
static int PtNonceSet;

struct tracee Tracee[PT_TRACEES];

/* reserved internal fds: kept clear of the guest fd space and F_CLOSEM */

int PtFd[PT_TRACEES + 2];
int PtFdN;

int
pt_is_internal(int fd)
{
	int i;

	if (fd >= 0 && (fd == SigPipe[0] || fd == SigPipe[1]))
		return 1; /* the signal self-pipe is ours, not the guest's */

	for (i = 0; i < PtFdN; i++)

		if (PtFd[i] == fd)
			return 1;

	return 0;
}

static int
pt_reserve(int fd)
{ 
	/* move fd >=300 + CLOEXEC, register it */
	int h = fcntl(fd, F_DUPFD_CLOEXEC, 300);

	if (h >= 0) {
		close(fd);
		fd = h;
	}

	if (PtFdN < (int)(sizeof PtFd / sizeof PtFd[0]))
		PtFd[PtFdN++] = fd;

	return fd;
}

static void
pt_release(int fd)
{
	int i;

	close(fd);

	for (i = 0; i < PtFdN; i++)

		if (PtFd[i] == fd) {
			PtFd[i] = PtFd[--PtFdN];
			break;
		}
}

static int
rdall(int fd, void *b, size_t n)
{
	char *p = b;
	size_t g = 0;

	while (g < n) {
		ssize_t r = read(fd, p + g, n - g);

		if (r < 0) {
			if (errno == EINTR)
				continue;

			return -1;
		}

		if (r == 0)
			return -1;

		g += (size_t)r;
	}

	return 0;
}

static int
wrall(int fd, const void *b, size_t n)
{
	const char *p = b;
	size_t g = 0;

	while (g < n) {
		ssize_t r = write(fd, p + g, n - g);

		if (r < 0) {
			if (errno == EINTR)
				continue;

			return -1;
		}

		g += (size_t)r;
	}

	return 0;
}

static socklen_t
pt_addr(struct sockaddr_un *sa, int pid)
{
	memset(sa, 0, sizeof *sa);
	sa->sun_family = AF_UNIX;
	snprintf(sa->sun_path + 1, sizeof sa->sun_path - 1, "apsim.pt.%d", pid); /* abstract: leading NUL */
	return (socklen_t)(2 + 1 + strlen(sa->sun_path + 1));
}

/* Seed the channel nonce once, in the root process before the guest can fork,
 * so the whole apsim process tree shares one secret.  Called only when ptrace
 * is enabled; a fork child does NOT reseed (it must inherit ours).
 */
void
pt_seed_nonce(void)
{
	if (PtNonceSet)
		return;

	if (getrandom(&PtNonce, sizeof PtNonce, 0) != (ssize_t)sizeof PtNonce)
		/* getrandom should not fail on any supported host; if it does,
		 * fall back to a value still private to this process tree via
		 * inheritance -- weaker, but never zero/predictable-constant. */
		PtNonce = ((uint64_t)getpid() << 32) ^ (uint64_t)(uintptr_t)&PtNonce ^ 0x9e3779b97f4a7c15ULL;

	PtNonceSet = 1;
}

/* Bounded read for the accept-time handshake: unlike rdall() (used on the
 * established, already-authenticated channel), this refuses to block longer
 * than PT_HELLO_MS so a peer that connects and then stalls cannot wedge the
 * tracer.  Returns 0 on a full read, -1 on timeout/EOF/error.
 */
static int
pt_read_timed(int fd, void *b, size_t n)
{
	char *p = b;
	size_t g = 0;

	while (g < n) {
		struct pollfd pf;
		ssize_t r;

		pf.fd = fd;
		pf.events = POLLIN;
		pf.revents = 0;

		if (poll(&pf, 1, PT_HELLO_MS) <= 0)
			return -1; /* timeout or error */

		r = read(fd, p + g, n - g);

		if (r < 0) {
			if (errno == EINTR)
				continue;

			return -1;
		}

		if (r == 0)
			return -1;

		g += (size_t)r;
	}

	return 0;
}

/* Admit a freshly accepted connection: the peer must be the same user, its
 * kernel-reported pid must match the pid it self-reports, and it must present
 * the shared nonce -- all read under a timeout.  Returns the verified peer pid,
 * or -1 to reject.
 */
static int
pt_admit(int fd)
{
	struct ucred cr;
	socklen_t crl = sizeof cr;
	int hello[4];

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &crl) < 0)
		return -1;

	if (cr.uid != getuid()) /* different user: not part of our session */
		return -1;

	if (pt_read_timed(fd, hello, sizeof hello) != 0)
		return -1;

	if (hello[0] != PT_MSG_HELLO)
		return -1;

	if ((uint32_t)hello[2] != (uint32_t)PtNonce || (uint32_t)hello[3] != (uint32_t)(PtNonce >> 32))
		return -1; /* wrong secret: not one of our descendants */

	if (hello[1] != (int)cr.pid) /* claimed pid must match the kernel's */
		return -1;

	return (int)cr.pid;
}

static void
pt_getregs(uint32_t *g)
{
	int i;

	for (i = 0; i < 16; i++)
		g[i] = R[i];

	g[16] = pack_ps();
}

static void
pt_setregs(const uint32_t *g)
{
	int i;

	for (i = 0; i < 16; i++)
		R[i] = g[i];

	unpack_ps(g[16]);
}

/* --- tracee side: connect to the tracer (parent) and serve until resume --- */

static int
pt_connect_tracer(void)
{
	struct sockaddr_un sa;
	socklen_t len;

	if (PtToTracer >= 0)
		return 0;

	if (PtTracerPid <= 0) /* fallback: normally captured at PT_TRACE_ME, while the
			       * tracer is provably still our parent (see below) */
		PtTracerPid = (int)getppid();

	len = pt_addr(&sa, PtTracerPid);

	/* Retry until the tracer listens, but never forever: give up if the tracer
	 * dies (it is our parent, so on its death we are reparented and getppid()
	 * no longer returns the pid captured at PT_TRACE_ME), and cap the total
	 * wait as a backstop.  Previously this was an unbounded loop, so a tracee
	 * whose tracer exited before listening hung here indefinitely.  trace_stop()
	 * treats the -1 as "no tracer" and resumes the tracee untraced.
	 */
	int tries;

	for (tries = 0; tries < PT_CONNECT_TRIES; tries++) {
		int fd = socket(AF_UNIX, SOCK_STREAM, 0);

		if (fd < 0)
			return -1;

		if (connect(fd, (struct sockaddr *)&sa, len) == 0) {
			int hello[4];

			PtToTracer = pt_reserve(fd);
			hello[0] = PT_MSG_HELLO;
			hello[1] = (int)getpid();
			hello[2] = (int)(uint32_t)PtNonce;
			hello[3] = (int)(uint32_t)(PtNonce >> 32);

			if (wrall(PtToTracer, hello, sizeof hello) < 0) {
				pt_release(PtToTracer);
				PtToTracer = -1;
				return -1;
			}

			return 0;
		}

		close(fd);

		if ((int)getppid() != PtTracerPid) /* tracer died */
			return -1;

		struct timespec t = {0, 20 * 1000 * 1000};

		nanosleep(&t, 0);
	}

	return -1; /* tracer never listened within the cap */
}

void
trace_stop(int gsig)
{
	uint32_t regs[17];
	int msg[4];

	sig_drain(); /* fill GSI[gsig] from the catcher's queued record before we read it */

	if (pt_connect_tracer() < 0) {
		Traced = 0;
		return;
	}

	msg[0] = PT_MSG_STOP;
	msg[1] = (int)getpid();
	msg[2] = gsig;
	msg[3] = GSI[gsig].code;

	if (wrall(PtToTracer, msg, sizeof msg) < 0) {
		Traced = 0;
		return;
	}

	LDBG("trace_stop: sent STOP sig=%d code=%d to tracer %d\n", gsig, GSI[gsig].code, PtTracerPid);

	if (PtTracerPid > 1)
		kill(PtTracerPid, SIGCHLD); /* real ptrace SIGCHLDs the tracer on
					     * every stop; gdb's async event loop waits on it
					     */

	for (;;) {
		int req[3], op, rep[2];
		uint32_t addr, data;

		if (rdall(PtToTracer, req, sizeof req) < 0) {
			Traced = 0;
			return;
		} /* tracer gone: resume */

		op = req[0];
		addr = (uint32_t)req[1];
		data = (uint32_t)req[2];
		rep[0] = 0;
		rep[1] = 0;

		switch (op) {
			case PT_READ_I:
			case PT_READ_D:
				rep[1] = (int)r32(addr);
				break;

			case PT_WRITE_I:
			case PT_WRITE_D:
				w32(addr, data);
				break;

			case PT_CH_IOR: { /* bulk read: reply {err} then `data` bytes of our mem */
				char *b;
				uint32_t n = data;

				if (n > 16 * 1024 * 1024) {
					rep[0] = EINVAL;
					break;
				}

				b = malloc(n ? n : 1);

				if (!b) {
					rep[0] = ENOMEM;
					break;
				}

				guest_read(addr, b, n);

				if (wrall(PtToTracer, rep, sizeof rep) < 0 || wrall(PtToTracer, b, n) < 0) {
					free(b);
					Traced = 0;
					return;
				}

				free(b);
				continue;
			}

			case PT_CH_IOW: { /* bulk write: read `data` bytes, store to our mem */
				char *b;
				uint32_t n = data;

				if (n > 16 * 1024 * 1024) {
					rep[0] = EINVAL;
					break;
				}

				b = malloc(n ? n : 1);

				if (!b) {
					rep[0] = ENOMEM;
					break;
				}

				if (rdall(PtToTracer, b, n) < 0) {
					free(b);
					Traced = 0;
					return;
				}

				guest_write(addr, b, n);
				free(b);
				break;
			}

			case PT_GETREGS:
				pt_getregs(regs);

				if (wrall(PtToTracer, rep, sizeof rep) < 0 || wrall(PtToTracer, regs, sizeof regs) < 0) {
					Traced = 0;
					return;
				}

				continue;

			case PT_SETREGS:
				if (rdall(PtToTracer, regs, sizeof regs) < 0) {
					Traced = 0;
					return;
				}

				pt_setregs(regs);
				break;

			case PT_STEP:
				TraceStep = 1; /* then resume like CONTINUE */
				__attribute__((fallthrough));

			case PT_CONTINUE:
				if (addr && addr != 1)
					R[PC] = addr;

				if (data >= 1 && data < 32) {
					Pending[data] = 1;
					PtInjectSig = (int)data;
					SigRaised = 1;
				}

				return;

			case PT_DETACH:
				Traced = 0;

				if (addr && addr != 1)
					R[PC] = addr;

				return;

			case PT_KILL:
				_exit(128 + 9);

			default:
				rep[0] = EINVAL;
				break;
		}

		if (wrall(PtToTracer, rep, sizeof rep) < 0) {
			Traced = 0;
			return;
		}
	}
}

/* --- tracer side: listener, tracee table, and the virtualized wait ------- */

static struct tracee *
tracee_by_pid(int pid)
{
	int i;

	for (i = 0; i < PT_TRACEES; i++) {

		if (Tracee[i].fd >= 0 && Tracee[i].pid == pid)
			return &Tracee[i];
	}

	return 0;
}

static struct tracee *
tracee_alloc(int pid, int fd)
{
	int i;

	for (i = 0; i < PT_TRACEES; i++) {

		if (Tracee[i].fd < 0) {
			Tracee[i].pid = pid;
			Tracee[i].fd = fd;
			Tracee[i].stopped = 0;
			Tracee[i].stopsig = 0;
			return &Tracee[i];
		}
	}

	return 0;
}

static int
pt_ntracees(void)
{
	int i, n = 0;

	for (i = 0; i < PT_TRACEES; i++) {

		if (Tracee[i].fd >= 0)
			n++;
	}

	return n;
}

void
pt_init_tracer_state(void)
{
	int i; /* also used to reset in a fork child */

	for (i = 0; i < PT_TRACEES; i++) {
		Tracee[i].fd = -1;
		Tracee[i].pid = 0;
	}
}

static int
pt_listener(void)
{
	struct sockaddr_un sa;
	socklen_t len;
	int fd;

	if (PtListen >= 0)
		return PtListen;

	fd = socket(AF_UNIX, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;

	len = pt_addr(&sa, (int)getpid());

	if (bind(fd, (struct sockaddr *)&sa, len) < 0) {
		close(fd);
		return -1;
	}

	listen(fd, PT_TRACEES);
	PtListen = pt_reserve(fd);
	fcntl(PtListen, F_SETFL, fcntl(PtListen, F_GETFL, 0) | O_NONBLOCK);
	return PtListen;
}

static void
pt_accept_new(void)
{ 
	/* accept connects; read each tracee's first STOP */
	if (PtListen < 0)
		return;

	for (;;) {
		int fd = accept(PtListen, 0, 0);
		int msg[4], pid;
		struct tracee *t;

		if (fd < 0)
			break;

		fd = pt_reserve(fd);
		pid = pt_admit(fd); /* SO_PEERCRED + nonce, under a timeout */

		if (pid > 0 && pt_read_timed(fd, msg, sizeof msg) == 0 && msg[0] == PT_MSG_STOP && (t = tracee_alloc(pid, fd))) {
			t->stopped = 1;
			t->stopsig = msg[2];
			t->stopcode = msg[3];
		}
		else
			pt_release(fd);
	}
}

static void
pt_pump_stops(void)
{ 
	/* read a queued STOP off any readable channel */
	int i;

	for (i = 0; i < PT_TRACEES; i++) {
		struct tracee *t = &Tracee[i];
		struct pollfd p;
		int msg[4];

		if (t->fd < 0 || t->stopped)
			continue;

		p.fd = t->fd;
		p.events = POLLIN;
		p.revents = 0;

		if (poll(&p, 1, 0) > 0 && (p.revents & (POLLIN | POLLHUP))) {
			if (rdall(t->fd, msg, sizeof msg) == 0 && msg[0] == PT_MSG_STOP) {
				t->stopped = 1;
				t->stopsig = msg[2];
				t->stopcode = msg[3];
			}
			else {
				pt_release(t->fd);
				t->fd = -1;
			} /* EOF: exited (host wait reports it) */
		}
	}
}

static int
pt_deliverable_pending(void)
{ 
	/* a caught signal that would interrupt wait */
	int s;

	for (s = 1; s < 32; s++)

		if (Pending[s] && !(Gsigmask & sigbit(s)) && Gsig[s] > 1 && s != 20)
			return 1;

	return 0;
}

/* Virtualized wait: returns 1 with *rpid and *hst set (rpid>0 event, 0=WNOHANG-none),
 * -1 = EINTR, -2 = ECHILD.  hst is a host-format status (a trace-stop is
 * (host_sig<<8)|0177, so the callers' wait_status_42 maps it back uniformly).
 */

int
pt_wait(int wpid, int *hst, int opts, int *rpid)
{
	pt_listener();

	for (;;) {
		int st;
		pid_t r;
		struct tracee *t;
		int i;

		pt_accept_new();
		pt_pump_stops();
		r = waitpid(wpid, &st, opts | WNOHANG | WUNTRACED); /* real exits/kills of any child */

		if (r > 0) {
			t = tracee_by_pid((int)r);

			if (t && (WIFEXITED(st) || WIFSIGNALED(st))) {
				pt_release(t->fd);
				t->fd = -1;
			}

			*hst = st;
			*rpid = (int)r;
			return 1;
		}

		for (i = 0; i < PT_TRACEES; i++) { /* a queued trace-stop matching wpid */
			t = &Tracee[i];

			if (t->fd >= 0 && t->stopped && (wpid <= 0 || t->pid == wpid)) {
				t->stopped = 0;
				LDBG("pt_wait: report trace-stop pid=%d sig=%d\n", t->pid, t->stopsig);
				*hst = (sig_g2h(t->stopsig) << 8) | 0177;
				*rpid = t->pid;
				return 1;
			}
		}

		if (r < 0 && pt_ntracees() == 0) {
			*rpid = -1;
			return -2;
		} /* genuine ECHILD */

		if (opts & WNOHANG) {
			*rpid = 0;
			*hst = 0;
			return 1;
		}

		if (pt_deliverable_pending())
			return -1; /* interrupted by a caught signal */

		struct pollfd pfd[PT_TRACEES + 1];
		int n = 0; /* block on channels + SIGCHLD;

			    * drop the GIL so a sibling LWP (e.g. gdb's event thread)
			    * runs while this one waits.  200 ms cap re-probes.
			    */

		if (PtListen >= 0) {
			pfd[n].fd = PtListen;
			pfd[n].events = POLLIN;
			pfd[n].revents = 0;
			n++;
		}

		for (i = 0; i < PT_TRACEES; i++) {

			if (Tracee[i].fd >= 0) {
				pfd[n].fd = Tracee[i].fd;
				pfd[n].events = POLLIN;
				pfd[n].revents = 0;
				n++;
			}
		}

		gil_block_enter();
		poll(pfd, n, 200);
		gil_block_leave();
	}
}

/* tracer-side ptrace op on a stopped tracee: relay over its channel. */

int
pt_tracer_op(int op, int pid, uint32_t addr, uint32_t data, long *prv)
{
	struct tracee *t = tracee_by_pid(pid);
	int req[3], rep[2];
	uint32_t regs[17];
	int i;

	if (!t || t->fd < 0)
		return ESRCH;

	req[0] = op;
	req[1] = (int)addr;
	req[2] = (int)data;

	if (op == 20) { /* PT_GET_SIGINFO -- why the tracee stopped.  Tracer-local:
			 * struct ptrace_siginfo { siginfo_t psi_siginfo; lwpid_t
			 * psi_lwpid; }; siginfo_t: si_signo@0 si_code@4 si_errno@8.
			 */
		uint32_t k;

		for (k = 0; k < 132 && k + 4 <= data; k += 4)
			w32(addr + k, 0);

		if (0 + 4 <= data)			/* respect the tracer's size */
			w32(addr + 0, (uint32_t)t->stopsig);

		if (4 + 4 <= data)
			w32(addr + 4, (uint32_t)t->stopcode);

		if (128 + 4 <= data)
			w32(addr + 128, 1); /* psi_lwpid */

		*prv = 0;
		return 0;
	}

	if (op == 19) {
		*prv = 0;
		return 0;
	} /* PT_SET_SIGINFO -- accept (single-threaded stop) */

	if (op == 25) { /* PT_LWPNEXT(&ptrace_lwpstatus, size) -- enumerate the
			 * inferior's LWPs so gdb can build its thread list.  One
			 * LWP (lwpid 1) for now; input pl_lwpid 0 = start.
			 * struct: pl_lwpid@0 sigpend@4[16] sigmask@20[16]
			 * name@36[20] private@56 event@60.
			 */
		uint32_t k, cur = r32(addr);

		for (k = 0; k < 64 && k + 4 <= data; k += 4)
			w32(addr + k, 0);

		if (cur == 0) {
			w32(addr + 0, 1);
			*prv = 1;
			return 0;
		} /* -> lwp 1 */

		w32(addr + 0, 0);
		*prv = 0;
		return 0; /* no more */
	}

	if (op == 24) { /* PT_LWPSTATUS(&ptrace_lwpstatus, size) -- fill the lwp
			 * named by pl_lwpid (default the only one)
			 */
		uint32_t k;

		for (k = 4; k < 64 && k + 4 <= data; k += 4)
			w32(addr + k, 0);

		if (r32(addr) == 0)
			w32(addr + 0, 1);

		*prv = (long)(int32_t)r32(addr);
		return 0;
	}

	if (op == 18) { /* PT_GET_PROCESS_STATE -- {pe_report_event, pe_lwp}: none */
		uint32_t k;

		for (k = 0; k < 8 && k + 4 <= data; k += 4)
			w32(addr + k, 0);

		*prv = 0;
		return 0;
	}

	if (op == 16 || op == 17) {
		*prv = 0;
		return 0;
	} /* PT_SET/GET_EVENT_MASK -- accept/none */

	if (op == 21 || op == 22 || op == 23) {
		*prv = 0;
		return 0;
	} /* PT_RESUME/PT_SUSPEND/PT_STOP a

	   * specific LWP -- single-LWP inferior: no-op.  gdb
	   * issues PT_RESUME before every PT_CONTINUE.
	   */

	if (op == 35) {
		t->stepping = 1;
		*prv = 0;
		return 0;
	} /* PT_SETSTEP: single-step on next continue */

	if (op == 36) {
		t->stepping = 0;
		*prv = 0;
		return 0;
	} /* PT_CLEARSTEP */

	if (op == PT_CONTINUE || op == PT_STEP || op == PT_KILL || op == PT_DETACH) {
		if (op == PT_CONTINUE && t->stepping)
			req[0] = PT_STEP; /* PT_SETSTEP+PT_CONTINUE == step */

		if (wrall(t->fd, req, sizeof req) < 0)
			return ESRCH;

		t->stopped = 0;

		if (op == PT_KILL || op == PT_DETACH) { /* channel closes when it exits/detaches */
		}

		*prv = 0;
		return 0;
	}

	if (op == PT_GETREGS) {
		if (wrall(t->fd, req, sizeof req) < 0 || rdall(t->fd, rep, sizeof rep) < 0 || rdall(t->fd, regs, sizeof regs) < 0)
			return ESRCH;

		for (i = 0; i < 17; i++)
			w32(addr + 4 * i, regs[i]); /* struct reg in the tracer's guest mem */

		*prv = 0;
		return rep[0];
	}

	if (op == PT_SETREGS) {
		for (i = 0; i < 17; i++)
			regs[i] = r32(addr + 4 * i);

		if (wrall(t->fd, req, sizeof req) < 0 || wrall(t->fd, regs, sizeof regs) < 0 || rdall(t->fd, rep, sizeof rep) < 0)
			return ESRCH;

		*prv = 0;
		return rep[0];
	}

	if (op == PT_IO) { /* struct ptrace_io_desc: op@0 offs@4 addr@8 len@12 (VAX) */
		uint32_t piod = addr, sop = r32(piod), offs = r32(piod + 4), buf = r32(piod + 8), len = r32(piod + 12);
		int wr = (sop == 2 || sop == 4);

		char *b; /* PIOD_WRITE_D=2, PIOD_WRITE_I=4 */

		if (len > 16 * 1024 * 1024)
			return EINVAL;

		b = malloc(len ? len : 1);

		if (!b)
			return ENOMEM;

		if (wr) {
			int cq[3];

			guest_read(buf, b, len);
			cq[0] = PT_CH_IOW;
			cq[1] = (int)offs;
			cq[2] = (int)len;

			if (wrall(t->fd, cq, sizeof cq) < 0 || wrall(t->fd, b, len) < 0 || rdall(t->fd, rep, sizeof rep) < 0) {
				free(b);
				return ESRCH;
			}
		}
		else {
			int cq[3];

			cq[0] = PT_CH_IOR;
			cq[1] = (int)offs;
			cq[2] = (int)len;

			if (wrall(t->fd, cq, sizeof cq) < 0 || rdall(t->fd, rep, sizeof rep) < 0 || rdall(t->fd, b, len) < 0) {
				free(b);
				return ESRCH;
			}

			guest_write(buf, b, len);
		}

		free(b);
		w32(piod + 12, len); /* piod_len = bytes transferred */
		*prv = 0;
		return rep[0];
	}

	if (op == PT_READ_I || op == PT_READ_D) {
		if (wrall(t->fd, req, sizeof req) < 0 || rdall(t->fd, rep, sizeof rep) < 0)
			return ESRCH;

		*prv = (long)(int32_t)rep[1];
		return rep[0]; /* NetBSD returns the word */
	}

	if (op == PT_WRITE_I || op == PT_WRITE_D) {
		if (wrall(t->fd, req, sizeof req) < 0 || rdall(t->fd, rep, sizeof rep) < 0)
			return ESRCH;

		*prv = 0;
		return rep[0];
	}

	return EINVAL;
}

/* ======= LWP scheduling (real host threads + the GIL) =================== *
 * A guest LWP is a thread of guest execution sharing the ONE guest page table
 * with every other LWP -- threads share memory for free, the hard part in a
 * real kernel and trivial here.  Each LWP runs on its own real host pthread
 * (see _lwp_create); a single global interpreter lock, the GIL (apsim_lwp.c),
 * serializes them so only one interprets guest code at a time, and it is
 * dropped around a blocking host syscall and at a periodic preemption tick so
 * siblings get to run.  A blocking _lwp_park sleeps the calling host thread on
 * the LWP's condvar until an unpark or timeout; on wake the LWP's R[0]/carry
 * are set so it resumes past the chmk.  Single-LWP processes never contend the
 * GIL, so the periodic preemption yield is skipped entirely when Nlwp == 1
 * (the PREEMPT_SLICE countdown still runs but the hand-off is a no-op).
 */

_Thread_local uint32_t NB_lwp_private; /* _lwp_setprivate TCB pointer (TLS), per-LWP */
uint32_t NB_lwpctl;		  /* _lwp_ctl per-LWP fast-info area (guest addr) */

/* Each guest LWP is a real host thread; its live execution context (R[]/CC and
 * the per-LWP signal state) lives in that thread's _Thread_local storage, so glwp
 * holds only the scheduling bookkeeping and the wake condvar.  start_* is the
 * one-shot machine context a freshly _lwp_create'd thread copies into its TLS
 * before it starts interpreting.
 */

struct glwp Lwp[NLWP];
_Thread_local struct glwp *Cur; /* the LWP this host thread runs (per-thread) */
int LidNext = 1;

_Thread_local int PreemptCtr = PREEMPT_SLICE; /* countdown to the next yield tick */
