/*
 * apsim.h -- the shared interface for the apsim VAX simulator.
 *
 * What apsim does: run unmodified VAX Unix binaries (4.xBSD through NetBSD 10)
 * on a modern Linux host by interpreting VAX machine instructions and turning
 * the guest's system calls into host system calls.  Terms that recur through
 * the code:
 *   guest / host  the guest is the emulated VAX program (32-bit); the host is
 *                 this Linux process that runs it.
 *   chmk          "change mode to kernel" -- the VAX syscall trap instruction.
 *                 apsim catches each chmk and services it as a host syscall.
 *   a.out         the classic Unix executable format the guest binaries use
 *                 (ELF too, for NetBSD).
 *   LWP           Light-Weight Process: a guest thread of execution (NetBSD's
 *                 kernel-thread primitive).  Each guest LWP runs on its own
 *                 real host pthread.
 *   GIL           Global Interpreter Lock (as in CPython): one lock the host
 *                 threads take turns holding, so only one interprets guest
 *                 code at a time; dropped around blocking syscalls so a
 *                 sibling can run.  See apsim_lwp.c.
 *   softfloat     VAX F/D/G/H floating point done bit-exactly in software
 *                 (vaxfp.h) -- no host float is used, so results match a real
 *                 VAX on every host.
 *
 * apsim is built from several separately-compiled translation units
 * (apsim_core.c -- the machine: memory, registers, decode, exec loop, FP,
 * vector; and apsim_signal/lwp/io/syscall/call/load.c -- the kernel-side
 * subsystems; apsim.c -- main()).  This header is what they share: the host
 * includes, the guest-machine macros and types, the file-scope state, and the
 * cross-module function prototypes.  The ISA/softfloat tables (vaxisa.h /
 * vaxfp.h) are NOT included here -- only apsim_core.c uses them, so Optab and
 * friends stay a single instance.
 */

#ifndef APSIM_H
#define APSIM_H

/* Expose the GNU/BSD/POSIX.1-2008 library surface this emulator uses (pipe2,
 * and -- were we ever to build with a strict-ISO -std -- openat and the whole
 * *at family, strdup, pread, the AT_, O_ and CLD_ constants ...).  Must precede
 * any system header; apsim.h is the first include in every translation unit.
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <sys/prctl.h> /* PR_SET_NAME: guest program name -> /proc comm (ps) */
#include <sys/ipc.h>   /* SysV IPC (VAX11_UNIVERSE=svr2): msgsys/semsys/shmsys */
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <poll.h>	 /* NetBSD personality: poll passthrough */
#include <sys/syscall.h> /* NetBSD personality: host getdents64 for __getdents30 */
#include <sys/statvfs.h> /* NetBSD personality: statvfs/getvfsstat */
#include <sys/random.h>	 /* getrandom: seed the ptrace channel nonce */
#include <pthread.h>	 /* one host thread per guest LWP + the GIL */
#include <limits.h>

/* Enforce the documented platform contract (README: a little-endian LP64 Linux
 * host) at COMPILE time, so an unsupported build fails clearly here instead of
 * miscompiling silently.  The guest-memory model, the ISA cores, and the syscall
 * ABI all assume 8-bit bytes, exact-width 32/64-bit integers, LP64
 * pointers/longs, 64-bit file offsets, two's-complement signedness, and a
 * little-endian host. */
_Static_assert(CHAR_BIT == 8, "apsim requires 8-bit bytes");
_Static_assert(sizeof(uint32_t) == 4 && sizeof(uint64_t) == 8,
	       "apsim requires exact-width 32- and 64-bit integers");
_Static_assert(sizeof(void *) == 8 && sizeof(long) == 8, "apsim requires an LP64 host");
_Static_assert(sizeof(off_t) >= 8,
	       "apsim requires 64-bit off_t (build 32-bit Linux with -D_FILE_OFFSET_BITS=64)");
_Static_assert((-1 & 3) == 3, "apsim requires two's-complement signed integers");
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "apsim requires a little-endian host");
#endif

