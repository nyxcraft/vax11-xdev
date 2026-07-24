#include "apsim.h"

/*
 * apsim_lwp.c -- LWP scheduling: the threading model and the GIL.
 *
 * LWP (Light-Weight Process) is NetBSD's kernel-thread primitive -- one guest
 * thread of execution.  apsim runs each guest LWP on its own real host pthread
 * (spawned by _lwp_create), all sharing the single guest address space.
 *
 * GIL (Global Interpreter Lock), as in CPython: one lock the host threads take
 * turns holding so that only one interprets guest code at any instant.  A
 * thread drops it while parked or blocked in a host syscall, so a sibling can
 * run.  This file holds the GIL primitives, the per-LWP park/unpark/wait
 * scheduling, and LWP create/exit; the _lwp_* syscalls that drive them live in
 * apsim_syscall.c.
 */

/* ---- the GIL (global interpreter lock) --------------------------------- *
 * One host thread runs each guest LWP, but exactly one thread interprets guest
 * code at any instant: the one holding the GIL.  A thread holds it while it
 * touches guest memory, the fd table, or any shared simulator state, and drops
 * it only while parked or blocked in a host syscall on the guest's behalf.
 * That single serialization keeps the interpreter's own data race-free without
 * per-structure locks, and a thread blocked in the kernel (GIL dropped) lets a
 * sibling run -- which is exactly what the old cooperative scheduler could not
 * do across a blocking syscall.
 *
 * gil_take/gil_drop are the raw acquire/release; gil_yield is the preemption
 * hand-off (drop so a waiter runs, then re-acquire -- but only once the waiter
 * has actually taken it, via the generation counter, so a CPU-bound LWP can't
 * starve its siblings).  pthread_cond_wait on Gil_mtx is also how a parked LWP
 * blocks (see lwp_park_wait), so all three share one mutex + condvar.
 */

pthread_mutex_t Gil_mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t Gil_cond = PTHREAD_COND_INITIALIZER;
int Gil_held = 0;	   /* a thread currently holds the GIL */
int Gil_want = 0;	   /* threads blocked trying to take it */
unsigned long Gil_gen = 0; /* bumped on every acquire (hand-off proof) */

void
gil_take(void)
{
	pthread_mutex_lock(&Gil_mtx);

	while (Gil_held) {
		Gil_want++;
		pthread_cond_wait(&Gil_cond, &Gil_mtx);
		Gil_want--;
	}

	Gil_held = 1;
	Gil_gen++;
	pthread_cond_broadcast(&Gil_cond);
	pthread_mutex_unlock(&Gil_mtx);
}

void
gil_drop(void)
{
	pthread_mutex_lock(&Gil_mtx);
	Gil_held = 0;
	pthread_cond_broadcast(&Gil_cond);
	pthread_mutex_unlock(&Gil_mtx);
}

void
gil_yield(void)
{
	pthread_mutex_lock(&Gil_mtx);

	if (Gil_want) { /* someone is waiting: hand off */
		unsigned long g = Gil_gen;

		Gil_held = 0;
		pthread_cond_broadcast(&Gil_cond);

		while (Gil_gen == g)
			pthread_cond_wait(&Gil_cond, &Gil_mtx); /* they took it */

		while (Gil_held) {
			Gil_want++;
			pthread_cond_wait(&Gil_cond, &Gil_mtx);
			Gil_want--;
		}

		Gil_held = 1;
		Gil_gen++;
		pthread_cond_broadcast(&Gil_cond);
	}

	pthread_mutex_unlock(&Gil_mtx);
}

/* Drop the GIL around a host call that may block indefinitely on the guest's
 * behalf, so siblings run meanwhile.  No-op when this is the only LWP.
 */

void
gil_block_enter(void)
{
	if (Nlwp > 1)
		gil_drop();
}

void
gil_block_leave(void)
{
	if (Nlwp > 1)
		gil_take();
}

/* Blocking waitpid with the GIL dropped: a caught signal interrupts it (EINTR),
 * which the generic ERESTART filter then handles like any other blocking call.
 */

int
blk_waitpid(pid_t pid, int *st, int opts)
{
	int r, se;

	gil_block_enter();
	r = (int)waitpid(pid, st, opts);
	se = errno;
	gil_block_leave();
	errno = se;
	return r;
}

pthread_condattr_t Cond_attr; /* monotonic-clock condvars (park deadlines) */