/* glibc no longer defines union semun; declare it for semctl(). */
union semun_h {
	int val;
	struct semid_ds *buf;
	unsigned short *array;
};

/* ===================================================================== *
 * Shared machine constants, grouped by subsystem.  Constants private to one
 * translation unit live in that .c (e.g. the NetBSD termios/sgtty tables in
 * apsim_io.c, the auxv tags and a.out magics in apsim_load.c), not here.
 * ===================================================================== */

/* -- operand type widths -- */
#define TYPB 0
#define TYPW 1
#define TYPL 2

/* -- LWP scheduling (real host threads + the GIL); LDBG is the LWP trace macro -- */
#define NLWP 64
#define LWP_FREE 0
#define LWP_RUN 1
#define LWP_PARK 2
#define LWP_ZOMB 3
#define PREEMPT_SLICE 20000 /* instructions between GIL hand-off checks */
#define LDBG(...)                                                        \
	do {                                                             \
		if (LwpDbg) {                                            \
			fprintf(stderr, "[lwp pid=%d] ", (int)getpid()); \
			fprintf(stderr, __VA_ARGS__);                    \
		}                                                        \
	}                                                                \
	while (0)
/* -- register-file indices (R[]) -- */
#define AP 12
#define FP 13
#define SP 14
#define PC 15
#define PCRING_N 16 /* g_pcring[]: recent-PC history ring for diagnostics */

/* -- guest memory: sparse 2-level page table over the 4 GB VA space -- */
#define PGBITS 12
#define PGSZ (1u << PGBITS)
#define PGMASK (PGSZ - 1)
#define L1BITS 10
#define L2BITS (32 - PGBITS - L1BITS) /* 10 */

/* -- upper bound on any single guest-driven host allocation -- */
#define GIOMAX (16u * 1024 * 1024) /* 16 MiB; comfortably covers real guest I/O */

/* -- signals -- */
#define WAKESIG (SIGRTMIN + 2)	    /* RT signal that only EINTRs a target LWP */
#define SIG_MAXNEST 16		    /* SigSave[] nesting depth */
#define SIG_RET_MAGIC 0xfffffffeu   /* sentinel return PC = "signal return" */
#define sigbit(s) (1u << ((s) - 1)) /* BSD sigmask(s) */

/* -- ptrace channel wire op-codes (both ends are the same apsim) -- */
#define PT_TRACE_ME 0
#define PT_READ_I 1
#define PT_READ_D 2
#define PT_WRITE_I 4
#define PT_WRITE_D 5
#define PT_CONTINUE 7
#define PT_KILL 8
#define PT_DETACH 10
#define PT_IO 11
#define PT_STEP 32
#define PT_GETREGS 33
#define PT_SETREGS 34
#define PT_MSG_STOP 0x53544f50 /* "STOP" */
#define PT_CH_IOR 0x100 /* channel-only: bulk read from tracee mem */
#define PT_CH_IOW 0x101 /* channel-only: bulk write to tracee mem */
#define PT_TRACEES 16 /* Tracee[]/PtFd[] fan-out */

/* -- kqueue and /proc scanning -- */
#define KQ_MAX 8
#define KQEV_MAX 32
#define KP2_SZ 680	   /* struct kinfo_proc2 size (KERN_PROC2) */
#define KP_OBSD_SZ 608	   /* OpenBSD struct kinfo_proc size (KERN_PROC) */
#define NB_STATVFS_SZ 3268 /* struct statvfs90 size */
#define UL_FS_DATA_SZ 2560 /* Ultrix struct fs_data; its header pins the size */

/* -- SysV IPC -- */
#define SHMATT_MAX 16

/* -- BSD terminal ioctl codes (4.x compat tty path) -- */
#define B_TIOCGETP 0x7408
#define B_TIOCSETP 0x7409
#define B_TIOCSETN 0x740a
#define B_TIOCFLUSH 0x7410
#define B_TIOCGWINSZ 0x7468 /* _IOR('t',104): 4.3+ curses window-size query */
#define B_TIOCSPGRP 0x7476  /* _IOW('t',118): set tty foreground process group */
#define B_TIOCGPGRP 0x7477  /* _IOR('t',119): get tty foreground process group */

/* ---- shared types (cross-module; the ISA/FP types live in apsim_core.c) - */
struct glwp {
	int lid;
	/* state is read by GIL-holding threads (lwp_alloc/lwp_by_lid/
	 * sigs_pending_any) while a PARKED thread writes its own LWP_RUN holding
	 * only Gil_mtx (not the GIL) -- disjoint locks, so make it atomic to keep
	 * the read/write defined rather than a C11 data race. */
	_Atomic int state;
	int unpark;	  /* unpark token: an unpark arrived before the park */
	int64_t deadline; /* timed-park absolute wake (ms), -1 = none */
	int detached;
	int waitlid;
	uint32_t waitdep;		    /* _lwp_wait: target lid (0=any, -1=plain park), &departed */
	int wake_err;			    /* park/wait result handed to the sleeping thread */
	_Atomic sig_atomic_t tpending[32]; /* thread-directed pending signals (_lwp_kill) */
	pthread_t th;			    /* the host thread running this LWP */
	pthread_cond_t cond;		    /* signaled to wake this LWP (unpark / wait done) */
	int cond_ready;			    /* 1 once `cond` is an initialized object (so a
					     * recycled slot destroys it before re-init, and
					     * a fork child's inherited copies are not touched) */
	uint32_t start_R[16];
	int start_cc[4];
	uint32_t start_priv, start_sigmask;
};

struct gsiginfo {
	int32_t code, pid, uid, status, utime, stime;
	uint32_t addr;
};

struct shmatt {
	uint32_t gva, npg;
	unsigned char *host;
	int id;
};

struct tracee {
	int pid, fd, stopped, stopsig, stopcode, stepping;
};

struct dirsnap {
	int fd;
	unsigned char *buf;
	long len, off;
};

struct hostproc {
	int pid, ppid, pgrp, sess, tty;
	char st;
	char comm[32];
	unsigned long long utime, stime, starttime;
};

struct kqev {
	int live;
	uint32_t ident, filter, flags, fflags, udata;
	off_t vsize;
	time_t vmtime;
	nlink_t vnlink;
	int64_t tnext_ms, tival_ms;
};

struct kq {
	int fd;
	struct kqev ev[KQEV_MAX];
};

struct sigsave {
	uint32_t r[16];
	int n, z, v, c;
	uint32_t psw; /* PSW trap enables of the interrupted context */
	uint32_t scp;
	uint32_t oldmask;
};

/* PSW trap-enable bits, in their architectural PSL positions (vax/psl.h).
 * These are per-LWP state exactly like the condition codes: they live in the
 * PSW, are saved in a CALL frame, restored by RET, and carried in the PSL of a
 * signal's mcontext.  T is the trace enable; the other three arm the three
 * optional arithmetic exceptions.  With all four clear -- which is how a
 * process starts and what ordinary code leaves them at -- behaviour is
 * unchanged from not modelling them at all.
 */
#define PSW_T 0x10  /* trace: fault before the instruction after the next one */
#define PSW_IV 0x20 /* integer overflow -> trap  */
#define PSW_FU 0x40 /* floating underflow -> fault */
#define PSW_DV 0x80 /* decimal overflow -> trap  */
#define PSW_TRAPS (PSW_T | PSW_IV | PSW_FU | PSW_DV)