void
lwp_cond_init(pthread_cond_t *c)
{
	pthread_cond_init(c, &Cond_attr);
}

int64_t
lwp_now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

struct glwp *
lwp_by_lid(int lid)
{
	int i;

	for (i = 0; i < NLWP; i++)

		if (Lwp[i].state && Lwp[i].lid == lid)
			return &Lwp[i];

	return 0;
}

void
lwp_main_init(void)
{
	 /* adopt the running thread as LWP 1 */

	if (Cur)
		return;

	pthread_condattr_init(&Cond_attr);
	pthread_condattr_setclock(&Cond_attr, CLOCK_MONOTONIC);
	memset(&Lwp[0], 0, sizeof Lwp[0]);
	Lwp[0].lid = 1;
	Lwp[0].state = LWP_RUN;
	Lwp[0].deadline = -1;
	Lwp[0].waitlid = -1;
	lwp_cond_init(&Lwp[0].cond);
	Lwp[0].th = pthread_self();
	Cur = &Lwp[0];
	Nlwp = 1;
	LidNext = 2;
}

struct glwp *
lwp_alloc(void)
{
	int i; /* called under the GIL */

	for (i = 0; i < NLWP; i++)

		if (Lwp[i].state == LWP_FREE) {
			memset(&Lwp[i], 0, sizeof Lwp[i]);
			Lwp[i].lid = LidNext++;
			Lwp[i].deadline = -1;
			Lwp[i].waitlid = -1;
			lwp_cond_init(&Lwp[i].cond);
			return &Lwp[i];
		}

	return 0;
}

/* Is a signal deliverable on THIS LWP right now (pending and not blocked here)?
 * A parked LWP that sees one wakes with EINTR so the exec loop can deliver it.
 */

int
sig_deliverable_here(void)
{
	int s;

	if (!SigRaised)
		return 0;

	for (s = 1; s < 32; s++) {
		if (Gsigmask & sigbit(s))
			continue;

		if (Pending[s] || Cur->tpending[s])
			return 1; /* process- or thread-directed */
	}

	return 0;
}

/* Block Cur until it is unparked, its timed deadline passes, or a signal is
 * deliverable here.  Entered holding the GIL; returns holding it.  Result: 0 on
 * unpark/wait-done, else errno (ETIMEDOUT / EINTR).  The GIL is dropped while
 * asleep so siblings run; a 50 ms poll cap re-checks SigRaised (async handlers
 * cannot signal a condvar) so an all-parked process still wakes to deliver.
 */

int
lwp_park_wait(void)
{
	int err = 0;

	pthread_mutex_lock(&Gil_mtx);
	Gil_held = 0;
	pthread_cond_broadcast(&Gil_cond); /* release the GIL */

	for (;;) {
		struct timespec ts;
		int64_t now, wake;

		if (Cur->state != LWP_PARK) {
			err = Cur->wake_err;
			break;
		} /* unparked / wait satisfied */

		if (sig_deliverable_here()) {
			Cur->state = LWP_RUN;
			err = EINTR;
			break;
		}

		now = lwp_now_ms();
		wake = now + 50;

		if (Cur->deadline >= 0) {
			if (Cur->deadline <= now) {
				Cur->state = LWP_RUN;
				err = ETIMEDOUT;
				break;
			}

			if (Cur->deadline < wake)
				wake = Cur->deadline;
		}

		ts.tv_sec = wake / 1000;
		ts.tv_nsec = (wake % 1000) * 1000000L;
		pthread_cond_timedwait(&Cur->cond, &Gil_mtx, &ts);
	}

	while (Gil_held) {
		Gil_want++;
		pthread_cond_wait(&Gil_cond, &Gil_mtx);
		Gil_want--;
	}

	Gil_held = 1;
	Gil_gen++;
	pthread_cond_broadcast(&Gil_cond); /* re-take the GIL */
	pthread_mutex_unlock(&Gil_mtx);
	return err;
}

/* Wake a specific parked LWP with a result.  Safe to call holding the GIL flag
 * (it takes Gil_mtx, which the sleeper releases inside its timedwait).
 */

void
lwp_wake(struct glwp *t, int err)
{
	pthread_mutex_lock(&Gil_mtx);

	if (t->state == LWP_PARK) {
		t->state = LWP_RUN;
		t->wake_err = err;
		pthread_cond_signal(&t->cond);
	}

	pthread_mutex_unlock(&Gil_mtx);
}