/* ---- file-scope state (defined once across the .c files) --------------- */
extern _Thread_local int CC_N, CC_Z, CC_V, CC_C;
extern _Thread_local uint32_t PswTrap; /* PSW_T/IV/FU/DV, in PSL bit positions */
extern _Thread_local uint32_t PswTP;   /* PSL<TP>: a trace fault is pending */
extern _Thread_local int Gonstack;
extern _Thread_local int PreemptCtr;
extern _Thread_local int SigDepth;
extern _Thread_local int Susp_pending;
extern _Thread_local int TraceStep;
extern _Thread_local struct glwp *Cur;
extern _Thread_local struct sigsave SigSave[SIG_MAXNEST];
extern _Thread_local uint32_t AltSp;	 /* derived TOP of the alt stack, 0 = none */
extern _Thread_local uint32_t AltBase;	 /* ss_sp exactly as the guest gave it */
extern _Thread_local uint32_t AltSize;	 /* ss_size exactly as the guest gave it */
extern _Thread_local uint32_t ChmkPC;
extern _Thread_local uint32_t Gsigmask;
extern _Thread_local uint32_t NB_lwp_private;
extern _Thread_local uint32_t R[16];
extern _Thread_local uint32_t Susp_mask;
extern const char *Progname;
extern const char *Root;
extern int Dir42;
extern int Dir44;
extern int ForceNetbsd;
extern int Gil_held;
extern int Gil_want;
extern int Gnet;
extern int Gptrace;
extern int Gsig_onstack[32];
extern int Gsig_reliable[32];
extern int Guid, Ggid;
extern int Kern, KernAuto, DirfmtExplicit;
extern int K44;	     /* VAX11_UNIVERSE=4.4: the 4.4BSD renumbering (see apsim_syscall.c) */
extern int K44lite2; /* ...specifically Lite2, which respells shmsys and adds undelete */
extern int Knet2;    /* VAX11_UNIVERSE=net2: 4.4's numbering before the 188-204 move */
extern int Knetbsd;
extern int Kopenbsd; /* VAX11_UNIVERSE=openbsd[elf]: OpenBSD/vax (2.7-5.4).  4.4-lineage
		      * but OpenBSD's own heavy renumbering (gettimeofday 67, select 71,
		      * pipe 263, sigaction 46, ...); a.out (MID_VAX) 2.7-5.3, ELF 5.4 */
extern int Kobsd64;  /* VAX11_UNIVERSE=openbsd64: OpenBSD/vax 5.5-5.8, where time_t and
		      * ino_t went 64-bit -- widens struct stat (128 bytes) and every
		      * timeval/timespec.  Implies Kopenbsd for the syscall renumbering. */
extern int Ksvr2;
extern int Kultrix; /* VAX11_UNIVERSE=ultrix: 4.2BSD + DEC's own additions */
extern const char *Urelease; /* APSIM_ULTRIX: the release uname(2) reports */
extern int Ksys3;
extern int Kv8; /* VAX11_UNIVERSE=v8: Research UNIX 8th Ed -- Bell's V7/32V-lineage
		 * syscall numbering (select 38, mkdir 65, rmdir 64) over a 4.1 base */
extern int LidNext;
extern int LwpDbg;
extern int Nlwp;
extern int PtFdN;
extern int PtFd[PT_TRACEES + 2];
extern int PtInjectSig;
extern int PtListen;
extern int PtToTracer;
extern int PtTracerPid;
extern int Trace, TraceSys, Dbg;
extern int Traced;
extern int Vcr;
extern int Vlr;
extern int g_pcn;
extern int g_pcri;
extern pthread_cond_t Gil_cond;
extern pthread_condattr_t Cond_attr;
extern pthread_mutex_t Gil_mtx;
extern uint32_t Brk;
extern uint32_t Gsig[32];
extern uint32_t Gsig_flags[32];
extern uint32_t Gsig_mask[32];
extern uint32_t NB_interp_base;
extern uint32_t NB_lwpctl;
#define GMMAP_BASE 0x40000000u /* base of the anonymous-mmap bump arena */
extern uint32_t NB_mmap_next;
extern uint32_t NB_phdr_va, NB_phent, NB_phnum, NB_entry;
extern uint32_t NB_ps_strings;
extern uint32_t NbTramp[32];
extern uint32_t Shm_next;
extern uint32_t g_pc;
extern uint32_t g_pcring[PCRING_N];
extern uint32_t g_watch;
extern uint64_t Vmr;
extern uint64_t Vreg[16][64];
extern unsigned char **L1[1u << L1BITS];
extern unsigned long Gil_gen;
/* Written by the async signal catcher and read by every LWP thread, so these
 * cross a THREAD boundary as well as a handler boundary.  `volatile
 * sig_atomic_t' answers only the second question -- it makes the access
 * indivisible with respect to a handler on the same thread and says nothing
 * about another thread.  C11 atomics answer both, and on this platform they
 * remain safe to touch from a handler because they are lock-free.  Sequentially
 * consistent by default: a plain LOAD compiles to an ordinary move on x86-64,
 * which is what the interpreter loop does once per instruction, and only the
 * far rarer stores pay for the ordering. */
extern _Atomic sig_atomic_t Pending[32];
extern _Atomic sig_atomic_t SigRaised;
extern struct glwp Lwp[NLWP];
extern struct gsiginfo GSI[32];
extern struct shmatt Shmatt[SHMATT_MAX];
extern struct tracee Tracee[PT_TRACEES];
extern struct kq Kq[KQ_MAX];
extern struct dirsnap Dirs[64];

/* ---- cross-module function prototypes ---------------------------------- */
void core_init(void);
char *gstr(uint32_t gva);
char *hostpath(uint32_t gva);
char *hostpath_nf(uint32_t gva);
char *hostpath_s(const char *g);
char *iov_gather(uint32_t iovp, uint32_t iovc, long int *ptotal);
int blk_waitpid(pid_t pid, int *st, int opts);
int do_execve(uint32_t pathva, uint32_t argvva, uint32_t envpva);
int do_tty(int fd, uint32_t request, uint32_t argp);
int hostproc_scan(struct hostproc *hp, int max);
int lwp_park_wait(void);
int packed_digit(uint32_t addr, int len, int i);
int packed_sign_neg(uint32_t addr, int len);
int pt_is_internal(int fd);
int pt_tracer_op(int op, int pid, uint32_t addr, uint32_t data, long int *prv);
int pt_wait(int wpid, int *hst, int opts, int *rpid);
int put_guest_statvfs(uint32_t g, const char *hpath, int fd);
int put_ultrix_fs_data(uint32_t g, const char *hpath, int fd);
void mem_region_add(uint32_t lo, uint32_t hi); /* guest ranges touchable before first fault */
void mem_region_reset(void);
extern _Thread_local int InSyscall; /* suppress memory faults while marshalling
				    * this LWP's syscall arguments */