void
lwp_wake_waiters(int dead_lid)
{ 
	/* an LWP exited: wake _lwp_wait blockers */
	int i;

	pthread_mutex_lock(&Gil_mtx);

	for (i = 0; i < NLWP; i++) {
		struct glwp *l = &Lwp[i];

		if (l->state == LWP_PARK && l->waitlid >= 0 && (l->waitlid == 0 || l->waitlid == dead_lid)) {
			if (l->waitdep)
				w32(l->waitdep, (uint32_t)dead_lid);

			l->state = LWP_RUN;
			l->wake_err = 0;
			l->waitlid = -1;
			pthread_cond_signal(&l->cond);
		}
	}

	pthread_mutex_unlock(&Gil_mtx);
}

void
lwp_unpark_lid(int lid)
{ 
	/* wake a parked LWP, or leave a token */
	struct glwp *t = lwp_by_lid(lid);

	if (!t)
		return;

	pthread_mutex_lock(&Gil_mtx);

	if (t->state == LWP_PARK && t->waitlid < 0) {
		t->state = LWP_RUN;
		t->wake_err = 0;
		pthread_cond_signal(&t->cond);
	}
	else
		t->unpark = 1;

	pthread_mutex_unlock(&Gil_mtx);
}

/* Rouse a target LWP so it notices a thread-directed signal we just set in its
 * tpending[].  Called holding the GIL, so the target is not running guest code:
 * it is parked (condvar-wake it with EINTR), blocked in a host syscall
 * (WAKESIG interrupts it), or waiting for the GIL (it will deliver when it next
 * runs).  Its lwp_park_wait re-checks sig_deliverable_here, so a target that
 * parks right after this still sees the pending signal -- no lost wakeup.
 */

void
lwp_poke(struct glwp *t)
{
	if (t == Cur)
		return; /* self: delivered at our own next boundary */

	pthread_mutex_lock(&Gil_mtx);

	if (t->state == LWP_PARK) {
		t->state = LWP_RUN;
		t->wake_err = EINTR;
		pthread_cond_signal(&t->cond);
	}

	pthread_mutex_unlock(&Gil_mtx);
	pthread_kill(t->th, WAKESIG); /* interrupt a host syscall if it is in one */
}

/* Entry point for a freshly _lwp_create'd host thread: load the start context
 * into this thread's TLS, take the GIL, and interpret.  Never returns (the
 * guest's _lwp_exit ends the thread via pthread_exit).
 */

void *
lwp_thread_main(void *arg)
{
	struct glwp *l = arg;
	int i;

	for (i = 0; i < 16; i++)
		R[i] = l->start_R[i];

	CC_N = l->start_cc[0];
	CC_Z = l->start_cc[1];
	CC_V = l->start_cc[2];
	CC_C = l->start_cc[3];
	NB_lwp_private = l->start_priv;
	Gsigmask = l->start_sigmask;
	Cur = l;
	LDBG("thread start lid=%d\n", l->lid);
	gil_take();
	exec();
	return 0;
}

/* fork() duplicates only the calling thread; the child inherits a stale LWP
 * table and a GIL that vanished siblings may have left mid-operation.  Rebuild
 * the child's world as a single LWP (this thread = the sole LWP, keeping its
 * TLS context) with a fresh GIL it already holds.  Safe because every apsim
 * touch of shared state happens under the GIL, so at fork no sibling is inside
 * malloc/guest-memory -- they are only in a kernel block or a condvar wait.
 */

void
lwp_fork_child_reset(void)
{
	int i;
	struct glwp keep = *Cur;

	pthread_mutex_init(&Gil_mtx, 0);
	pthread_cond_init(&Gil_cond, 0);
	Gil_held = 1;
	Gil_want = 0;
	Gil_gen = 0;

	for (i = 0; i < NLWP; i++) {
		Lwp[i].state = LWP_FREE;
	}

	memset(&Lwp[0], 0, sizeof Lwp[0]);
	Lwp[0] = keep;
	Lwp[0].lid = 1;
	Lwp[0].state = LWP_RUN;
	Lwp[0].deadline = -1;
	Lwp[0].waitlid = -1;
	Lwp[0].unpark = 0;
	Lwp[0].detached = 0;
	Lwp[0].th = pthread_self();
	lwp_cond_init(&Lwp[0].cond);
	Cur = &Lwp[0];
	Nlwp = 1;
	LidNext = 2;
}

/* Any signal pending anywhere -- process-directed (Pending[]) or thread-directed
 * to some live LWP (its tpending[]).  Keeps the SigRaised gate hot so a signal
 * left pending here (blocked, or destined for another LWP) still gets delivered:
 * two signals arriving together (a subshell's SIGCHLD racing a kill) used to
 * orphan the second.  Called under the GIL, so reading Lwp[] is safe.
 */

int
sigs_pending_any(void)
{
	int i, s;

	for (s = 1; s < 32; s++)

		if (Pending[s])
			return 1;

	for (i = 0; i < NLWP; i++) {
		if (Lwp[i].state == LWP_FREE)
			continue;

		for (s = 1; s < 32; s++)

			if (Lwp[i].tpending[s])
				return 1;
	}

	return 0;
}

/* Deliver at most one pending, unblocked signal between instructions.  Thread-
 * directed signals (_lwp_kill / pthread_kill to THIS LWP) take priority over
 * process-directed ones, and each LWP only delivers signals its own mask leaves
 * unblocked -- so a process-directed signal blocked here is picked up by a
 * sibling that leaves it unblocked (POSIX per-thread masks).
 */

void
deliver_signals(void)
{
	int s;

	SigRaised = 0;

	for (s = 1; s < 32; s++) { /* thread-directed, this LWP */
		if (!Cur->tpending[s])
			continue;

		if (Gsigmask & sigbit(s))
			continue; /* blocked here: leave pending for us */

		Cur->tpending[s] = 0;

		if (Traced && s != 9) {
			if (PtInjectSig == s) {
				PtInjectSig = 0;
				deliver_one(s);
			}
			else
				trace_stop(s);
		}
		else
			deliver_one(s);

		if (sigs_pending_any())
			SigRaised = 1;

		return;
	}

	for (s = 1; s < 32; s++) { /* process-directed */
		if (!Pending[s])
			continue;

		if (Gsigmask & sigbit(s))
			continue; /* blocked: a sibling will take it */

		Pending[s] = 0;

		if (Traced && s != 9) {
			if (PtInjectSig == s) {
				PtInjectSig = 0;
				deliver_one(s);
			}
			else
				trace_stop(s);
		}
		else
			deliver_one(s);

		if (sigs_pending_any())
			SigRaised = 1;

		return;
	}

	if (sigs_pending_any())
		SigRaised = 1; /* nothing deliverable here; keep the gate hot */
}

/* Restore the interrupted context on signal return (sentinel `ret`, or an
 * explicit sigreturn(2)).  r0..r11 come from the saved frame; for the reliable
 * path the CPU/mask state comes from the (possibly handler-edited) sigcontext
 * at scp, so sigreturn honors changes to sc_pc/sc_sp/sc_mask.
 */

void
do_sigreturn(uint32_t scp)
{
	int k;

	if (SigDepth <= 0)
		die("signal return with no saved context (pc=0x%08x)", R[PC]);

	SigDepth--;

	for (k = 0; k < 12; k++)
		R[k] = SigSave[SigDepth].r[k]; /* r0..r11 */

	if (scp) {			       /* 4.2 reliable */
		Gonstack = (int)r32(scp + 0);
		Gsigmask = r32(scp + 4);
		R[SP] = r32(scp + 8);
		R[FP] = r32(scp + 12);
		R[AP] = r32(scp + 16);
		R[PC] = r32(scp + 20);
		unpack_ps(r32(scp + 24));
	}
	else { /* 4.1 one-shot */
		R[SP] = SigSave[SigDepth].r[SP];
		R[FP] = SigSave[SigDepth].r[FP];
		R[AP] = SigSave[SigDepth].r[AP];
		R[PC] = SigSave[SigDepth].r[PC];
		CC_N = SigSave[SigDepth].n;
		CC_Z = SigSave[SigDepth].z;
		CC_V = SigSave[SigDepth].v;
		CC_C = SigSave[SigDepth].c;
		Gsigmask = SigSave[SigDepth].oldmask;
	}

	SigRaised = 1; /* a signal blocked during the handler may now deliver */
}

/* Route an emulated CPU fault/trap to a guest handler.  Returns 1 if a handler
 * is installed (and the signal is not blocked) -- the caller aborts the current
 * instruction and the main loop delivers the signal (SIGILL/SIGTRAP/SIGFPE).
 * Returns 0 otherwise, so the caller reports the fault and halts; that way
 * genuine emulation gaps (unimplemented opcodes) stay visible.
 */