extern int MemChk;    /* enable guest memory-fault checking (set once loaded) */
extern _Thread_local int SyscallFault; /* this LWP's syscall named a bad address */
int raise_fault(int s);
int raise_trap(int s);
int raise_trap_code(int s, int code); /* raise_trap, naming si_code explicitly */
int semcmd_g2h(int c);
int shm_att_of(uint32_t va);
int sig_deliverable_here(void);
int sig_g2h(int g);
int sockaddr_g2h(uint32_t gaddr, struct sockaddr_storage *ss);
int sockopt_g2h(int lvl, int opt, int *hl, int *ho);
int wait_status_42(int st);
int64_t lwp_now_ms(void);
int64_t now_ms(void);
int64_t packed_to_i64(uint32_t addr, int len);
int64_t sext64(uint32_t v, int type);
struct dirsnap *dir_find(int fd);
struct glwp *lwp_alloc(void);
struct glwp *lwp_by_lid(int lid);
struct kq *kq_find(int fd);
uint16_t r16(uint32_t va);
uint32_t load_aout(const char *path);
uint32_t load_elf(const char *path);
uint32_t load_image(const char *path);
uint32_t map_gid(gid_t g);
uint32_t map_uid(uid_t u);
uint32_t maskby(uint32_t v, int type);
uint32_t pack_ps(void);
uint32_t r32(uint32_t va);
uint32_t setup_stack(int argc, char **argv, char **envp);
uint32_t setup_stack_nb(int argc, char **argv, char **envp);
uint32_t sysarg(uint32_t argbase, int i);
int va_valid(uint32_t va); /* is this guest VA mapped?  used by mincore(78) */
unsigned char rb(uint32_t va);
void *lwp_thread_main(void *arg);
void cvtlp(int64_t val, int len, uint32_t dst);
void deliver_one(int s);
void deliver_signals(void);
void dir_close(int fd);
void dir_open(int fd, const char *hp);
void do_call(uint32_t dest, uint32_t arglist, int is_calls, uint32_t argcount);
void do_ret(void);
void do_sigreturn(uint32_t scp);
void do_syscall(uint32_t code, uint32_t argbase);
void editpc(int len, uint32_t src, uint32_t patt, uint32_t dst);
void exec(void);
void fault(uint32_t va, const char *what);
void gil_block_enter(void);
void gil_block_leave(void);
void gil_drop(void);
void gil_take(void);
void gil_yield(void);
void guest_read(uint32_t va, void *dst, size_t n);
void guest_write(uint32_t va, const void *src, size_t n);
void install_signal_handlers(void);
void iov_scatter(uint32_t iovp, uint32_t iovc, char *b, long int n);
void ipcperm_g2h(uint32_t g, struct ipc_perm *p);
void kp2_fill(uint32_t g, const struct hostproc *h, uint32_t elemsz);
void kp_fill_obsd(uint32_t g, const struct hostproc *h, uint32_t elemsz);
void lwp_fork_child_reset(void);
void lwp_main_init(void);
void lwp_poke(struct glwp *t);
void lwp_unpark_lid(int lid);
void lwp_wake_waiters(int dead_lid);
void mem_reset(void);
void msqid_g2h(uint32_t g, struct msqid_ds *m);
void msqid_h2g(uint32_t g, const struct msqid_ds *m);
void pt_init_tracer_state(void);
void pt_seed_nonce(void);
void sig_pipe_init(void);
void put_guest_stat(uint32_t dst, struct stat *st);
void put_guest_stat42(uint32_t d, struct stat *st);
void put_guest_stat_obsd64(uint32_t d, struct stat *st);
void put_guest_stat_obsd32(uint32_t d, struct stat *st);
void put_guest_stat_obsd(uint32_t d, struct stat *st); /* picks 112/128 by Kobsd64 */
void put_guest_stat_nb30(uint32_t d, struct stat *st); /* NetBSD COMPAT_30 (278-280) */
void put_guest_stat44(uint32_t d, struct stat *st);
void put_guest_statfs44(uint32_t d, const struct statvfs *sv);
#define OBSD_STATFS_SIZE 562 /* OpenBSD struct statfs, sys/mount.h */
void put_guest_statfs_obsd(uint32_t d, const struct statvfs *sv, const char *mnton);
void put_guest_stat_nb(uint32_t d, struct stat *st);
void semid_h2g(uint32_t g, const struct semid_ds *s);
void setNZ(int32_t v);
void set_page(uint32_t va, unsigned char *p);
void clear_pages(uint32_t va, uint32_t len);
void shmid_h2g(uint32_t g, const struct shmid_ds *s);
void sig_suspend(uint32_t newmask);
void sockaddr_h2g(struct sockaddr *sa, uint32_t gaddr, uint32_t glenp);
void susp_restore(void);
void sync_sigign(int s);
void sync_tty_sigs(void);
void syscall_ret(uint32_t v1, uint32_t v2, int err);
void trace_reopen(void);
void trace_stop(int gsig);
void unpack_ps(uint32_t ps);
void w16(uint32_t va, uint16_t v);
void w32(uint32_t va, uint32_t v);
void wb(uint32_t va, unsigned char v);
/* printf-annotated so every die() call site gets its format string checked
 * against its arguments (the platform contract is GCC or Clang, both of
 * which support the attribute).  It also tells Clang that the vfprintf
 * inside die() is forwarding a checked format, not an arbitrary one. */
_Noreturn void die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void *xmalloc(size_t n);
void *xcalloc(size_t nmemb, size_t size);
void *xrealloc(void *old, size_t n);
void *gbuf(size_t n);
void *gbuf_n(size_t count, size_t size);
void opcov_dump(void);
extern unsigned char OpcovHit[0x300];
extern const char *OpcovPath;

#endif /* APSIM_H */