int
raise_fault(int s)
{
	if (s > 0 && s < 32 && Traced && !(Gsigmask & sigbit(s))) {
		/* under a debugger, a CPU fault (planted bpt, SIGILL/SEGV/...) is a
		 * trace event even with no guest handler: deliver_signals routes it
		 * to trace_stop.  R[PC] already points past the trapping insn.
		 */
		GSI[s].addr = R[PC];
		GSI[s].code = 1;
		Pending[s] = 1;
		SigRaised = 1;
		return 1;
	}

	if (s > 0 && s < 32 && Gsig[s] > 1 && !(Gsigmask & sigbit(s))) {
		GSI[s].code = 1;     /* generic subcode: ILL_ILLOPC / TRAP_BRKPT /
				      * FPE_INTDIV / BUS_ADRALN / SEGV_MAPERR are
				      * all 1 -- the plausible default per signal
				      */
		GSI[s].addr = R[PC]; /* mid-instruction, close enough for si_addr */
		GSI[s].pid = 0;
		GSI[s].uid = 0;
		GSI[s].status = 0;
		Pending[s] = 1;
		SigRaised = 1;
		return 1;
	}

	return 0;
}

/* map a guest path to a host path under Root (static rotating buffers) */
/* Re-root absolute symlinks: a guest tree extracted from a real distribution
 * is full of links like /usr/libexec/ld.elf_so -> /libexec/ld.elf_so, whose
 * targets must resolve under APSIM_ROOT (as chroot would), not on the host.
 * The host kernel handles relative links naturally; only an absolute target
 * needs rewriting.  Iterate for chains; give up (leave the path as-is) after
 * a few hops or on any non-link.
 */

void
reroot_links(char *b, size_t bsz)
{
	char t[1024];
	ssize_t n;
	int hops;

	if (!Root)
		return;

	if (!strncmp(b, "/dev/", 5))
		return; /* host devices stay host devices --
			 * /dev/stdin itself is an absolute
			 * symlink (/proc/self/fd/0) that
			 * must resolve on the host
			 */

	for (hops = 0; hops < 8; hops++) {
		n = readlink(b, t, sizeof t - 1);

		if (n <= 0 || t[0] != '/')
			return;

		t[n] = 0;
		snprintf(b, bsz, "%s%s", Root, t);
	}
}

/* hostpath_nf: root-map WITHOUT resolving a final absolute symlink -- for the
 * l-family and link-manipulating syscalls (lstat/readlink/unlink/rename/...),
 * which must operate on the link itself; rerooting there would, e.g., make a
 * guest unlink() of a symlink delete its target.
 */

char *
hostpath_nf(uint32_t gva)
{
	static char bufs[4][2048];
	static int bi;
	char *b = bufs[bi = (bi + 1) & 3];
	char g[1024];
	int i = 0;

	while (i < 1023) {
		char c = rb(gva++);

		g[i++] = c;

		if (!c)
			break;
	}

	g[i] = 0;

	/* device files pass through to the host (the controlling terminal,
	 * /dev/null, etc.) rather than being rewritten under the guest root --
	 * curses/rogue open /dev/tty for their raw-mode terminal I/O
	 */

	if (!strncmp(g, "/dev/", 5))
		snprintf(b, 2048, "%s", g);
	else if (Root && g[0] == '/')
		snprintf(b, 2048, "%s%s", Root, g);
	else
		snprintf(b, 2048, "%s", g);

	return b;
}

char *
hostpath(uint32_t gva)
{
	char *b = hostpath_nf(gva);

	reroot_links(b, 2048);
	return b;
}

/* map a host-side C string through the same guest-root rule (loader paths
 * like a PT_INTERP's /libexec/ld.elf_so, which never sat in guest memory)
 */

char *
hostpath_s(const char *g)
{
	static char b[2048];

	if (!strncmp(g, "/dev/", 5))
		snprintf(b, 2048, "%s", g);
	else if (Root && g[0] == '/') {
		snprintf(b, 2048, "%s%s", Root, g);
		reroot_links(b, 2048);
	}
	else
		snprintf(b, 2048, "%s", g);

	return b;
}

/* read a guest C string verbatim (no root mapping); rotating buffers */

char *
gstr(uint32_t gva)
{
	static char bufs[2][1024];
	static int gi;
	char *b = bufs[gi ^= 1];
	int i = 0;

	while (i < 1023) {
		char c = rb(gva++);

		b[i++] = c;

		if (!c)
			break;
	}

	b[i] = 0;
	return b;
}
