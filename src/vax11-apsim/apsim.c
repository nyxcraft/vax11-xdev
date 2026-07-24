/*
 * apsim -- a user-mode VAX simulator for running genuine 4.1BSD VAX
 * binaries on a modern (LP64) Linux host.  The VAX analogue of
 * ~/pdp11-bsd28-apsim: VAX user-mode instructions are emulated, 4.1BSD
 * `chmk' syscalls become host syscalls, and guest paths resolve under a
 * bundled root directory.
 *
 *   apsim [-s] [-p pid] program [args...]
 *     -s   trace each syscall
 *     -t   trace each instruction
 *
 * The operand-decode model is driven by this toolchain's own as/instrs
 * table (the same source das uses), so every instruction's operand
 * count / access class / data type comes straight from the assembler's
 * own definitions rather than being hand-transcribed.
 *
 * Runs on the LP64 host; the guest is a 32-bit little-endian VAX.
 */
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
#include <sys/prctl.h>		/* PR_SET_NAME: guest program name -> /proc comm (ps) */
#include <sys/ipc.h>		/* SysV IPC (APSIM_KERNEL=svr2): msgsys/semsys/shmsys */
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <poll.h>		/* NetBSD personality: poll passthrough */
#include <sys/syscall.h>	/* NetBSD personality: host getdents64 for __getdents30 */
#include <sys/statvfs.h>	/* NetBSD personality: statvfs/getvfsstat */
#include <pthread.h>		/* one host thread per guest LWP + the GIL */

/* glibc no longer defines union semun; declare it for semctl(). */
union semun_h { int val; struct semid_ds *buf; unsigned short *array; };

/* ---- guest memory: sparse 2-level page table over the 4 GB VA space ---- */
#define PGBITS	12
#define PGSZ	(1u<<PGBITS)
#define PGMASK	(PGSZ-1)
#define L1BITS	10
#define L2BITS	(32-PGBITS-L1BITS)		/* 10 */
static unsigned char **L1[1u<<L1BITS];		/* [1024] -> [1024] -> page */

static unsigned char *pageptr(uint32_t va, int alloc)
{
	uint32_t i1 = va>>(PGBITS+L2BITS);
	uint32_t i2 = (va>>PGBITS)&((1u<<L2BITS)-1);
	unsigned char **l2 = L1[i1];
	if(!l2){
		if(!alloc) return 0;
		l2 = calloc(1u<<L2BITS, sizeof *l2);
		L1[i1] = l2;
	}
	if(!l2[i2]){
		if(!alloc) return 0;
		l2[i2] = calloc(PGSZ, 1);
	}
	return l2[i2];
}

static void fault(uint32_t va, const char *what);

/* ---- SVR2 shared-memory attachments ------------------------------------ *
 * An attached segment's guest pages POINT INTO a host SysV segment (host
 * shmat): the page-table entries for the attach range are set to host
 * addresses inside that mapping, so every guest process attached to the
 * same id reads and writes the same physical bytes -- and a real host
 * fork() inherits the attachment SHARED, exactly as SVR2 fork does, while
 * ordinary (calloc'd) guest memory stays private.  The bookkeeping exists
 * so these foreign pointers are never free()d and exec detaches. */
#define SHMATT_MAX 16
static struct shmatt { uint32_t gva, npg; unsigned char *host; int id; } Shmatt[SHMATT_MAX];
static uint32_t Shm_next = 0x50000000u;	/* kernel-chosen attach addresses */

static int shm_att_of(uint32_t va)	/* attachment covering va, or -1 */
{
	int i;
	for(i=0;i<SHMATT_MAX;i++)
		if(Shmatt[i].host && va-Shmatt[i].gva < Shmatt[i].npg*PGSZ) return i;
	return -1;
}

/* point va's page-table slot at an arbitrary host page (shm attach), or,
 * with p==0, forget the slot WITHOUT freeing (detach: the memory belongs
 * to the host segment, not malloc).  Installing over a previously touched
 * private page frees that page. */
static void set_page(uint32_t va, unsigned char *p)
{
	uint32_t i1 = va>>(PGBITS+L2BITS);
	uint32_t i2 = (va>>PGBITS)&((1u<<L2BITS)-1);
	unsigned char **l2 = L1[i1];
	if(!l2){
		if(!p) return;
		l2 = calloc(1u<<L2BITS, sizeof *l2);
		L1[i1] = l2;
	}
	if(p && l2[i2] && shm_att_of(va)<0) free(l2[i2]);
	l2[i2] = p;
}

/* free every allocated guest page (used by exec to start a fresh image) */
static void mem_reset(void)
{
	uint32_t i,j; int k;
	for(i=0;i<(1u<<L1BITS);i++){
		unsigned char **l2=L1[i];
		if(!l2) continue;
		for(j=0;j<(1u<<L2BITS);j++){
			uint32_t va=(i<<(PGBITS+L2BITS))|(j<<PGBITS);
			if(l2[j] && shm_att_of(va)<0) free(l2[j]);	/* skip foreign */
		}
		free(l2); L1[i]=0;
	}
	for(k=0;k<SHMATT_MAX;k++)		/* exec detaches every attachment */
		if(Shmatt[k].host){ shmdt(Shmatt[k].host); Shmatt[k].host=0; }
}

static unsigned char rb(uint32_t va)
{
	unsigned char *p = pageptr(va, 0);
	/* an unmapped page reads as zero: bss and fresh stack are
	 * zero-filled memory in a real address space, and the guest never
	 * sees a fault for touching them.  (Writes allocate on demand.) */
	if(!p) return 0;
	return p[va&PGMASK];
}
uint32_t g_watch;		/* APSIM_WATCH: report writes into [g_watch,g_watch+4) */
uint32_t g_pc;			/* current instruction PC, for watchpoint reporting */
static void wb(uint32_t va, unsigned char v)
{
	unsigned char *p = pageptr(va, 1);
	if(g_watch && va>=g_watch && va<g_watch+4)
		fprintf(stderr,"[watch %08x <- %02x @pc=%08x  (was %02x)]\n", va, v, g_pc, p[va&PGMASK]);
	p[va&PGMASK] = v;
}
static uint32_t r32(uint32_t va){ return rb(va)|(rb(va+1)<<8)|(rb(va+2)<<16)|((uint32_t)rb(va+3)<<24); }
static uint16_t r16(uint32_t va){ return rb(va)|(rb(va+1)<<8); }
static void w32(uint32_t va,uint32_t v){ wb(va,v); wb(va+1,v>>8); wb(va+2,v>>16); wb(va+3,v>>24); }
static void w16(uint32_t va,uint16_t v){ wb(va,v); wb(va+1,v>>8); }

/* copy between host and guest */
static void guest_read(uint32_t va, void *dst, size_t n)
{ unsigned char *d=dst; while(n--) *d++ = rb(va++); }
static void guest_write(uint32_t va, const void *src, size_t n)
{ const unsigned char *s=src; while(n--) wb(va++, *s++); }

/* ---- CPU state --------------------------------------------------------- *
 * Per-LWP execution context is thread-local: one host thread runs each guest
 * LWP (see the GIL section below), so R[]/CC and the signal-delivery state
 * live in __thread storage instead of being swapped through a save area. */
static __thread uint32_t R[16];		/* r0..r11, ap=12, fp=13, sp=14, pc=15 */
#define AP 12
#define FP 13
#define SP 14
#define PC 15
static __thread int CC_N, CC_Z, CC_V, CC_C;	/* condition codes */

static int Trace, TraceSys, Dbg;
/* APSIM_TRACEDIR: redirect the -s/-t trace to <dir>/trace.<pid> so a forked
 * guest tree yields one file per process instead of interleaving on stderr. */
static void trace_reopen(void)
{
	char *d=getenv("APSIM_TRACEDIR"), path[512];
	if(!d || !(Trace||TraceSys)) return;
	snprintf(path,sizeof path,"%s/trace.%d",d,(int)getpid());
	freopen(path,"w",stderr); setvbuf(stderr,0,_IOLBF,0);
}
static const char *Progname;

/* operand-signature model (constants, Optab, initoptab w/ the mnegw fix,
 * tybytes) is the shared generic VAX-11 layer -- see vaxisa/vaxisa.h. */
#include "vaxisa.h"
#include "vaxfp.h"	/* bit-exact VAX F/D softfloat (the arithmetic core below) */

/* ---- traps ------------------------------------------------------------- */
/* recent-PC ring for post-mortem diagnostics, dumped by die() */
#define PCRING_N 16
static uint32_t g_pcring[PCRING_N];
static int g_pcri;		/* next slot to write */
static int g_pcn;		/* entries recorded so far (saturates at PCRING_N) */
static void pcring_dump(void)
{
	int k, cnt = g_pcn, first = (g_pcn<PCRING_N) ? 0 : g_pcri;
	if(cnt==0) return;			/* nothing executed yet */
	fprintf(stderr, "apsim: recent PCs (oldest..newest):");
	for(k=0;k<cnt;k++) fprintf(stderr, " %08x", g_pcring[(first+k)%PCRING_N]);
	fprintf(stderr, "\n");
}
static void die(const char *fmt, ...) __attribute__((noreturn));
#include <stdarg.h>
static void die(const char *fmt, ...)
{
	va_list ap; va_start(ap,fmt);
	fprintf(stderr, "apsim: "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
	va_end(ap); pcring_dump(); exit(2);
}
static void fault(uint32_t va, const char *what)
{
	die("%s fault at 0x%08x (pc=0x%08x)", what, va, R[PC]);
}

/* ---- operand decode ---------------------------------------------------- *
 * Each operand is resolved to a descriptor: either a register (regnum>=0)
 * or a memory address.  For read/modify operands the value is loaded now;
 * for write/modify we keep where to store; for address/branch we keep the
 * effective address / target.  Auto-increment/decrement side effects are
 * applied as the specifier is decoded, exactly as the CPU does. */
struct opnd {
	int isreg;		/* value/target is a register (regnum), else memory (addr) */
	int reg;
	uint32_t addr;
	uint32_t val;		/* loaded value (read/modify), low 32 bits for Q/D */
	uint32_t val2;		/* high 32 bits for TYPQ/TYPD */
	uint32_t val3, val4;	/* upper 64 bits for TYPH / octaword (16 bytes) */
	int lit;		/* operand was a short-literal/immediate */
};

static uint32_t loadn(uint32_t a, int nb)
{ return nb==1?(uint32_t)rb(a) : nb==2?(uint32_t)r16(a) : r32(a); }
static void storen(uint32_t a, int nb, uint32_t v)
{ if(nb==1) wb(a,v); else if(nb==2) w16(a,v); else w32(a,v); }

/* decode one operand specifier at *pc, advancing *pc; access=ACCx, type=TYPx */
static void decode_opnd(uint32_t *pc, int access, int type, struct opnd *o)
{
	int nb = tybytes(type);
	int spec, mode, reg;
	o->isreg=0; o->reg=-1; o->addr=0; o->val=0; o->val2=0; o->val3=0; o->val4=0; o->lit=0;

	if(access==ACCB){		/* branch displacement, no specifier byte */
		int32_t d;
		if(nb==1) d=(int8_t)rb(*pc), *pc+=1;
		else d=(int16_t)r16(*pc), *pc+=2;
		o->addr = *pc + d;	/* target (pc already past displacement) */
		return;
	}
	spec = rb((*pc)++);
	mode = (spec>>4)&0xf; reg = spec&0xf;

	if(mode<4){			/* short literal 0..63 */
		o->lit=1; o->val=spec; o->val2=0;
		if(type==TYPF||type==TYPD){
			/* 6-bit float short literal -> F/D bit pattern */
			int frac=spec&7, exp=(spec>>3)&7;
			uint32_t f = ((uint32_t)(exp+128)<<7) | ((uint32_t)frac<<4);
			if(type==TYPF){ o->val=f; }
			else { o->val=(f<<16); o->val2=0; }  /* D low word carries the F-ish bits swapped */
			/* NB: exact D short-literal layout handled where used */
			o->val=f; o->val2=0;
		}
		return;
	}
	if(mode==4){			/* indexed: [Rx] then base specifier follows */
		int ireg = reg;
		struct opnd base;
		decode_opnd(pc, access, type, &base);	/* base operand */
		/* index scales by operand size; only meaningful for memory bases */
		base.addr += R[ireg]*nb;
		*o = base;
		if(!o->isreg){
			if(access==ACCR||access==ACCM){
				o->val=loadn(o->addr,nb);
				if(nb>=8) o->val2=r32(o->addr+4);
				if(nb>=16){ o->val3=r32(o->addr+8); o->val4=r32(o->addr+12); }
			}
		}
		return;
	}
	switch(mode){
	case 5:				/* Rn */
		o->isreg=1; o->reg=reg;
		if(access==ACCR||access==ACCM){
			o->val=R[reg];
			if(nb>=8) o->val2=R[(reg+1)&15];
			if(nb>=16){ o->val3=R[(reg+2)&15]; o->val4=R[(reg+3)&15]; }
		}
		return;
	case 6:				/* (Rn) */
		o->addr=R[reg]; break;
	case 7:				/* -(Rn) */
		R[reg]-=nb; o->addr=R[reg]; break;
	case 8:				/* (Rn)+  or  immediate if reg==PC */
		if(reg==PC){		/* #immediate: nb bytes follow */
			o->lit=1; o->addr=*pc;
			o->val=loadn(*pc,nb<8?nb:4);
			if(nb>=8) o->val2=r32(*pc+4);
			if(nb>=16){ o->val3=r32(*pc+8); o->val4=r32(*pc+12); }
			*pc+=nb;
			return;
		}
		o->addr=R[reg]; R[reg]+=nb; break;
	case 9:				/* *(Rn)+  or  *#absolute if reg==PC */
		if(reg==PC){ o->addr=r32(*pc); *pc+=4; }
		else { o->addr=r32(R[reg]); R[reg]+=4; }
		break;
	case 10: case 11:		/* byte displacement (deferred if 11) */
	case 12: case 13:		/* word displacement (deferred if 13) */
	case 14: case 15: {		/* long displacement (deferred if 15) */
		int dn = (mode>>1)==5?1 : (mode>>1)==6?2 : 4;
		int32_t d;
		uint32_t ea;
		if(dn==1) d=(int8_t)rb(*pc), *pc+=1;
		else if(dn==2) d=(int16_t)r16(*pc), *pc+=2;
		else d=(int32_t)r32(*pc), *pc+=4;
		ea = (reg==PC ? *pc : R[reg]) + d;
		if(mode&1) ea=r32(ea);	/* deferred: one more indirection */
		o->addr=ea;
		break; }
	default: die("bad addressing mode %d (pc=0x%08x)", mode, R[PC]);
	}
	if(access==ACCR||access==ACCM){
		o->val=loadn(o->addr,nb<8?nb:4);
		if(nb==8) o->val2=r32(o->addr+4);
	}
}

/* store a result back to a write/modify operand */
static void store_opnd(struct opnd *o, int type, uint32_t v)
{
	int nb=tybytes(type);
	if(o->isreg){
		if(nb==1) R[o->reg]=(R[o->reg]&~0xffu)|(v&0xff);
		else if(nb==2) R[o->reg]=(R[o->reg]&~0xffffu)|(v&0xffff);
		else R[o->reg]=v;
	} else storen(o->addr,nb,v);
}
static void store_opnd_q(struct opnd *o, uint32_t lo, uint32_t hi)
{
	if(o->isreg){ R[o->reg]=lo; R[(o->reg+1)&15]=hi; }
	else { w32(o->addr,lo); w32(o->addr+4,hi); }
}
/* store an octaword / H_floating result (16 bytes = 4 longwords) */
static void store_opnd_o(struct opnd *o, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3)
{
	if(o->isreg){ R[o->reg]=v0; R[(o->reg+1)&15]=v1; R[(o->reg+2)&15]=v2; R[(o->reg+3)&15]=v3; }
	else { w32(o->addr,v0); w32(o->addr+4,v1); w32(o->addr+8,v2); w32(o->addr+12,v3); }
}

/* sign-extend a loaded operand value of the given type to 32 bits */
static int32_t sext(uint32_t v, int type)
{
	if(type==TYPB) return (int8_t)v;
	if(type==TYPW) return (int16_t)v;
	return (int32_t)v;
}

/* ---- syscalls (chmk) --------------------------------------------------- */
static const char *Root;		/* guest root dir (APSIM_ROOT) */
static uint32_t Brk;			/* current guest program break */
static uint32_t Gsig[32];		/* guest signal handlers (recorded) */
static int Guid=1, Ggid=1;		/* guest credentials (APSIM_UID/GID) */
/* stat() ownership as the guest sees it: files owned by the invoking host
 * user belong to the guest identity (so APSIM_UID=0 makes them root's) */
static uint32_t map_uid(uid_t u){ return u==getuid()? (uint32_t)Guid : (uint32_t)u; }
static uint32_t map_gid(gid_t g){ return g==getgid()? (uint32_t)Ggid : (uint32_t)g; }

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
 * vs Linux SIGSYS=31), so both directions translate explicitly. */
#define SIG_RET_MAGIC 0xfffffffeu	/* sentinel return PC = "signal return" */
#define sigbit(s)     (1u<<((s)-1))	/* BSD sigmask(s) */
static int Gsig_reliable[32];		/* 1 = installed via sigvec (4.2 reliable) */
static uint32_t Gsig_mask[32];		/* sv_mask: extra signals blocked in the handler */
static uint32_t Gsig_flags[32];		/* per-signal flags, NetBSD sa_flags encoding:
					 * SA_RESTART=2 SA_RESETHAND=4 SA_NODEFER=0x10.
					 * sigvec's SV_INTERRUPT (also bit 2, inverse
					 * sense) is translated at the install site. */
static __thread uint32_t ChmkPC;	/* start address of the executing chmk: backing
					 * the PC up to it re-issues the syscall (the
					 * kernel's ERESTART) */
static uint32_t NbTramp[32];		/* NetBSD per-signal trampoline (__sigaction_sigtramp
					 * vers 3): nonzero = deliver via the NATIVE frame */
static int Knetbsd;			/* NetBSD ELF personality (set when an ELF loads) */
static int ForceNetbsd;			/* APSIM_KERNEL=netbsd: keep NetBSD ABI for an a.out */
static __thread uint32_t Gsigmask;	/* current LWP blocked-signal mask (per-thread) */
static __thread int Gonstack;		/* nonzero while running on the signal stack */
static __thread uint32_t AltSp;		/* signal stack pointer (sigstack ss_sp), 0 = none */
static int Gsig_onstack[32];		/* per-signal SV_ONSTACK: run this handler on AltSp */
static volatile sig_atomic_t Pending[32];	/* per-signal pending flags (set by catcher) */
static volatile sig_atomic_t SigRaised;		/* cheap "something may be deliverable" gate */
static int Gptrace;			/* APSIM_PTRACE: ptrace debug channel enabled */
static int Traced;			/* this process is a tracee (parks on trace events) */
static int Nlwp;			/* live LWP count (shared, under the GIL) */
static void exec(void);			/* the interpreter loop (apsim_exec.h) */
static void gil_block_enter(void);	/* GIL drop/re-take around a blocking host call */
static void gil_block_leave(void);
static int sig_deliverable_here(void);	/* a signal is pending+unblocked on this LWP */
static int LwpDbg;			/* APSIM_LWPDBG: trace LWP/fork/ptrace lifecycle */
#define LDBG(...) do{ if(LwpDbg){ fprintf(stderr,"[lwp pid=%d] ",(int)getpid()); fprintf(stderr,__VA_ARGS__);} }while(0)
static __thread int TraceStep;		/* single-step armed: trap after one instruction */
static int PtInjectSig;			/* PT_CONTINUE(sig): deliver once, don't trace-stop */
#define SIG_MAXNEST 16
static __thread struct sigsave {
	uint32_t r[16]; int n,z,v,c;	/* full interrupted register/CC context */
	uint32_t scp;			/* guest addr of the built sigcontext (0 = one-shot) */
	uint32_t oldmask;		/* process mask to restore */
} SigSave[SIG_MAXNEST];
static __thread int SigDepth;
static void do_call(uint32_t dest, uint32_t arglist, int is_calls, uint32_t argcount);
static uint32_t pack_ps(void){ return (CC_C?1:0)|(CC_V?2:0)|(CC_Z?4:0)|(CC_N?8:0); }
static void unpack_ps(uint32_t ps){ CC_C=ps&1; CC_V=(ps>>1)&1; CC_Z=(ps>>2)&1; CC_N=(ps>>3)&1; }

static int sig_g2h(int g)	/* guest (BSD) signal -> Linux host (0=none) */
{
	switch(g){
	case 1: return SIGHUP;   case 2: return SIGINT;  case 3: return SIGQUIT;
	case 4: return SIGILL;   case 5: return SIGTRAP; case 6: return SIGABRT;	/* IOT */
	case 7: return 0;	/* EMT -- no Linux equivalent */
	case 8: return SIGFPE;   case 9: return SIGKILL; case 10: return SIGBUS;
	case 11: return SIGSEGV; case 12: return SIGSYS; case 13: return SIGPIPE;
	case 14: return SIGALRM; case 15: return SIGTERM;
	case 16: return SIGURG;  case 17: return SIGSTOP; case 18: return SIGTSTP;
	case 19: return SIGCONT; case 20: return SIGCHLD; case 21: return SIGTTIN;
	case 22: return SIGTTOU; case 23: return SIGIO;   case 28: return SIGWINCH;
	case 24: return SIGXCPU; case 25: return SIGXFSZ;
	case 26: return SIGVTALRM; case 27: return SIGPROF;
	case 29: return SIGSTKFLT;	/* SIGINFO (^T) has no Linux twin; bridge it
					 * through the otherwise-unused SIGSTKFLT so
					 * guest-to-guest kill -INFO round-trips */
	case 30: return SIGUSR1; case 31: return SIGUSR2;
	default: return 0;
	}
}
static int sig_h2g(int h)	/* Linux host signal -> guest (BSD) (0=not forwarded) */
{
	if(h==SIGHUP)return 1;   if(h==SIGINT)return 2;  if(h==SIGQUIT)return 3;
	if(h==SIGILL)return 4;   if(h==SIGTRAP)return 5; if(h==SIGABRT)return 6;
	if(h==SIGFPE)return 8;   if(h==SIGKILL)return 9; if(h==SIGBUS)return 10;
	if(h==SIGSEGV)return 11; if(h==SIGSYS)return 12; if(h==SIGPIPE)return 13;
	if(h==SIGALRM)return 14; if(h==SIGTERM)return 15;
	if(h==SIGURG)return 16;  if(h==SIGSTOP)return 17; if(h==SIGTSTP)return 18;
	if(h==SIGCONT)return 19; if(h==SIGCHLD)return 20; if(h==SIGTTIN)return 21;
	if(h==SIGTTOU)return 22; if(h==SIGIO)return 23;   if(h==SIGWINCH)return 28;
	if(h==SIGXCPU)return 24; if(h==SIGXFSZ)return 25;
	if(h==SIGVTALRM)return 26; if(h==SIGPROF)return 27;
	if(h==SIGSTKFLT)return 29;	/* the SIGINFO bridge */
	if(h==SIGUSR1)return 30; if(h==SIGUSR2)return 31;
	return 0;
}
/* Captured per-signal siginfo, guest numbering/layout: what the NATIVE frame's
 * siginfo_t body is filled from at delivery.  Sources: the host's own siginfo
 * (SA_SIGINFO catcher below), the guest kill self-raise path, and raise_fault.
 * A single slot per signal mirrors the kernel's own non-queued behaviour. */
static struct gsiginfo { int32_t code, pid, uid, status, utime, stime; uint32_t addr; } GSI[32];

static void on_host_signal(int hs, siginfo_t *hi, void *uc)
{
	int g=sig_h2g(hs);
	(void)uc;
	if(!g) return;
	if(hi){
		struct gsiginfo *gi=&GSI[g];
		gi->code=hi->si_code; gi->pid=hi->si_pid; gi->uid=hi->si_uid;
		gi->status=0; gi->addr=0; gi->utime=0; gi->stime=0;
		if(g==20){			/* SIGCHLD: status is an exit code for
						 * CLD_EXITED, else a SIGNAL number that
						 * must cross to guest numbering */
			gi->status = hi->si_status;
			gi->utime = (int32_t)hi->si_utime;	/* child CPU times (real host */
			gi->stime = (int32_t)hi->si_stime;	/* data) forwarded to _child */
			if(hi->si_code==CLD_KILLED||hi->si_code==CLD_DUMPED||
			   hi->si_code==CLD_STOPPED||hi->si_code==CLD_CONTINUED){
				int gs=sig_h2g(hi->si_status);
				if(gs) gi->status=gs;
			}
		} else if(hi->si_code==SI_KERNEL){
			gi->code=-2;		/* timer expiry: NetBSD SI_TIMER */
			gi->pid=0; gi->uid=0;
		} else if(hi->si_code<0){	/* SI_TKILL etc: present as SI_USER */
			gi->code=0;
		}
	}
	Pending[g]=1; SigRaised=1;
}

/* SIG_DFL action for guest signal s: 0 = terminate, 1 = ignore, 2 = stop */
static int sig_dfl_action(int s)
{
	switch(s){
	case 16: case 19: case 20: case 23: case 28:
	case 29: return 1;	/* URG CONT CHLD IO WINCH INFO */
	case 17: case 18: case 21: case 22: return 2;		/* STOP TSTP TTIN TTOU */
	default: return 0;
	}
}
/* translate a host wait() status word to the guest's (exit<<8 | sig, or
 * stopsig<<8 | 0177 when stopped); signal numbers mapped host->guest. */
static int wait_status_42(int st)
{
	int s;
	if(WIFEXITED(st))   return (WEXITSTATUS(st)&0xff)<<8;
	if(WIFSIGNALED(st)){ s=sig_h2g(WTERMSIG(st)); if(!s)s=WTERMSIG(st); return s&0x7f; }
	if(WIFSTOPPED(st)){  s=sig_h2g(WSTOPSIG(st));  if(!s)s=WSTOPSIG(st);  return ((s&0xff)<<8)|0177; }
	return 0;
}

/* A host signal used purely to interrupt (EINTR) a target LWP's thread when it
 * is blocked in a host syscall, so a thread-directed guest signal (_lwp_kill /
 * pthread_kill) reaches it promptly instead of only when the syscall returns on
 * its own.  The handler does nothing; the interruption is the whole point. */
#define WAKESIG (SIGRTMIN+2)
static void on_wake_signal(int hs){ (void)hs; }

/* Catch the async terminal/kill/timer signals we forward to the guest.
 * Deliberately NOT the CPU-fault signals (SEGV/BUS/ILL/FPE/TRAP): catching
 * those would mask genuine apsim emulation bugs -- a guest fault handler is
 * reached from the emulated fault path instead, not from a host fault. */
static void install_signal_handlers(void)
{
	int hs[] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGALRM, SIGPIPE,
		     SIGCHLD, SIGCONT, SIGTSTP, SIGTTIN, SIGTTOU, SIGWINCH,
		     SIGURG, SIGIO, SIGUSR1, SIGUSR2, SIGVTALRM, SIGPROF,
		     SIGXCPU, SIGXFSZ, SIGSTKFLT };
		     /* SIGTTIN/SIGTTOU caught so the *guest's* disposition decides:
		      * a job-control shell sets them SIG_IGN while it hands the
		      * terminal around; if the host kept its default (stop), the
		      * shell would freeze the instant it touched a background tty. */
	unsigned i;
	struct sigaction sa;
	memset(&sa,0,sizeof sa);
	sa.sa_sigaction=on_host_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags=SA_SIGINFO;		/* NO SA_RESTART: a forwarded signal must
					 * interrupt a blocking guest syscall (read on
					 * a tty, wait, ...) so the exec loop can deliver
					 * it -- otherwise e.g. ^Z never suspends a guest
					 * blocked in read().  signal() defaults to
					 * SA_RESTART on glibc, which silently ate this.
					 * SA_SIGINFO: the host's siginfo (child pid and
					 * status, sender pid) feeds the guest's. */
	for(i=0;i<sizeof hs/sizeof hs[0];i++) sigaction(hs[i], &sa, 0);
	{ struct sigaction wa; memset(&wa,0,sizeof wa);	/* WAKESIG: no-op, no SA_RESTART */
	  wa.sa_handler=on_wake_signal; sigemptyset(&wa.sa_mask); sigaction(WAKESIG,&wa,0); }
}

/* Keep the HOST disposition of the tty job-control signals in step with a
 * guest SIG_IGN.  The host kernel consults its own disposition table when a
 * background process touches the tty (read -> SIGTTIN, write/TIOCSPGRP ->
 * SIGTTOU), and for an ORPHANED process group it turns "would stop" into
 * EIO/ENOTTY instead.  A job-control shell -- whose pgrp is orphaned whenever
 * it runs under a pty driver whose parent sits in another session -- ignores
 * SIGTTOU precisely so it may reclaim the terminal with tcsetpgrp from the
 * background; unless the guest's SIG_IGN is mirrored to the host, the kernel
 * sees a caught (= not ignored) signal and fails the reclaim with ENOTTY. */
static void sync_sigign(int s)
{
	struct sigaction sa;
	if(s!=18 && s!=21 && s!=22) return;		/* TSTP TTIN TTOU */
	memset(&sa,0,sizeof sa);
	sigemptyset(&sa.sa_mask);
	/* Mirror the guest disposition to the host as SIG_IGN when the guest
	 * IGNORES *or BLOCKS* the signal -- POSIX: a background process whose
	 * SIGTTOU is ignored or blocked has tcsetpgrp/tcsetattr complete with no
	 * signal.  Without honoring the BLOCK, a shell that blocks SIGTTOU around
	 * tcsetpgrp (csh does) livelocks: the host keeps raising SIGTTOU on the
	 * tty op -> EINTR -> ERESTART, and the guest can never deliver it
	 * (blocked), so the ioctl re-issues forever. */
	if(Gsig[s]==1 || (Gsigmask & sigbit(s))){ sa.sa_handler=SIG_IGN; sa.sa_flags=0; }
	else { sa.sa_sigaction=on_host_signal; sa.sa_flags=SA_SIGINFO; }
	sigaction(sig_g2h(s), &sa, 0);
}
/* Re-sync the tty stop signals after a mask change (sigprocmask/sigblock),
 * since blocking one now flips its host disposition to SIG_IGN (see above). */
static void sync_tty_sigs(void){ sync_sigign(18); sync_sigign(21); sync_sigign(22); }

/* sigsuspend/sigpause state: while a guest waits with a temporary mask, the
 * ORIGINAL mask must be reinstated only after the woken signal's handler runs
 * (not before it is even delivered) -- else the handler, delivered under the
 * restored mask, may be blocked and the guest spins re-issuing the wait. */
static __thread uint32_t Susp_mask; static __thread int Susp_pending;
static void susp_restore(void){ if(Susp_pending){ Gsigmask=Susp_mask; Susp_pending=0; } }

/* The wait itself: begin a suspend with `newmask`, blocking until a signal
 * deliverable under it is pending (returning at once if one already is -- the
 * atomic half a bare pause() lacks, which would hang when e.g. the SIGCHLD of
 * a just-stopped job arrived before the guest reached its wait). */
static void sig_suspend(uint32_t newmask)
{
	Susp_mask = Gsigmask; Susp_pending = 1; Gsigmask = newmask;
	for(;;){
		if(sig_deliverable_here()) return;	/* process- or thread-directed, unblocked */
		gil_block_enter(); pause(); gil_block_leave();	/* a caught host signal sets
					 * Pending and returns us here; drop the GIL so siblings run */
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
 * siginfo_t: 128 bytes, si_signo@0 si_code@4 si_errno@8. */
#define NB_UC_SZ  104
#define NB_SI_SZ  128
static void deliver_native_nb(int s, uint32_t h)
{
	uint32_t oldmask = Susp_pending ? Susp_mask : Gsigmask;
	uint32_t sp, ucp, sip;
	int onstack = Gsig_onstack[s] && AltSp && !Gonstack;
	int k;
	Susp_pending = 0;
	sp = onstack ? AltSp : R[SP];
	sp -= NB_UC_SZ;  ucp = sp;
	sp -= NB_SI_SZ;  sip = sp;
	sp -= 16;					/* struct trampoline3 */
	w32(sp+0,3); w32(sp+4,(uint32_t)s); w32(sp+8,sip); w32(sp+12,ucp);
	for(k=0;k<NB_SI_SZ;k+=4) w32(sip+k,0);
	/* siginfo body: signo@0 code@4 errno@8, union@12 --
	 * _child{pid,uid,status} / _fault{addr,trap} / _rt{pid,uid,value} */
	w32(sip+0,(uint32_t)s);
	w32(sip+4,(uint32_t)GSI[s].code);
	if(s==20){					/* SIGCHLD: _child{pid,uid,status,utime,stime} */
		w32(sip+12,(uint32_t)GSI[s].pid); w32(sip+16,(uint32_t)GSI[s].uid);
		w32(sip+20,(uint32_t)GSI[s].status);
		w32(sip+24,(uint32_t)GSI[s].utime); w32(sip+28,(uint32_t)GSI[s].stime);
	} else if(s==4||s==5||s==8||s==10||s==11){	/* ILL TRAP FPE BUS SEGV */
		w32(sip+12,GSI[s].addr); w32(sip+16,0);
	} else {					/* kill-style: _rt */
		w32(sip+12,(uint32_t)GSI[s].pid); w32(sip+16,(uint32_t)GSI[s].uid);
	}
	memset(&GSI[s],0,sizeof GSI[s]);		/* one-shot, like the kernel */
	w32(ucp+0, 0x01|0x04 | (Gonstack?0x00010000:0x00020000));
			/* _UC_SIGMASK|_UC_CPU + _UC_SETSTACK/_UC_CLRSTACK: whether the
			 * INTERRUPTED context ran on the signal stack */
	w32(ucp+4, 0);					/* uc_link */
	w32(ucp+8, oldmask); w32(ucp+12,0); w32(ucp+16,0); w32(ucp+20,0);
	w32(ucp+24,0); w32(ucp+28,0); w32(ucp+32,0);	/* uc_stack (kernel zeroes it) */
	for(k=0;k<12;k++) w32(ucp+36+4*k, R[k]);
	w32(ucp+36+4*12, R[AP]); w32(ucp+36+4*13, R[FP]);
	w32(ucp+36+4*14, R[SP]); w32(ucp+36+4*15, R[PC]);
	w32(ucp+36+4*16, pack_ps());
	if(Gsig_flags[s]&0x04) Gsig[s]=0;			/* SA_RESETHAND */
	Gsigmask |= Gsig_mask[s];
	if(!(Gsig_flags[s]&0x10)) Gsigmask |= sigbit(s);	/* SA_NODEFER */
	if(onstack) Gonstack=1;
	R[FP]=h; R[SP]=sp; R[AP]=sp; R[PC]=NbTramp[s];
}

/* Enter guest handler for signal s (sendsig()). */
static void deliver_one(int s)
{
	uint32_t h=Gsig[s], arglist, scp, isp,ifp,iap,ipc,ips;
	int k;
	if(h==1){ susp_restore(); return; }	/* SIG_IGN */
	if(h==0){				/* SIG_DFL */
		int a=sig_dfl_action(s);
		if(a==1){ susp_restore(); return; }			/* ignore */
		if(a==2){ kill(getpid(),SIGSTOP); susp_restore(); return; }	/* stop; resumes on SIGCONT */
		fprintf(stderr, "apsim: terminated by guest signal %d (pc=0x%08x)\n", s, R[PC]);
		exit(128+s);
	}
	if(Knetbsd && NbTramp[s]){ deliver_native_nb(s,h); return; }
	if(SigDepth>=SIG_MAXNEST) die("signal nesting too deep (sig %d)", s);
	isp=R[SP]; ifp=R[FP]; iap=R[AP]; ipc=R[PC]; ips=pack_ps();
	for(k=0;k<16;k++) SigSave[SigDepth].r[k]=R[k];		/* save interrupted context */
	SigSave[SigDepth].n=CC_N; SigSave[SigDepth].z=CC_Z;
	SigSave[SigDepth].v=CC_V; SigSave[SigDepth].c=CC_C;
	/* If this signal is being delivered out of a sigsuspend/sigpause, the mask
	 * to reinstate when the handler returns is the pre-suspend one, not the
	 * temporary wait mask -- otherwise the wait mask leaks past the handler. */
	SigSave[SigDepth].oldmask = Susp_pending ? Susp_mask : Gsigmask;
	Susp_pending = 0;
	if(Gsig_reliable[s]){			/* 4.2: block sig+sv_mask, build sigcontext */
		int was_onstack=Gonstack;
		Gsigmask |= Gsig_mask[s];
		if(!(Gsig_flags[s]&0x10)) Gsigmask |= sigbit(s);	/* SA_NODEFER */
		if(Gsig_flags[s]&0x04) Gsig[s]=0;			/* SA_RESETHAND */
		if(Gsig_onstack[s] && AltSp && !Gonstack){ R[SP]=AltSp; Gonstack=1; }	/* run on the signal stack */
		R[SP]-=28; scp=R[SP];		/* struct sigcontext: 7 longs */
		w32(scp+0,(uint32_t)was_onstack); w32(scp+4,SigSave[SigDepth].oldmask);
		w32(scp+8,isp); w32(scp+12,ifp); w32(scp+16,iap);
		w32(scp+20,ipc); w32(scp+24,ips);
		SigSave[SigDepth].scp=scp;
	} else {				/* 4.1 one-shot: disposition reverts; arg3=pc */
		Gsig[s]=0; scp=ipc; SigSave[SigDepth].scp=0;
	}
	SigDepth++;
	/* handler(signo, code, scp): push args right-to-left + count, enter via
	 * the CPU call convention with a sentinel return PC. */
	R[SP]-=4; w32(R[SP], scp);		/* arg3: scp (4.2) or interrupted pc (4.1) */
	R[SP]-=4; w32(R[SP],			/* arg2: code -- hardware subcode for
						 * the fault signals, 0 elsewhere as on
						 * the historical kernels */
		(s==4||s==5||s==8||s==10||s==11)?(uint32_t)GSI[s].code:0);
	R[SP]-=4; w32(R[SP], (uint32_t)s);	/* arg1: signo */
	R[SP]-=4; w32(R[SP], 3);
	arglist=R[SP];
	R[PC]=SIG_RET_MAGIC;			/* do_call records this as the frame return PC */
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
 * (CONTINUE/STEP/KILL/DETACH) get no reply. */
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
#define PT_MSG_STOP 0x53544f50		/* "STOP" */
#define PT_CH_IOR 0x100			/* channel-only: bulk read from tracee mem */
#define PT_CH_IOW 0x101			/* channel-only: bulk write to tracee mem */

static int PtToTracer=-1;		/* tracee's connection to its tracer */
static int PtTracerPid=-1;		/* pid of our tracer (its channel host pid) */
static int PtListen=-1;			/* tracer's abstract listening socket */
#define PT_TRACEES 16
static struct tracee { int pid, fd, stopped, stopsig, stopcode, stepping; } Tracee[PT_TRACEES];

/* reserved internal fds: kept clear of the guest fd space and F_CLOSEM */
static int PtFd[PT_TRACEES+2]; static int PtFdN;
static int pt_is_internal(int fd){ int i; for(i=0;i<PtFdN;i++) if(PtFd[i]==fd) return 1; return 0; }
static int pt_reserve(int fd){		/* move fd >=300 + CLOEXEC, register it */
	int h=fcntl(fd,F_DUPFD_CLOEXEC,300);
	if(h>=0){ close(fd); fd=h; }
	if(PtFdN<(int)(sizeof PtFd/sizeof PtFd[0])) PtFd[PtFdN++]=fd;
	return fd;
}
static void pt_release(int fd){ int i; close(fd); for(i=0;i<PtFdN;i++) if(PtFd[i]==fd){ PtFd[i]=PtFd[--PtFdN]; break; } }

static int rdall(int fd,void *b,size_t n){ char *p=b; size_t g=0;
	while(g<n){ ssize_t r=read(fd,p+g,n-g); if(r<0){ if(errno==EINTR)continue; return -1; }
		if(r==0) return -1; g+=(size_t)r; } return 0; }
static int wrall(int fd,const void *b,size_t n){ const char *p=b; size_t g=0;
	while(g<n){ ssize_t r=write(fd,p+g,n-g); if(r<0){ if(errno==EINTR)continue; return -1; }
		g+=(size_t)r; } return 0; }
static socklen_t pt_addr(struct sockaddr_un *sa,int pid){
	memset(sa,0,sizeof *sa); sa->sun_family=AF_UNIX;
	snprintf(sa->sun_path+1,sizeof sa->sun_path-1,"apsim.pt.%d",pid);	/* abstract: leading NUL */
	return (socklen_t)(2 + 1 + strlen(sa->sun_path+1)); }

static void pt_getregs(uint32_t *g){ int i; for(i=0;i<16;i++) g[i]=R[i]; g[16]=pack_ps(); }
static void pt_setregs(const uint32_t *g){ int i; for(i=0;i<16;i++) R[i]=g[i]; unpack_ps(g[16]); }

/* --- tracee side: connect to the tracer (parent) and serve until resume --- */
static int pt_connect_tracer(void){
	struct sockaddr_un sa; socklen_t len;
	if(PtToTracer>=0) return 0;
	PtTracerPid=(int)getppid();
	len=pt_addr(&sa,PtTracerPid);
	for(;;){				/* stay stopped, retrying, until the tracer listens */
		int fd=socket(AF_UNIX,SOCK_STREAM,0);
		if(fd<0) return -1;
		if(connect(fd,(struct sockaddr*)&sa,len)==0){ PtToTracer=pt_reserve(fd); return 0; }
		close(fd);
		{ struct timespec t={0,20*1000*1000}; nanosleep(&t,0); }
	}
}
static void trace_stop(int gsig){
	uint32_t regs[17]; int msg[4];
	if(pt_connect_tracer()<0){ Traced=0; return; }
	msg[0]=PT_MSG_STOP; msg[1]=(int)getpid(); msg[2]=gsig; msg[3]=GSI[gsig].code;
	if(wrall(PtToTracer,msg,sizeof msg)<0){ Traced=0; return; }
	LDBG("trace_stop: sent STOP sig=%d code=%d to tracer %d\n", gsig, GSI[gsig].code, PtTracerPid);
	if(PtTracerPid>1) kill(PtTracerPid,SIGCHLD);	/* real ptrace SIGCHLDs the tracer on
					 * every stop; gdb's async event loop waits on it */
	for(;;){
		int req[3], op, rep[2]; uint32_t addr, data;
		if(rdall(PtToTracer,req,sizeof req)<0){ Traced=0; return; }	/* tracer gone: resume */
		op=req[0]; addr=(uint32_t)req[1]; data=(uint32_t)req[2];
		rep[0]=0; rep[1]=0;
		switch(op){
		case PT_READ_I: case PT_READ_D:  rep[1]=(int)r32(addr); break;
		case PT_WRITE_I: case PT_WRITE_D: w32(addr,data); break;
		case PT_CH_IOR: {	/* bulk read: reply {err} then `data` bytes of our mem */
			char *b; uint32_t n=data;
			if(n>16*1024*1024){ rep[0]=EINVAL; break; }
			b=malloc(n?n:1); guest_read(addr,b,n);
			if(wrall(PtToTracer,rep,sizeof rep)<0||wrall(PtToTracer,b,n)<0){ free(b); Traced=0; return; }
			free(b); continue; }
		case PT_CH_IOW: {	/* bulk write: read `data` bytes, store to our mem */
			char *b; uint32_t n=data;
			if(n>16*1024*1024){ rep[0]=EINVAL; break; }
			b=malloc(n?n:1);
			if(rdall(PtToTracer,b,n)<0){ free(b); Traced=0; return; }
			guest_write(addr,b,n); free(b); break; }
		case PT_GETREGS: pt_getregs(regs);
			if(wrall(PtToTracer,rep,sizeof rep)<0||wrall(PtToTracer,regs,sizeof regs)<0){Traced=0;return;}
			continue;
		case PT_SETREGS: if(rdall(PtToTracer,regs,sizeof regs)<0){Traced=0;return;} pt_setregs(regs); break;
		case PT_STEP: TraceStep=1;			/* fallthrough: resume like CONTINUE */
		case PT_CONTINUE:
			if(addr && addr!=1) R[PC]=addr;
			if(data>=1 && data<32){ Pending[data]=1; PtInjectSig=(int)data; SigRaised=1; }
			return;
		case PT_DETACH: Traced=0; if(addr && addr!=1) R[PC]=addr; return;
		case PT_KILL: _exit(128+9);
		default: rep[0]=EINVAL; break;
		}
		if(wrall(PtToTracer,rep,sizeof rep)<0){ Traced=0; return; }
	}
}

/* --- tracer side: listener, tracee table, and the virtualized wait ------- */
static struct tracee *tracee_by_pid(int pid){ int i;
	for(i=0;i<PT_TRACEES;i++) if(Tracee[i].fd>=0 && Tracee[i].pid==pid) return &Tracee[i]; return 0; }
static struct tracee *tracee_alloc(int pid,int fd){ int i;
	for(i=0;i<PT_TRACEES;i++) if(Tracee[i].fd<0){ Tracee[i].pid=pid; Tracee[i].fd=fd;
		Tracee[i].stopped=0; Tracee[i].stopsig=0; return &Tracee[i]; } return 0; }
static int pt_ntracees(void){ int i,n=0; for(i=0;i<PT_TRACEES;i++) if(Tracee[i].fd>=0) n++; return n; }
static void pt_init_tracer_state(void){ int i;		/* also used to reset in a fork child */
	for(i=0;i<PT_TRACEES;i++){ Tracee[i].fd=-1; Tracee[i].pid=0; } }
static int pt_listener(void){
	struct sockaddr_un sa; socklen_t len; int fd;
	if(PtListen>=0) return PtListen;
	fd=socket(AF_UNIX,SOCK_STREAM,0); if(fd<0) return -1;
	len=pt_addr(&sa,(int)getpid());
	if(bind(fd,(struct sockaddr*)&sa,len)<0){ close(fd); return -1; }
	listen(fd,PT_TRACEES);
	PtListen=pt_reserve(fd);
	fcntl(PtListen,F_SETFL,fcntl(PtListen,F_GETFL,0)|O_NONBLOCK);
	return PtListen;
}
static void pt_accept_new(void){		/* accept connects; read each tracee's first STOP */
	if(PtListen<0) return;
	for(;;){
		int fd=accept(PtListen,0,0); int msg[4]; struct tracee *t;
		if(fd<0) break;
		fd=pt_reserve(fd);
		if(rdall(fd,msg,sizeof msg)==0 && msg[0]==PT_MSG_STOP && (t=tracee_alloc(msg[1],fd))){
			t->stopped=1; t->stopsig=msg[2]; t->stopcode=msg[3];
		} else pt_release(fd);
	}
}
static void pt_pump_stops(void){		/* read a queued STOP off any readable channel */
	int i;
	for(i=0;i<PT_TRACEES;i++){
		struct tracee *t=&Tracee[i]; struct pollfd p; int msg[4];
		if(t->fd<0 || t->stopped) continue;
		p.fd=t->fd; p.events=POLLIN; p.revents=0;
		if(poll(&p,1,0)>0 && (p.revents&(POLLIN|POLLHUP))){
			if(rdall(t->fd,msg,sizeof msg)==0 && msg[0]==PT_MSG_STOP){ t->stopped=1; t->stopsig=msg[2]; t->stopcode=msg[3]; }
			else { pt_release(t->fd); t->fd=-1; }		/* EOF: exited (host wait reports it) */
		}
	}
}
static int pt_deliverable_pending(void){	/* a caught signal that would interrupt wait */
	int s;
	for(s=1;s<32;s++) if(Pending[s] && !(Gsigmask & sigbit(s)) && Gsig[s]>1 && s!=20) return 1;
	return 0;
}
/* Virtualized wait: returns 1 with *rpid/*hst set (rpid>0 event, 0=WNOHANG-none),
 * -1 = EINTR, -2 = ECHILD.  hst is a host-format status (a trace-stop is
 * (host_sig<<8)|0177, so the callers' wait_status_42 maps it back uniformly). */
static int pt_wait(int wpid,int *hst,int opts,int *rpid){
	pt_listener();
	for(;;){
		int st; pid_t r; struct tracee *t; int i;
		pt_accept_new(); pt_pump_stops();
		r=waitpid(wpid,&st,opts|WNOHANG|WUNTRACED);	/* real exits/kills of any child */
		if(r>0){
			t=tracee_by_pid((int)r);
			if(t && (WIFEXITED(st)||WIFSIGNALED(st))){ pt_release(t->fd); t->fd=-1; }
			*hst=st; *rpid=(int)r; return 1;
		}
		for(i=0;i<PT_TRACEES;i++){			/* a queued trace-stop matching wpid */
			t=&Tracee[i];
			if(t->fd>=0 && t->stopped && (wpid<=0 || t->pid==wpid)){
				t->stopped=0;
				LDBG("pt_wait: report trace-stop pid=%d sig=%d\n", t->pid, t->stopsig);
				*hst=(sig_g2h(t->stopsig)<<8)|0177; *rpid=t->pid; return 1;
			}
		}
		if(r<0 && pt_ntracees()==0){ *rpid=-1; return -2; }	/* genuine ECHILD */
		if(opts&WNOHANG){ *rpid=0; *hst=0; return 1; }
		if(pt_deliverable_pending()) return -1;			/* interrupted by a caught signal */
		{ struct pollfd pfd[PT_TRACEES+1]; int n=0;	/* block on channels + SIGCHLD;
					 * drop the GIL so a sibling LWP (e.g. gdb's event thread)
					 * runs while this one waits.  200 ms cap re-probes. */
		  if(PtListen>=0){ pfd[n].fd=PtListen; pfd[n].events=POLLIN; pfd[n].revents=0; n++; }
		  for(i=0;i<PT_TRACEES;i++) if(Tracee[i].fd>=0){ pfd[n].fd=Tracee[i].fd; pfd[n].events=POLLIN; pfd[n].revents=0; n++; }
		  gil_block_enter(); poll(pfd,n,200); gil_block_leave(); }
	}
}
/* tracer-side ptrace op on a stopped tracee: relay over its channel. */
static int pt_tracer_op(int op,int pid,uint32_t addr,uint32_t data,long *prv){
	struct tracee *t=tracee_by_pid(pid);
	int req[3], rep[2]; uint32_t regs[17]; int i;
	if(!t || t->fd<0) return ESRCH;
	req[0]=op; req[1]=(int)addr; req[2]=(int)data;
	if(op==20){		/* PT_GET_SIGINFO -- why the tracee stopped.  Tracer-local:
				 * struct ptrace_siginfo { siginfo_t psi_siginfo; lwpid_t
				 * psi_lwpid; }; siginfo_t: si_signo@0 si_code@4 si_errno@8. */
		uint32_t k; for(k=0;k<132 && k+4<=data;k+=4) w32(addr+k,0);
		w32(addr+0, (uint32_t)t->stopsig);
		w32(addr+4, (uint32_t)t->stopcode);
		if(128+4<=data) w32(addr+128, 1);		/* psi_lwpid */
		*prv=0; return 0;
	}
	if(op==19){ *prv=0; return 0; }	/* PT_SET_SIGINFO -- accept (single-threaded stop) */
	if(op==25){		/* PT_LWPNEXT(&ptrace_lwpstatus, size) -- enumerate the
				 * inferior's LWPs so gdb can build its thread list.  One
				 * LWP (lwpid 1) for now; input pl_lwpid 0 = start.
				 * struct: pl_lwpid@0 sigpend@4[16] sigmask@20[16]
				 * name@36[20] private@56 event@60. */
		uint32_t k, cur=r32(addr);
		for(k=0;k<64 && k+4<=data;k+=4) w32(addr+k,0);
		if(cur==0){ w32(addr+0,1); *prv=1; return 0; }	/* -> lwp 1 */
		w32(addr+0,0); *prv=0; return 0;		/* no more */
	}
	if(op==24){		/* PT_LWPSTATUS(&ptrace_lwpstatus, size) -- fill the lwp
				 * named by pl_lwpid (default the only one) */
		uint32_t k;
		for(k=4;k<64 && k+4<=data;k+=4) w32(addr+k,0);
		if(r32(addr)==0) w32(addr+0,1);
		*prv=(long)(int32_t)r32(addr); return 0;
	}
	if(op==18){		/* PT_GET_PROCESS_STATE -- {pe_report_event, pe_lwp}: none */
		uint32_t k; for(k=0;k<8 && k+4<=data;k+=4) w32(addr+k,0); *prv=0; return 0;
	}
	if(op==16||op==17){ *prv=0; return 0; }	/* PT_SET/GET_EVENT_MASK -- accept/none */
	if(op==21||op==22||op==23){ *prv=0; return 0; }	/* PT_RESUME/PT_SUSPEND/PT_STOP a
					 * specific LWP -- single-LWP inferior: no-op.  gdb
					 * issues PT_RESUME before every PT_CONTINUE. */
	if(op==35){ t->stepping=1; *prv=0; return 0; }	/* PT_SETSTEP: single-step on next continue */
	if(op==36){ t->stepping=0; *prv=0; return 0; }	/* PT_CLEARSTEP */
	if(op==PT_CONTINUE||op==PT_STEP||op==PT_KILL||op==PT_DETACH){
		if(op==PT_CONTINUE && t->stepping) req[0]=PT_STEP;	/* PT_SETSTEP+PT_CONTINUE == step */
		if(wrall(t->fd,req,sizeof req)<0) return ESRCH;
		t->stopped=0;
		if(op==PT_KILL||op==PT_DETACH){ /* channel closes when it exits/detaches */ }
		*prv=0; return 0;
	}
	if(op==PT_GETREGS){
		if(wrall(t->fd,req,sizeof req)<0||rdall(t->fd,rep,sizeof rep)<0||rdall(t->fd,regs,sizeof regs)<0) return ESRCH;
		for(i=0;i<17;i++) w32(addr+4*i,regs[i]);	/* struct reg in the tracer's guest mem */
		*prv=0; return rep[0];
	}
	if(op==PT_SETREGS){
		for(i=0;i<17;i++) regs[i]=r32(addr+4*i);
		if(wrall(t->fd,req,sizeof req)<0||wrall(t->fd,regs,sizeof regs)<0||rdall(t->fd,rep,sizeof rep)<0) return ESRCH;
		*prv=0; return rep[0];
	}
	if(op==PT_IO){		/* struct ptrace_io_desc: op@0 offs@4 addr@8 len@12 (VAX) */
		uint32_t piod=addr, sop=r32(piod), offs=r32(piod+4), buf=r32(piod+8), len=r32(piod+12);
		int wr=(sop==2||sop==4); char *b;	/* PIOD_WRITE_D=2, PIOD_WRITE_I=4 */
		if(len>16*1024*1024) return EINVAL;
		b=malloc(len?len:1);
		if(wr){
			int cq[3]; guest_read(buf,b,len); cq[0]=PT_CH_IOW; cq[1]=(int)offs; cq[2]=(int)len;
			if(wrall(t->fd,cq,sizeof cq)<0||wrall(t->fd,b,len)<0||rdall(t->fd,rep,sizeof rep)<0){ free(b); return ESRCH; }
		} else {
			int cq[3]; cq[0]=PT_CH_IOR; cq[1]=(int)offs; cq[2]=(int)len;
			if(wrall(t->fd,cq,sizeof cq)<0||rdall(t->fd,rep,sizeof rep)<0||rdall(t->fd,b,len)<0){ free(b); return ESRCH; }
			guest_write(buf,b,len);
		}
		free(b);
		w32(piod+12,len);		/* piod_len = bytes transferred */
		*prv=0; return rep[0];
	}
	if(op==PT_READ_I||op==PT_READ_D){
		if(wrall(t->fd,req,sizeof req)<0||rdall(t->fd,rep,sizeof rep)<0) return ESRCH;
		*prv=(long)(int32_t)rep[1]; return rep[0];		/* NetBSD returns the word */
	}
	if(op==PT_WRITE_I||op==PT_WRITE_D){
		if(wrall(t->fd,req,sizeof req)<0||rdall(t->fd,rep,sizeof rep)<0) return ESRCH;
		*prv=0; return rep[0];
	}
	return EINVAL;
}

/* ======= LWP green threads (cooperative) ================================ *
 * A guest LWP is a saved execution context sharing the ONE guest page table
 * with every other LWP -- threads share memory for free, the hard part in a
 * real kernel and trivial here.  apsim runs one LWP at a time and switches
 * BETWEEN instructions, where the only live state is R[]/CC/signal-delivery
 * (the per-instruction ops[] is rebuilt each time), so no host coroutine
 * stacks are needed -- a switch is a struct copy.  A blocking _lwp_park
 * DEFERS its return: it marks the LWP parked, the scheduler runs others, and
 * at wake the LWP's saved R[0]/carry are set so it resumes past the chmk.
 * Switch points are cooperative: park, exit, wait, and a preemption tick so a
 * CPU-bound LWP still yields.  Single-LWP processes never enter any of this
 * (the tick counter stays astronomically large). */
static __thread uint32_t NB_lwp_private;	/* _lwp_setprivate TCB pointer (TLS), per-LWP */
static uint32_t NB_lwpctl;		/* _lwp_ctl per-LWP fast-info area (guest addr) */
#define NLWP 64
#define LWP_FREE 0
#define LWP_RUN  1
#define LWP_PARK 2
#define LWP_ZOMB 3
/* Each guest LWP is a real host thread; its live execution context (R[]/CC and
 * the per-LWP signal state) lives in that thread's __thread storage, so glwp
 * holds only the scheduling bookkeeping and the wake condvar.  start_* is the
 * one-shot machine context a freshly _lwp_create'd thread copies into its TLS
 * before it starts interpreting. */
struct glwp {
	int lid, state;
	int unpark;			/* unpark token: an unpark arrived before the park */
	int64_t deadline;		/* timed-park absolute wake (ms), -1 = none */
	int detached;
	int waitlid; uint32_t waitdep;	/* _lwp_wait: target lid (0=any, -1=plain park), &departed */
	int wake_err;			/* park/wait result handed to the sleeping thread */
	volatile sig_atomic_t tpending[32];	/* thread-directed pending signals (_lwp_kill) */
	pthread_t th;			/* the host thread running this LWP */
	pthread_cond_t cond;		/* signaled to wake this LWP (unpark / wait done) */
	uint32_t start_R[16]; int start_cc[4];
	uint32_t start_priv, start_sigmask;
};
static struct glwp Lwp[NLWP];
static __thread struct glwp *Cur;	/* the LWP this host thread runs (per-thread) */
static int LidNext=1;
#define PREEMPT_SLICE 20000		/* instructions between GIL hand-off checks */
static __thread int PreemptCtr=PREEMPT_SLICE;	/* countdown to the next yield tick */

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
 * blocks (see lwp_park_wait), so all three share one mutex + condvar. */
static pthread_mutex_t Gil_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  Gil_cond = PTHREAD_COND_INITIALIZER;
static int Gil_held = 0;			/* a thread currently holds the GIL */
static int Gil_want = 0;			/* threads blocked trying to take it */
static unsigned long Gil_gen = 0;	/* bumped on every acquire (hand-off proof) */

static void gil_take(void){
	pthread_mutex_lock(&Gil_mtx);
	while(Gil_held){ Gil_want++; pthread_cond_wait(&Gil_cond,&Gil_mtx); Gil_want--; }
	Gil_held=1; Gil_gen++;
	pthread_cond_broadcast(&Gil_cond);
	pthread_mutex_unlock(&Gil_mtx);
}
static void gil_drop(void){
	pthread_mutex_lock(&Gil_mtx);
	Gil_held=0;
	pthread_cond_broadcast(&Gil_cond);
	pthread_mutex_unlock(&Gil_mtx);
}
static void gil_yield(void){
	pthread_mutex_lock(&Gil_mtx);
	if(Gil_want){				/* someone is waiting: hand off */
		unsigned long g=Gil_gen;
		Gil_held=0; pthread_cond_broadcast(&Gil_cond);
		while(Gil_gen==g) pthread_cond_wait(&Gil_cond,&Gil_mtx);	/* they took it */
		while(Gil_held){ Gil_want++; pthread_cond_wait(&Gil_cond,&Gil_mtx); Gil_want--; }
		Gil_held=1; Gil_gen++; pthread_cond_broadcast(&Gil_cond);
	}
	pthread_mutex_unlock(&Gil_mtx);
}
/* Drop the GIL around a host call that may block indefinitely on the guest's
 * behalf, so siblings run meanwhile.  No-op when this is the only LWP. */
static void gil_block_enter(void){ if(Nlwp>1) gil_drop(); }
static void gil_block_leave(void){ if(Nlwp>1) gil_take(); }
/* Blocking waitpid with the GIL dropped: a caught signal interrupts it (EINTR),
 * which the generic ERESTART filter then handles like any other blocking call. */
static int blk_waitpid(pid_t pid, int *st, int opts){
	int r, se; gil_block_enter(); r=(int)waitpid(pid,st,opts); se=errno; gil_block_leave();
	errno=se; return r;
}

static pthread_condattr_t Cond_attr;		/* monotonic-clock condvars (park deadlines) */
static void lwp_cond_init(pthread_cond_t *c){ pthread_cond_init(c,&Cond_attr); }

static int64_t lwp_now_ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
	return (int64_t)t.tv_sec*1000 + t.tv_nsec/1000000; }
static struct glwp *lwp_by_lid(int lid){ int i;
	for(i=0;i<NLWP;i++) if(Lwp[i].state && Lwp[i].lid==lid) return &Lwp[i]; return 0; }
static void lwp_main_init(void){		/* adopt the running thread as LWP 1 */
	if(Cur) return;
	pthread_condattr_init(&Cond_attr); pthread_condattr_setclock(&Cond_attr,CLOCK_MONOTONIC);
	memset(&Lwp[0],0,sizeof Lwp[0]);
	Lwp[0].lid=1; Lwp[0].state=LWP_RUN; Lwp[0].deadline=-1; Lwp[0].waitlid=-1;
	lwp_cond_init(&Lwp[0].cond); Lwp[0].th=pthread_self();
	Cur=&Lwp[0]; Nlwp=1; LidNext=2;
}
static struct glwp *lwp_alloc(void){ int i;	/* called under the GIL */
	for(i=0;i<NLWP;i++) if(Lwp[i].state==LWP_FREE){
		memset(&Lwp[i],0,sizeof Lwp[i]);
		Lwp[i].lid=LidNext++; Lwp[i].deadline=-1; Lwp[i].waitlid=-1;
		lwp_cond_init(&Lwp[i].cond); return &Lwp[i]; }
	return 0;
}
/* Is a signal deliverable on THIS LWP right now (pending and not blocked here)?
 * A parked LWP that sees one wakes with EINTR so the exec loop can deliver it. */
static int sig_deliverable_here(void){ int s;
	if(!SigRaised) return 0;
	for(s=1;s<32;s++){
		if(Gsigmask & sigbit(s)) continue;
		if(Pending[s] || Cur->tpending[s]) return 1;	/* process- or thread-directed */
	}
	return 0;
}
/* Block Cur until it is unparked, its timed deadline passes, or a signal is
 * deliverable here.  Entered holding the GIL; returns holding it.  Result: 0 on
 * unpark/wait-done, else errno (ETIMEDOUT / EINTR).  The GIL is dropped while
 * asleep so siblings run; a 50 ms poll cap re-checks SigRaised (async handlers
 * cannot signal a condvar) so an all-parked process still wakes to deliver. */
static int lwp_park_wait(void){
	int err=0;
	pthread_mutex_lock(&Gil_mtx);
	Gil_held=0; pthread_cond_broadcast(&Gil_cond);		/* release the GIL */
	for(;;){
		struct timespec ts; int64_t now, wake;
		if(Cur->state!=LWP_PARK){ err=Cur->wake_err; break; }	/* unparked / wait satisfied */
		if(sig_deliverable_here()){ Cur->state=LWP_RUN; err=EINTR; break; }
		now=lwp_now_ms(); wake=now+50;
		if(Cur->deadline>=0){
			if(Cur->deadline<=now){ Cur->state=LWP_RUN; err=ETIMEDOUT; break; }
			if(Cur->deadline<wake) wake=Cur->deadline; }
		ts.tv_sec=wake/1000; ts.tv_nsec=(wake%1000)*1000000L;
		pthread_cond_timedwait(&Cur->cond,&Gil_mtx,&ts);
	}
	while(Gil_held){ Gil_want++; pthread_cond_wait(&Gil_cond,&Gil_mtx); Gil_want--; }
	Gil_held=1; Gil_gen++; pthread_cond_broadcast(&Gil_cond);	/* re-take the GIL */
	pthread_mutex_unlock(&Gil_mtx);
	return err;
}
/* Wake a specific parked LWP with a result.  Safe to call holding the GIL flag
 * (it takes Gil_mtx, which the sleeper releases inside its timedwait). */
static void lwp_wake(struct glwp *t, int err){
	pthread_mutex_lock(&Gil_mtx);
	if(t->state==LWP_PARK){ t->state=LWP_RUN; t->wake_err=err; pthread_cond_signal(&t->cond); }
	pthread_mutex_unlock(&Gil_mtx);
}
static void lwp_wake_waiters(int dead_lid){	/* an LWP exited: wake _lwp_wait blockers */
	int i;
	pthread_mutex_lock(&Gil_mtx);
	for(i=0;i<NLWP;i++){ struct glwp *l=&Lwp[i];
		if(l->state==LWP_PARK && l->waitlid>=0 && (l->waitlid==0 || l->waitlid==dead_lid)){
			if(l->waitdep) w32(l->waitdep,(uint32_t)dead_lid);
			l->state=LWP_RUN; l->wake_err=0; l->waitlid=-1; pthread_cond_signal(&l->cond);
		}
	}
	pthread_mutex_unlock(&Gil_mtx);
}
static void lwp_unpark_lid(int lid){		/* wake a parked LWP, or leave a token */
	struct glwp *t=lwp_by_lid(lid);
	if(!t) return;
	pthread_mutex_lock(&Gil_mtx);
	if(t->state==LWP_PARK && t->waitlid<0){ t->state=LWP_RUN; t->wake_err=0; pthread_cond_signal(&t->cond); }
	else t->unpark=1;
	pthread_mutex_unlock(&Gil_mtx);
}
/* Rouse a target LWP so it notices a thread-directed signal we just set in its
 * tpending[].  Called holding the GIL, so the target is not running guest code:
 * it is parked (condvar-wake it with EINTR), blocked in a host syscall
 * (WAKESIG interrupts it), or waiting for the GIL (it will deliver when it next
 * runs).  Its lwp_park_wait re-checks sig_deliverable_here, so a target that
 * parks right after this still sees the pending signal -- no lost wakeup. */
static void lwp_poke(struct glwp *t)
{
	if(t==Cur) return;			/* self: delivered at our own next boundary */
	pthread_mutex_lock(&Gil_mtx);
	if(t->state==LWP_PARK){ t->state=LWP_RUN; t->wake_err=EINTR; pthread_cond_signal(&t->cond); }
	pthread_mutex_unlock(&Gil_mtx);
	pthread_kill(t->th, WAKESIG);		/* interrupt a host syscall if it is in one */
}
/* Entry point for a freshly _lwp_create'd host thread: load the start context
 * into this thread's TLS, take the GIL, and interpret.  Never returns (the
 * guest's _lwp_exit ends the thread via pthread_exit). */
static void *lwp_thread_main(void *arg){
	struct glwp *l=arg; int i;
	for(i=0;i<16;i++) R[i]=l->start_R[i];
	CC_N=l->start_cc[0]; CC_Z=l->start_cc[1]; CC_V=l->start_cc[2]; CC_C=l->start_cc[3];
	NB_lwp_private=l->start_priv; Gsigmask=l->start_sigmask;
	Cur=l;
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
 * malloc/guest-memory -- they are only in a kernel block or a condvar wait. */
static void lwp_fork_child_reset(void){
	int i; struct glwp keep=*Cur;
	pthread_mutex_init(&Gil_mtx,0); pthread_cond_init(&Gil_cond,0);
	Gil_held=1; Gil_want=0; Gil_gen=0;
	for(i=0;i<NLWP;i++){ Lwp[i].state=LWP_FREE; }
	memset(&Lwp[0],0,sizeof Lwp[0]);
	Lwp[0]=keep;
	Lwp[0].lid=1; Lwp[0].state=LWP_RUN; Lwp[0].deadline=-1; Lwp[0].waitlid=-1;
	Lwp[0].unpark=0; Lwp[0].detached=0; Lwp[0].th=pthread_self();
	lwp_cond_init(&Lwp[0].cond);
	Cur=&Lwp[0]; Nlwp=1; LidNext=2;
}

/* Any signal pending anywhere -- process-directed (Pending[]) or thread-directed
 * to some live LWP (its tpending[]).  Keeps the SigRaised gate hot so a signal
 * left pending here (blocked, or destined for another LWP) still gets delivered:
 * two signals arriving together (a subshell's SIGCHLD racing a kill) used to
 * orphan the second.  Called under the GIL, so reading Lwp[] is safe. */
static int sigs_pending_any(void)
{
	int i, s;
	for(s=1;s<32;s++) if(Pending[s]) return 1;
	for(i=0;i<NLWP;i++){ if(Lwp[i].state==LWP_FREE) continue;
		for(s=1;s<32;s++) if(Lwp[i].tpending[s]) return 1; }
	return 0;
}
/* Deliver at most one pending, unblocked signal between instructions.  Thread-
 * directed signals (_lwp_kill / pthread_kill to THIS LWP) take priority over
 * process-directed ones, and each LWP only delivers signals its own mask leaves
 * unblocked -- so a process-directed signal blocked here is picked up by a
 * sibling that leaves it unblocked (POSIX per-thread masks). */
static void deliver_signals(void)
{
	int s;
	SigRaised = 0;
	for(s=1;s<32;s++){				/* thread-directed, this LWP */
		if(!Cur->tpending[s]) continue;
		if(Gsigmask & sigbit(s)) continue;	/* blocked here: leave pending for us */
		Cur->tpending[s]=0;
		if(Traced && s!=9){ if(PtInjectSig==s){ PtInjectSig=0; deliver_one(s); } else trace_stop(s); }
		else deliver_one(s);
		if(sigs_pending_any()) SigRaised=1;
		return;
	}
	for(s=1;s<32;s++){				/* process-directed */
		if(!Pending[s]) continue;
		if(Gsigmask & sigbit(s)) continue;	/* blocked: a sibling will take it */
		Pending[s]=0;
		if(Traced && s!=9){ if(PtInjectSig==s){ PtInjectSig=0; deliver_one(s); } else trace_stop(s); }
		else deliver_one(s);
		if(sigs_pending_any()) SigRaised=1;
		return;
	}
	if(sigs_pending_any()) SigRaised=1;		/* nothing deliverable here; keep the gate hot */
}

/* Restore the interrupted context on signal return (sentinel `ret`, or an
 * explicit sigreturn(2)).  r0..r11 come from the saved frame; for the reliable
 * path the CPU/mask state comes from the (possibly handler-edited) sigcontext
 * at scp, so sigreturn honors changes to sc_pc/sc_sp/sc_mask. */
static void do_sigreturn(uint32_t scp)
{
	int k;
	if(SigDepth<=0) die("signal return with no saved context (pc=0x%08x)", R[PC]);
	SigDepth--;
	for(k=0;k<12;k++) R[k]=SigSave[SigDepth].r[k];		/* r0..r11 */
	if(scp){						/* 4.2 reliable */
		Gonstack=(int)r32(scp+0); Gsigmask=r32(scp+4);
		R[SP]=r32(scp+8); R[FP]=r32(scp+12); R[AP]=r32(scp+16);
		R[PC]=r32(scp+20); unpack_ps(r32(scp+24));
	} else {						/* 4.1 one-shot */
		R[SP]=SigSave[SigDepth].r[SP]; R[FP]=SigSave[SigDepth].r[FP];
		R[AP]=SigSave[SigDepth].r[AP]; R[PC]=SigSave[SigDepth].r[PC];
		CC_N=SigSave[SigDepth].n; CC_Z=SigSave[SigDepth].z;
		CC_V=SigSave[SigDepth].v; CC_C=SigSave[SigDepth].c;
		Gsigmask=SigSave[SigDepth].oldmask;
	}
	SigRaised=1;				/* a signal blocked during the handler may now deliver */
}

/* Route an emulated CPU fault/trap to a guest handler.  Returns 1 if a handler
 * is installed (and the signal is not blocked) -- the caller aborts the current
 * instruction and the main loop delivers the signal (SIGILL/SIGTRAP/SIGFPE).
 * Returns 0 otherwise, so the caller reports the fault and halts and genuine
 * emulation gaps (unimplemented opcodes) stay visible. */
static int raise_fault(int s)
{
	if(s>0 && s<32 && Traced && !(Gsigmask & sigbit(s))){
		/* under a debugger, a CPU fault (planted bpt, SIGILL/SEGV/...) is a
		 * trace event even with no guest handler: deliver_signals routes it
		 * to trace_stop.  R[PC] already points past the trapping insn. */
		GSI[s].addr=R[PC]; GSI[s].code=1; Pending[s]=1; SigRaised=1;
		return 1;
	}
	if(s>0 && s<32 && Gsig[s]>1 && !(Gsigmask & sigbit(s))){
		GSI[s].code=1;		/* generic subcode: ILL_ILLOPC / TRAP_BRKPT /
					 * FPE_INTDIV / BUS_ADRALN / SEGV_MAPERR are
					 * all 1 -- the plausible default per signal */
		GSI[s].addr=R[PC];	/* mid-instruction, close enough for si_addr */
		GSI[s].pid=0; GSI[s].uid=0; GSI[s].status=0;
		Pending[s]=1; SigRaised=1;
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
 * a few hops or on any non-link. */
static void reroot_links(char *b, size_t bsz)
{
	char t[1024]; ssize_t n; int hops;
	if(!Root) return;
	if(!strncmp(b,"/dev/",5)) return;	/* host devices stay host devices --
						 * /dev/stdin itself is an absolute
						 * symlink (/proc/self/fd/0) that
						 * must resolve on the host */
	for(hops=0;hops<8;hops++){
		n=readlink(b,t,sizeof t - 1);
		if(n<=0 || t[0]!='/') return;
		t[n]=0;
		snprintf(b,bsz,"%s%s",Root,t);
	}
}

/* hostpath_nf: root-map WITHOUT resolving a final absolute symlink -- for the
 * l-family and link-manipulating syscalls (lstat/readlink/unlink/rename/...),
 * which must operate on the link itself; rerooting there would, e.g., make a
 * guest unlink() of a symlink delete its target. */
static char *hostpath_nf(uint32_t gva)
{
	static char bufs[4][2048]; static int bi;
	char *b = bufs[bi=(bi+1)&3];
	char g[1024]; int i=0;
	while(i<1023){ char c=rb(gva++); g[i++]=c; if(!c) break; }
	g[i]=0;
	/* device files pass through to the host (the controlling terminal,
	 * /dev/null, etc.) rather than being rewritten under the guest root --
	 * curses/rogue open /dev/tty for their raw-mode terminal I/O */
	if(!strncmp(g,"/dev/",5)) snprintf(b,2048,"%s",g);
	else if(Root && g[0]=='/') snprintf(b,2048,"%s%s",Root,g);
	else snprintf(b,2048,"%s",g);
	return b;
}
static char *hostpath(uint32_t gva)
{
	char *b = hostpath_nf(gva);
	reroot_links(b,2048);
	return b;
}

/* map a host-side C string through the same guest-root rule (loader paths
 * like a PT_INTERP's /libexec/ld.elf_so, which never sat in guest memory) */
static char *hostpath_s(const char *g)
{
	static char b[2048];
	if(!strncmp(g,"/dev/",5)) snprintf(b,2048,"%s",g);
	else if(Root && g[0]=='/'){ snprintf(b,2048,"%s%s",Root,g); reroot_links(b,2048); }
	else snprintf(b,2048,"%s",g);
	return b;
}

/* read a guest C string verbatim (no root mapping); rotating buffers */
static char *gstr(uint32_t gva)
{
	static char bufs[2][1024]; static int gi;
	char *b=bufs[gi^=1]; int i=0;
	while(i<1023){ char c=rb(gva++); b[i++]=c; if(!c) break; }
	b[i]=0; return b;
}

/* ---- directory reading -------------------------------------------------- *
 * Unix reads directories with read() on the directory fd -- but Linux refuses
 * read() on a directory, so at open() we snapshot the guest-visible directory
 * into the guest's on-disk format and serve read()/lseek() from it.  Two eras:
 *   V7/4.1 (default): fixed 16-byte records {u_short d_ino; char d_name[14]};
 *     a zero d_ino marks a free slot; names <=14, null-padded.
 *   4.2+ (APSIM_DIRFMT=4.2): variable `struct direct` {u_long d_ino; u_short
 *     d_reclen; u_short d_namlen; char d_name[]} in DIRBLKSIZ (512) blocks,
 *     entries never crossing a block (last entry's d_reclen fills to the end). */
#define DIRBLKSIZ 512
static int Dir42;			/* 0 = V7/4.1 16-byte, 1 = 4.2 struct direct */
/* Emulated-kernel era (APSIM_KERNEL): selects the few ABI defaults that aren't
 * already disambiguated by syscall number -- currently the directory format.
 * v7/3bsd/4.1 share one ABI (indistinguishable in a static binary); the real
 * split is <=4.1 vs >=4.2.  "auto" scans the text for 4.2-only syscalls. */
static int Kern=41, KernAuto, DirfmtExplicit;
static int Ksys3;			/* System III (AT&T/USG) personality: 57=utssys,
					 * 62=fcntl, 63=ulimit instead of the BSD meanings */
static int Ksvr2;			/* System V R2: sys3 core + SysV IPC (msgsys 49,
					 * shmsys 52, semsys 53) and lock/plock 45 */
static struct dirsnap { int fd; unsigned char *buf; long len, off; } Dirs[64];

static struct dirsnap *dir_find(int fd)
{
	int i; for(i=0;i<64;i++) if(Dirs[i].buf && Dirs[i].fd==fd) return &Dirs[i];
	return 0;
}
static unsigned char *dir_build(const char *hp, long *plen)
{
	DIR *d=opendir(hp); struct dirent *de;
	unsigned char *buf=0; long cap=0, len=0, blk=0, last=-1;
	if(!d) return 0;
	while((de=readdir(d))){
		int nl=(int)strlen(de->d_name);
		unsigned long ino=(unsigned long)de->d_ino;
		if(!Dir42){			/* V7/4.1: fixed 16-byte record */
			if(nl>14) continue;			/* old FS: names <= 14 */
			if((uint16_t)ino==0) ino=1;		/* 0 would read as a free slot */
			if(len+16>cap){ cap=len+16*64; buf=realloc(buf,cap); memset(buf+len,0,cap-len); }
			buf[len+0]=ino; buf[len+1]=ino>>8;
			memcpy(buf+len+2, de->d_name, nl);	/* null-padded within 14 */
			len+=16;
		} else {			/* 4.2: variable struct direct in 512-byte blocks */
			int rl=8+((nl+1+3)&~3);
			if((uint32_t)ino==0) ino=1;
			if(rl>DIRBLKSIZ) continue;
			if(len-blk+rl > DIRBLKSIZ){		/* close the current block */
				if(last>=0){ long pad=blk+DIRBLKSIZ-last; buf[last+4]=pad; buf[last+5]=pad>>8; }
				len=blk+DIRBLKSIZ; blk=len;
			}
			if(len+rl>cap){ long nc=len+rl+DIRBLKSIZ; buf=realloc(buf,nc); memset(buf+cap,0,nc-cap); cap=nc; }
			buf[len+0]=ino; buf[len+1]=ino>>8; buf[len+2]=ino>>16; buf[len+3]=ino>>24;
			buf[len+4]=rl; buf[len+5]=rl>>8; buf[len+6]=nl; buf[len+7]=nl>>8;
			memcpy(buf+len+8, de->d_name, nl);	/* tail already zeroed */
			last=len; len+=rl;
		}
	}
	closedir(d);
	if(Dir42 && len>blk){		/* extend the last entry to the block boundary */
		if(last>=0){ long pad=blk+DIRBLKSIZ-last; buf[last+4]=pad; buf[last+5]=pad>>8; }
		len=blk+DIRBLKSIZ;
	}
	if(len==0){ long z=Dir42?DIRBLKSIZ:16; buf=realloc(buf,z); memset(buf,0,z); len=z; }
	*plen=len; return buf;
}
static void dir_open(int fd, const char *hp)
{
	int i;
	if(dir_find(fd)) return;
	for(i=0;i<64;i++) if(!Dirs[i].buf){
		long len; unsigned char *b=dir_build(hp,&len);
		if(!b) return;
		Dirs[i].fd=fd; Dirs[i].buf=b; Dirs[i].len=len; Dirs[i].off=0; return;
	}
}
static void dir_close(int fd)
{
	struct dirsnap *s=dir_find(fd);
	if(s){ free(s->buf); s->buf=0; s->fd=-1; s->len=s->off=0; }
}

static int errno_h2g(int e);
static void syscall_ret(uint32_t v1, uint32_t v2, int err)
{
	if(err){ CC_C=1; R[0]=(uint32_t)errno_h2g(err); }
	else { CC_C=0; R[0]=v1; R[1]=v2; }
}

/* Host (Linux) errno -> guest (BSD) errno.  The first 34 are the shared v7
 * inheritance and pass through; above that Linux and BSD diverge completely
 * -- EAGAIN and EDEADLK are literally swapped, and the whole socket range
 * (Linux 88-115) sits at BSD 36-61 -- so a passthrough had NetBSD's perror
 * decoding Linux ECONNREFUSED(111) as "Previous owner died".  BSD numbering
 * here is common to 4.2/4.3/NetBSD (v7/sys3 guests never saw errno > 34, so
 * the mapping is harmless for them). */
static int errno_h2g(int e)
{
	switch(e){
	case EAGAIN:	return 35;	/* EWOULDBLOCK/EAGAIN */
	case EDEADLK:	return 11;
	case ENAMETOOLONG: return 63;
	case ENOLCK:	return 77;
	case ENOSYS:	return 78;
	case ENOTEMPTY:	return 66;
	case ELOOP:	return 62;
	case ENOMSG:	return 83;
	case EIDRM:	return 82;
	case EOVERFLOW:	return 84;
	case EILSEQ:	return 85;
	case ENOTSOCK:	return 38;
	case EDESTADDRREQ: return 39;
	case EMSGSIZE:	return 40;
	case EPROTOTYPE: return 41;
	case ENOPROTOOPT: return 42;
	case EPROTONOSUPPORT: return 43;
	case ESOCKTNOSUPPORT: return 44;
	case EOPNOTSUPP: return 45;
	case EPFNOSUPPORT: return 46;
	case EAFNOSUPPORT: return 47;
	case EADDRINUSE: return 48;
	case EADDRNOTAVAIL: return 49;
	case ENETDOWN:	return 50;
	case ENETUNREACH: return 51;
	case ENETRESET:	return 52;
	case ECONNABORTED: return 53;
	case ECONNRESET: return 54;
	case ENOBUFS:	return 55;
	case EISCONN:	return 56;
	case ENOTCONN:	return 57;
	case ESHUTDOWN:	return 58;
	case ETOOMANYREFS: return 59;
	case ETIMEDOUT:	return 60;
	case ECONNREFUSED: return 61;
	case EHOSTDOWN:	return 64;
	case EHOSTUNREACH: return 65;
	case EALREADY:	return 37;
	case EINPROGRESS: return 36;
	case ESTALE:	return 70;
	case EDQUOT:	return 69;
	default:	return e;	/* 1-34 shared; anything else verbatim */
	}
}

/* fetch syscall arg i (0-based) from the calls frame: ap+4 + 4*i */
static uint32_t sysarg(uint32_t argbase, int i){ return r32(argbase+4*i); }

/* ---- BSD sockets (AF_UNIX + AF_INET), opt-in via APSIM_NET ------------- *
 * The 4.2BSD socket API is the direct ancestor of Linux's: AF_UNIX=1,
 * AF_INET=2, SOCK_STREAM=1, and struct sockaddr{_in} are byte-compatible, so
 * calls pass through to host sockets.  AF_INET addresses (network-order port
 * and address) copy verbatim; AF_UNIX paths are mapped under APSIM_ROOT.
 * AF_INET means the guest gets real host network access, hence the opt-in. */
static int Gnet;			/* APSIM_NET: sockets enabled */

/* guest sockaddr at gaddr -> host *ss; returns host addrlen, or -1 if the
 * address family is unsupported.  4.2BSD lays out {u16 family, ...}; the
 * 4.3-Reno/NetBSD form is {u8 len, u8 family, ...} -- reading a 16-bit
 * family under NetBSD yielded len|family<<8 and every connect() failed
 * "address family not supported". */
static int sockaddr_g2h(uint32_t gaddr, struct sockaddr_storage *ss)
{
	int fam = Knetbsd ? rb(gaddr+1) : r16(gaddr);
	memset(ss, 0, sizeof *ss);
	if(fam==AF_INET){			/* 16-byte sockaddr_in, fields verbatim */
		struct sockaddr_in *si=(struct sockaddr_in*)ss;
		si->sin_family=AF_INET;
		guest_read(gaddr+2, &si->sin_port, 2);		/* network order */
		guest_read(gaddr+4, &si->sin_addr, 4);		/* network order */
		return sizeof *si;
	}
	if(fam==AF_UNIX){			/* path mapped under the guest root */
		struct sockaddr_un *su=(struct sockaddr_un*)ss;
		char *hp=hostpath(gaddr+2);
		su->sun_family=AF_UNIX;
		strncpy(su->sun_path, hp, sizeof su->sun_path - 1);
		return (int)(2 + strlen(su->sun_path) + 1);
	}
	return -1;
}
/* host sockaddr -> guest (family LE, INET port/addr verbatim); writes the
 * 16-byte generic form and, if glenp, the length. */
static void sockaddr_h2g(struct sockaddr *sa, uint32_t gaddr, uint32_t glenp)
{
	unsigned char b[16];
	if(gaddr){
		memset(b,0,sizeof b);
		if(Knetbsd){ b[0]=16; b[1]=sa->sa_family & 0xff; }	/* sa_len, sa_family */
		else b[0]=sa->sa_family & 0xff;		/* u_short family, little-endian */
		if(sa->sa_family==AF_INET){
			struct sockaddr_in *si=(struct sockaddr_in*)sa;
			memcpy(b+2,&si->sin_port,2); memcpy(b+4,&si->sin_addr,4);
		}
		guest_write(gaddr, b, sizeof b);
	}
	if(glenp) w32(glenp, 16);
}

/* translate a guest (level, optname) to host; -1 if unmapped.  Only SOL_SOCKET
 * option numbers differ; IPPROTO_IP/TCP options align with Linux. */
static int sockopt_g2h(int lvl, int opt, int *hl, int *ho)
{
	if(lvl==0xffff){			/* guest SOL_SOCKET */
		*hl=SOL_SOCKET;
		switch(opt){
		case 0x0001: *ho=SO_DEBUG;     return 0;  case 0x0004: *ho=SO_REUSEADDR; return 0;
		case 0x0008: *ho=SO_KEEPALIVE; return 0;  case 0x0010: *ho=SO_DONTROUTE; return 0;
		case 0x0020: *ho=SO_BROADCAST; return 0;  case 0x0080: *ho=SO_LINGER;    return 0;
		case 0x0100: *ho=SO_OOBINLINE; return 0;  case 0x1001: *ho=SO_SNDBUF;    return 0;
		case 0x1002: *ho=SO_RCVBUF;    return 0;  case 0x1007: *ho=SO_ERROR;     return 0;
		case 0x1008: *ho=SO_TYPE;      return 0;
		default: return -1;
		}
	}
	*hl=lvl; *ho=opt; return 0;
}
/* gather guest iov[iovc] into a fresh host buffer (*ptotal = byte count) */
/* Upper bound on any single guest-driven host allocation (read/write/iov/...).
 * A guest that asks for more gets a short transfer, which is always legal; the
 * point is that a bogus or extreme length can neither overflow a size nor make
 * the host allocate gigabytes.  16 MiB comfortably covers real guest I/O. */
#define GIOMAX (16u*1024*1024)

static char *iov_gather(uint32_t iovp, uint32_t iovc, long *ptotal)
{
	size_t total=0, off=0; uint32_t i; char *b;
	if(iovc>1024) iovc=1024;			/* bound the vector count (IOV_MAX) */
	for(i=0;i<iovc;i++){ int32_t l=(int32_t)r32(iovp+i*8+4);	/* checked, non-negative sum */
		if(l<=0) continue;
		if((size_t)l > GIOMAX-total){ total=GIOMAX; break; }
		total+=(size_t)l; }
	b=malloc(total?total:1); if(!b){ *ptotal=0; return 0; }
	for(i=0;i<iovc && off<total;i++){ uint32_t base=r32(iovp+i*8); int32_t l=(int32_t)r32(iovp+i*8+4);
		size_t c; if(l<=0) continue; c=(size_t)l; if(c>total-off) c=total-off;
		guest_read(base, b+off, c); off+=c; }
	*ptotal=(long)off; return b;
}
/* scatter n bytes from b into guest iov[iovc] */
static void iov_scatter(uint32_t iovp, uint32_t iovc, char *b, long n)
{
	long off=0; uint32_t i;
	for(i=0;i<iovc && off<n;i++){ uint32_t base=r32(iovp+i*8), len=r32(iovp+i*8+4);
		long c=len; if(c>n-off) c=n-off; guest_write(base, b+off, c); off+=c; }
}

/* ---- terminal (gtty/stty/ioctl on 4.1 sgttyb) -------------------------- *
 * 4.1 uses old-style ioctl codes (('t'<<8)|n) and the 6-byte sgttyb:
 * char ispeed,ospeed,erase,kill; short flags.  We reflect the flags onto
 * host termios (raw/cbreak/echo) so interactive/curses guests behave. */
#define SG_XTABS 0x0400
#define SG_RAW   0x0020
#define SG_CRMOD 0x0010
#define SG_ECHO  0x0008
#define SG_CBREAK 0x0002
#define B_TIOCGETP 0x7408
#define B_TIOCSETP 0x7409
#define B_TIOCSETN 0x740a
#define B_TIOCFLUSH 0x7410
#define B_TIOCGWINSZ 0x7468	/* _IOR('t',104): 4.3+ curses window-size query */
#define B_TIOCGPGRP 0x7477	/* _IOR('t',119): get tty foreground process group */
#define B_TIOCSPGRP 0x7476	/* _IOW('t',118): set tty foreground process group */
static int guest_flags_of(int fd)
{
	struct termios t; int fl=SG_ECHO|SG_CRMOD;
	if(tcgetattr(fd,&t)!=0) return -1;		/* not a tty */
	fl=0;
	if(t.c_lflag&ECHO) fl|=SG_ECHO;
	if(!(t.c_lflag&ICANON)) fl|= (t.c_lflag&ISIG)?SG_CBREAK:SG_RAW;
	if(t.c_oflag&OPOST) fl|=SG_CRMOD;
	return fl;
}
static void apply_guest_flags(int fd, int fl)
{
	struct termios t;
	if(getenv("APSIM_TTYDBG")){ char b[80]; sprintf(b,"[TIOCSETP fd=%d fl=0x%x raw=%d cbreak=%d echo=%d crmod=%d]\n", fd, fl, !!(fl&SG_RAW),!!(fl&SG_CBREAK),!!(fl&SG_ECHO),!!(fl&SG_CRMOD)); write(2,b,strlen(b)); }
	if(tcgetattr(fd,&t)!=0) return;
	if(fl&SG_RAW){ cfmakeraw(&t); }
	else {
		t.c_lflag |= ISIG|IEXTEN;
		if(fl&SG_CBREAK) t.c_lflag &= ~ICANON; else t.c_lflag |= ICANON;
		if(fl&SG_ECHO) t.c_lflag |= ECHO; else t.c_lflag &= ~ECHO;
		t.c_oflag = (fl&SG_CRMOD)? (t.c_oflag|OPOST) : (t.c_oflag&~OPOST);
	}
	tcsetattr(fd,TCSANOW,&t);
}
/* NetBSD <-> host termios.  Both the flag-bit values and the c_cc[] indices
 * differ, so translate the ones that matter for interactive/job-control use.
 * NetBSD struct termios: c_iflag@0 c_oflag@4 c_cflag@8 c_lflag@12
 * c_cc[20]@16 c_ispeed@36 c_ospeed@40 (44 bytes). */
#define NBT_ISIG 0x80u
#define NBT_ICANON 0x100u
#define NBT_ECHO 0x8u
#define NBT_ECHOE 0x2u
#define NBT_ECHOK 0x4u
#define NBT_ECHONL 0x10u
#define NBT_ECHOCTL 0x40u
#define NBT_IEXTEN 0x400u
#define NBT_TOSTOP 0x400000u
#define NBT_NOFLSH 0x80000000u
#define NBT_BRKINT 0x2u
#define NBT_ISTRIP 0x20u
#define NBT_INLCR 0x40u
#define NBT_IGNCR 0x80u
#define NBT_ICRNL 0x100u
#define NBT_IXON 0x200u
#define NBT_IXOFF 0x400u
#define NBT_OPOST 0x1u
#define NBT_ONLCR 0x2u
/* NetBSD c_cc index -> host c_cc index, by meaning */
static const struct { int nb, host; } nbt_cc[] = {
	{0,VEOF},{1,VEOL},{3,VERASE},{4,VWERASE},{5,VKILL},{6,VREPRINT},
	{8,VINTR},{9,VQUIT},{10,VSUSP},{12,VSTART},{13,VSTOP},{14,VLNEXT},
	{15,VDISCARD},{16,VMIN},{17,VTIME} };

static void termios_h2g(uint32_t g, const struct termios *t)
{
	uint32_t il=0,ol=0,ll=0; unsigned i;
	if(t->c_iflag&BRKINT)il|=NBT_BRKINT; if(t->c_iflag&ISTRIP)il|=NBT_ISTRIP;
	if(t->c_iflag&INLCR)il|=NBT_INLCR;   if(t->c_iflag&IGNCR)il|=NBT_IGNCR;
	if(t->c_iflag&ICRNL)il|=NBT_ICRNL;   if(t->c_iflag&IXON)il|=NBT_IXON;
	if(t->c_iflag&IXOFF)il|=NBT_IXOFF;
	if(t->c_oflag&OPOST)ol|=NBT_OPOST;   if(t->c_oflag&ONLCR)ol|=NBT_ONLCR;
	if(t->c_lflag&ISIG)ll|=NBT_ISIG;     if(t->c_lflag&ICANON)ll|=NBT_ICANON;
	if(t->c_lflag&ECHO)ll|=NBT_ECHO;     if(t->c_lflag&ECHOE)ll|=NBT_ECHOE;
	if(t->c_lflag&ECHOK)ll|=NBT_ECHOK;   if(t->c_lflag&ECHONL)ll|=NBT_ECHONL;
	if(t->c_lflag&ECHOCTL)ll|=NBT_ECHOCTL; if(t->c_lflag&IEXTEN)ll|=NBT_IEXTEN;
	if(t->c_lflag&TOSTOP)ll|=NBT_TOSTOP; if(t->c_lflag&NOFLSH)ll|=NBT_NOFLSH;
	w32(g+0,il); w32(g+4,ol); w32(g+8,0x1500);	/* c_cflag ~ CS8|CREAD (unused) */
	w32(g+12,ll);
	for(i=0;i<20;i++) wb(g+16+i,0);
	for(i=0;i<sizeof nbt_cc/sizeof nbt_cc[0];i++) wb(g+16+nbt_cc[i].nb, t->c_cc[nbt_cc[i].host]);
	w32(g+36,9600); w32(g+40,9600);
}
/* overlay the guest's translatable flags onto the CURRENT host termios (so the
 * cflag/speed the host chose for the pty are preserved) */
static void termios_g2h(uint32_t g, struct termios *t)
{
	uint32_t il=r32(g+0), ol=r32(g+4), ll=r32(g+12); unsigned i;
	t->c_iflag &= ~(BRKINT|ISTRIP|INLCR|IGNCR|ICRNL|IXON|IXOFF);
	if(il&NBT_BRKINT)t->c_iflag|=BRKINT; if(il&NBT_ISTRIP)t->c_iflag|=ISTRIP;
	if(il&NBT_INLCR)t->c_iflag|=INLCR;   if(il&NBT_IGNCR)t->c_iflag|=IGNCR;
	if(il&NBT_ICRNL)t->c_iflag|=ICRNL;   if(il&NBT_IXON)t->c_iflag|=IXON;
	if(il&NBT_IXOFF)t->c_iflag|=IXOFF;
	t->c_oflag &= ~(OPOST|ONLCR);
	if(ol&NBT_OPOST)t->c_oflag|=OPOST;   if(ol&NBT_ONLCR)t->c_oflag|=ONLCR;
	t->c_lflag &= ~(ISIG|ICANON|ECHO|ECHOE|ECHOK|ECHONL|ECHOCTL|IEXTEN|TOSTOP|NOFLSH);
	if(ll&NBT_ISIG)t->c_lflag|=ISIG;     if(ll&NBT_ICANON)t->c_lflag|=ICANON;
	if(ll&NBT_ECHO)t->c_lflag|=ECHO;     if(ll&NBT_ECHOE)t->c_lflag|=ECHOE;
	if(ll&NBT_ECHOK)t->c_lflag|=ECHOK;   if(ll&NBT_ECHONL)t->c_lflag|=ECHONL;
	if(ll&NBT_ECHOCTL)t->c_lflag|=ECHOCTL; if(ll&NBT_IEXTEN)t->c_lflag|=IEXTEN;
	if(ll&NBT_TOSTOP)t->c_lflag|=TOSTOP; if(ll&NBT_NOFLSH)t->c_lflag|=NOFLSH;
	for(i=0;i<sizeof nbt_cc/sizeof nbt_cc[0];i++) t->c_cc[nbt_cc[i].host]=rb(g+16+nbt_cc[i].nb);
}

/* returns errno (0 = ok) */
static int do_tty(int fd, uint32_t request, uint32_t argp)
{
	int fl;
	switch(request & 0xffff){	/* match old-style code; ignore IOC_IN/OUT+size bits */
	case B_TIOCGETP: {
		fl=guest_flags_of(fd); if(fl<0) return ENOTTY;
		wb(argp+0,13); wb(argp+1,13);		/* ispeed/ospeed = B9600 */
		wb(argp+2,0177); wb(argp+3,025);	/* erase=DEL, kill=^U */
		w16(argp+4, fl); return 0; }
	case B_TIOCGPGRP: { int pg=tcgetpgrp(fd); if(pg<0) return errno; w32(argp,(uint32_t)pg); return 0; }
	case B_TIOCSPGRP: { if(tcsetpgrp(fd,(pid_t)r32(argp))<0) return errno; return 0; }
	case B_TIOCSETP: case B_TIOCSETN:
		if(guest_flags_of(fd)<0) return ENOTTY;
		apply_guest_flags(fd, r16(argp+4)); return 0;
	case B_TIOCFLUSH:
		return 0;
	case B_TIOCGWINSZ: {	/* 4.3+ curses reads the window size here */
		struct winsize w;
		if(guest_flags_of(fd)<0) return ENOTTY;
		memset(&w,0,sizeof w);		/* zero => guest falls back to termcap li#/co# */
		ioctl(fd, TIOCGWINSZ, &w);	/* report the real host tty size when available */
		w16(argp+0, w.ws_row); w16(argp+2, w.ws_col);
		w16(argp+4, w.ws_xpixel); w16(argp+6, w.ws_ypixel);
		return 0; }
	case 0x7413: {		/* TIOCGETA (NetBSD termios) */
		struct termios t;
		if(tcgetattr(fd,&t)<0) return errno;
		termios_h2g(argp,&t); return 0; }
	case 0x7414: case 0x7415: case 0x7416: {  /* TIOCSETA / TIOCSETAW / TIOCSETAF */
		struct termios t; int act;
		if(tcgetattr(fd,&t)<0) return errno;	/* keep host cflag/speed */
		termios_g2h(argp,&t);
		act = (request&0xffff)==0x7415?TCSADRAIN : (request&0xffff)==0x7416?TCSAFLUSH : TCSANOW;
		if(tcsetattr(fd,act,&t)<0) return errno; return 0; }
	default:
		if(guest_flags_of(fd)<0) return ENOTTY;
		return 0;			/* accept other tty ioctls silently */
	}
}

/* write a host struct stat into the guest's 32-byte 4.1 stat layout */
static void put_guest_stat(uint32_t dst, struct stat *st)
{
	w16(dst+0, st->st_dev); w16(dst+2, (uint16_t)st->st_ino);
	w16(dst+4, st->st_mode); w16(dst+6, st->st_nlink);
	w16(dst+8, st->st_uid); w16(dst+10, st->st_gid);
	w16(dst+12, st->st_rdev); w16(dst+14, 0);
	w32(dst+16, (uint32_t)st->st_size);
	w32(dst+20, (uint32_t)st->st_atime);
	w32(dst+24, (uint32_t)st->st_mtime);
	w32(dst+28, (uint32_t)st->st_ctime);
}

/* 4.2BSD grew struct stat: 4-byte ino, spare-padded times, and st_blksize/
 * st_blocks -- a 64-byte layout on VAX (pcc aligns long to 4).  stat/lstat/
 * fstat got new syscall numbers (38/40/62) for it; the old 18/28 stay for
 * 4.1 compat.  Fields as/ld/cc actually read: dev, ino, mode, size, times. */
static void put_guest_stat42(uint32_t d, struct stat *st)
{
	w16(d+0, st->st_dev);      w32(d+4, (uint32_t)st->st_ino);
	w16(d+8, st->st_mode);     w16(d+10, st->st_nlink);
	w16(d+12, st->st_uid);     w16(d+14, st->st_gid);
	w16(d+16, st->st_rdev);
	w32(d+20, (uint32_t)st->st_size);
	w32(d+24, (uint32_t)st->st_atime); w32(d+28, 0);
	w32(d+32, (uint32_t)st->st_mtime); w32(d+36, 0);
	w32(d+40, (uint32_t)st->st_ctime); w32(d+44, 0);
	w32(d+48, 1024);				/* st_blksize */
	w32(d+52, (uint32_t)((st->st_size+511)/512));	/* st_blocks */
	w32(d+56, 0); w32(d+60, 0);			/* st_spare4[2] */
}

/* NetBSD "50" struct stat (64-bit dev/ino/off/time, 64-bit-time_t timespecs).
 * VAX BIGGEST_ALIGNMENT is 32 bits, so every field packs at 4-byte alignment;
 * total size 124.  Only the time seconds' low 32 bits are filled (dates fit). */
static void put_guest_stat_nb(uint32_t d, struct stat *st)
{
	uint64_t dev=st->st_dev, ino=st->st_ino, rdev=st->st_rdev;
	int64_t sz=st->st_size, blk=st->st_blocks;
	w32(d+0,(uint32_t)dev);   w32(d+4,(uint32_t)(dev>>32));	/* st_dev  */
	w32(d+8, st->st_mode);					/* st_mode */
	w32(d+12,(uint32_t)ino);  w32(d+16,(uint32_t)(ino>>32));	/* st_ino  */
	w32(d+20, st->st_nlink);				/* st_nlink*/
	w32(d+24, map_uid(st->st_uid)); w32(d+28, map_gid(st->st_gid));
	w32(d+32,(uint32_t)rdev); w32(d+36,(uint32_t)(rdev>>32));/* st_rdev */
	w32(d+40,(uint32_t)st->st_atime); w32(d+44,0); w32(d+48,0);	/* atim {sec64,nsec} */
	w32(d+52,(uint32_t)st->st_mtime); w32(d+56,0); w32(d+60,0);	/* mtim */
	w32(d+64,(uint32_t)st->st_ctime); w32(d+68,0); w32(d+72,0);	/* ctim */
	w32(d+76,0); w32(d+80,0); w32(d+84,0);			/* birthtim */
	w32(d+88,(uint32_t)sz);   w32(d+92,(uint32_t)(sz>>32));	/* st_size */
	w32(d+96,(uint32_t)blk);  w32(d+100,(uint32_t)(blk>>32));/* st_blocks */
	w32(d+104, st->st_blksize?st->st_blksize:1024);		/* st_blksize */
	w32(d+108,0); w32(d+112,0); w32(d+116,0); w32(d+120,0);	/* flags,gen,spare[2] */
}

/* NetBSD struct statvfs, the modern layout the "...90" syscalls (483-486)
 * serve -- the 90 versions the *interface*; the pre-9.99 small struct lives at
 * the compat_90_* numbers.  VAX packing: flag@0 bsize@4 frsize@8 iosize@12
 * (u32); blocks/bfree/bavail/bresvd@16 and files/ffree/favail/fresvd@48 (u64);
 * r/w stats@80; fsidx@112 fsid@120 namemax@124 owner@128; f_spare = u64[4]
 * @132; fstypename@164[32] mntonname@196[1024] mntfromname@1220[1024]
 * mntfromlabel@2244[1024] = 3268 bytes.  Filled from the host filesystem
 * holding `hpath` (or fd), presented as a single ffs root. */
#define NB_STATVFS_SZ 3268
static void w64(uint32_t va, uint64_t v){ w32(va,(uint32_t)v); w32(va+4,(uint32_t)(v>>32)); }
static int put_guest_statvfs(uint32_t g, const char *hpath, int fd)
{
	struct statvfs sv; uint32_t i;
	if(fd>=0 ? fstatvfs(fd,&sv) : statvfs(hpath?hpath:"/", &sv)) return errno;
	for(i=0;i<NB_STATVFS_SZ;i+=4) w32(g+i,0);
	w32(g+4,  sv.f_bsize?  (uint32_t)sv.f_bsize :512);	/* f_bsize  */
	w32(g+8,  sv.f_frsize? (uint32_t)sv.f_frsize:512);	/* f_frsize */
	w32(g+12, sv.f_bsize?  (uint32_t)sv.f_bsize :8192);	/* f_iosize */
	w64(g+16, sv.f_blocks); w64(g+24, sv.f_bfree);
	w64(g+32, sv.f_bavail);					/* f_bresvd stays 0 */
	w64(g+48, sv.f_files);  w64(g+56, sv.f_ffree);
	w64(g+64, sv.f_favail);
	w32(g+124, sv.f_namemax? (uint32_t)sv.f_namemax:255);	/* f_namemax */
	w32(g+128, Guid);					/* f_owner */
	guest_write(g+164, "ffs", 4);				/* f_fstypename */
	guest_write(g+196, "/", 2);				/* f_mntonname */
	guest_write(g+1220, "/dev/ra0a", 10);			/* f_mntfromname */
	return 0;
}

static uint32_t load_aout(const char *path);
static uint32_t load_image(const char *path);
static uint32_t setup_stack(int argc, char **argv, char **envp);
static uint32_t setup_stack_nb(int argc, char **argv, char **envp);
static int Knetbsd;			/* NetBSD ELF personality (defined at load_elf) */
static uint32_t NB_ps_strings;		/* r9 (ps_strings) for the started image */
static uint32_t NB_mmap_next;		/* anonymous-mmap bump allocator */

/* execve: gather argv/envp out of the OLD guest image, tear it down, load
 * the new binary, and rebuild the stack -- then the exec() loop resumes at
 * the new entry.  Runs in the same host process (usually a forked child),
 * so this simply reinitializes the emulated state.  Returns 0 on success
 * (no syscall return -- new image), or an errno. */
static int do_execve(uint32_t pathva, uint32_t argvva, uint32_t envpva)
{
	char *path = strdup(hostpath(pathva));
	char *argv[256], *envp[256]; int argc=0, envc=0, i;
	uint32_t p;
	FILE *tf;
	uint32_t entry, sp;
	/* verify it exists and is a VAX a.out before destroying the old image */
	tf=fopen(path,"rb");
	if(!tf){ free(path); return errno; }
	{ unsigned char m[4]; uint32_t mag; int is_elf;
	  if(fread(m,1,4,tf)!=4){ fclose(tf); free(path); return ENOEXEC; }
	  mag=m[0]|m[1]<<8|m[2]<<16|(uint32_t)m[3]<<24; fclose(tf);
	  is_elf = (m[0]==0x7f && m[1]=='E' && m[2]=='L' && m[3]=='F');
	  if(!is_elf && mag!=0407 && mag!=0410 && mag!=0413){ free(path); return ENOEXEC; } }
	/* copy argv strings to host memory (still reading the old image) */
	for(p=argvva; argc<255; p+=4){
		uint32_t s=r32(p); if(!s) break;
		char b[1024]; int n=0; while(n<1023){ char c=rb(s+n); b[n++]=c; if(!c)break; } b[n]=0;
		argv[argc++]=strdup(b);
	}
	argv[argc]=0;
	for(p=envpva; envpva && envc<255; p+=4){
		uint32_t s=r32(p); if(!s) break;
		char b[1024]; int n=0; while(n<1023){ char c=rb(s+n); b[n++]=c; if(!c)break; } b[n]=0;
		envp[envc++]=strdup(b);
	}
	envp[envc]=0;
	/* exec signal semantics: caught handlers reset to SIG_DFL (their addresses
	 * belong to the old image); ignored stay ignored; the mask is preserved. */
	for(i=1;i<32;i++){
		if(Gsig[i]>1) Gsig[i]=0;
		Gsig_reliable[i]=0; Gsig_mask[i]=0; Gsig_onstack[i]=0; Gsig_flags[i]=0;
		NbTramp[i]=0;
		sync_sigign(i);
	}
	Gonstack=0; AltSp=0; SigDepth=0; Susp_pending=0;
	/* tear down and load the new image */
	mem_reset();
	entry = load_image(path);
	sp = Knetbsd ? setup_stack_nb(argc, argv, envc?envp:0)
		     : setup_stack(argc, argv, envc?envp:0);
	for(i=0;i<16;i++) R[i]=0;
	R[SP]=sp; R[FP]=sp; R[AP]=sp; R[PC]=entry;
	if(Knetbsd){ R[9]=NB_ps_strings; R[7]=0; }
	CC_N=CC_Z=CC_V=CC_C=0;
	free(path);
	for(i=0;i<argc;i++) free(argv[i]);
	for(i=0;i<envc;i++) free(envp[i]);
	if(Traced){ Pending[5]=1; SigRaised=1; GSI[5].code=3; }	/* SIGTRAP exec-stop
							 * (si_code TRAP_EXEC) before the first
							 * instruction of the new image; the code
							 * matters -- nbsd gdb re-tags the stopped
							 * thread's ptid only for code > SI_USER */
	return 0;
}

/* ---- System V IPC (APSIM_KERNEL=svr2): msgsys 49, semsys 53, shmsys 52 --- *
 * The SVR2-VAX multiplexed IPC calls translate to host SysV IPC.  The IPC
 * flag/mode bits (IPC_CREAT/EXCL/NOWAIT, IPC_RMID/SET/STAT) are identical to
 * the host's; only the sem-specific semctl commands differ, and long/time_t
 * widen 4->8 on the LP64 host, so the *id_ds structs are translated field by
 * field to/from the guest's 32-bit VAX layout.  Guest fork() is a real host
 * fork(), so a host IPC object created in one guest process is shared by its
 * children exactly as on the real kernel.  Shared memory attaches host SysV
 * segments directly into the guest page table (see the shmatt machinery by
 * mem_reset), so attached pages are genuinely shared across guest processes.
 *
 * Guest ipc_perm: uid@0 gid@2 cuid@4 cgid@6 mode@8 seq@10 (ushort) key@12(long) = 16B */
static void ipcperm_h2g(uint32_t g, const struct ipc_perm *p){
	w16(g+0,p->uid); w16(g+2,p->gid); w16(g+4,p->cuid); w16(g+6,p->cgid);
	w16(g+8,p->mode); w16(g+10,p->__seq); w32(g+12,(uint32_t)p->__key);
}
static void ipcperm_g2h(uint32_t g, struct ipc_perm *p){	/* only user-settable fields */
	p->uid=r16(g+0); p->gid=r16(g+2); p->mode=r16(g+8);
}
/* clamp a host counter to the 16-bit SVR2 field it must fit in */
static uint16_t clamp16(unsigned long v){ return v>0xffff ? 0xffff : (uint16_t)v; }
/* guest msqid_ds: perm@0 cbytes@24 qnum@26 qbytes@28 lspid@30 lrpid@32
 * (2-byte pad) stime@36 rtime@40 ctime@44 = 48B.  cbytes/qnum/qbytes are
 * 16-bit on SVR2, so host values (Linux MSGMNB is 65536) are clamped. */
static void msqid_h2g(uint32_t g, const struct msqid_ds *m){
	ipcperm_h2g(g+0,&m->msg_perm);
	w16(g+24,clamp16(m->__msg_cbytes)); w16(g+26,clamp16(m->msg_qnum));
	w16(g+28,clamp16(m->msg_qbytes));   w16(g+30,(uint16_t)m->msg_lspid);
	w16(g+32,(uint16_t)m->msg_lrpid);
	w32(g+36,(uint32_t)m->msg_stime); w32(g+40,(uint32_t)m->msg_rtime);
	w32(g+44,(uint32_t)m->msg_ctime);
}
static void msqid_g2h(uint32_t g, struct msqid_ds *m){	/* IPC_SET: perm + qbytes */
	ipcperm_g2h(g+0,&m->msg_perm); m->msg_qbytes=r16(g+28);
}
/* guest semid_ds: perm@0 (ptr@16) nsems@20 (2-byte pad) otime@24 ctime@28 = 32B */
static void semid_h2g(uint32_t g, const struct semid_ds *s){
	ipcperm_h2g(g+0,&s->sem_perm); w16(g+20,(uint16_t)s->sem_nsems);
	w32(g+24,(uint32_t)s->sem_otime); w32(g+28,(uint32_t)s->sem_ctime);
}
/* Guest SVR2 shmid_ds: perm@0(16) segsz@16 reg_rw@20 reg_ro@24 lpid@28
 * cpid@30 nattch@32 cnattch@34 atime@36 dtime@40 ctime@44 = 48 bytes
 * (the region pointers are kernel-internal; presented as 0) */
static void shmid_h2g(uint32_t g, const struct shmid_ds *s)
{
	ipcperm_h2g(g+0,&s->shm_perm);
	w32(g+16,(uint32_t)s->shm_segsz);
	w32(g+20,0); w32(g+24,0);
	w16(g+28,(uint16_t)s->shm_lpid); w16(g+30,(uint16_t)s->shm_cpid);
	w16(g+32,(uint16_t)s->shm_nattch); w16(g+34,0);
	w32(g+36,(uint32_t)s->shm_atime); w32(g+40,(uint32_t)s->shm_dtime);
	w32(g+44,(uint32_t)s->shm_ctime);
}
/* SVR2 semctl command number -> host command number (the GET/SET cmds differ) */
static int semcmd_g2h(int c){
	switch(c){
	case 0: return IPC_RMID; case 1: return IPC_SET; case 2: return IPC_STAT;
	case 3: return GETNCNT;  case 4: return GETPID;  case 5: return GETVAL;
	case 6: return GETALL;   case 7: return GETZCNT; case 8: return SETVAL;
	case 9: return SETALL;   default: return -1; }
}

/* ---- kqueue/kevent (tail -f and friends) -------------------------------- *
 * A kqueue is a placeholder host fd (dup of /dev/null) so guest fd numbering
 * and close() behave; the registered filters live in a side table.  kevent()
 * applies the changelist, then polls: EVFILT_READ/WRITE via host poll(),
 * EVFILT_VNODE by watching fstat deltas (size growth = NOTE_EXTEND|WRITE,
 * mtime = NOTE_WRITE, nlink 0 = NOTE_DELETE), EVFILT_TIMER by its interval.
 * A 100ms re-check approximates event delivery well enough for the real
 * consumers (tail -f sleeps in kevent and re-reads on NOTE_WRITE).
 * struct kevent (NetBSD 10, VAX): ident@0 filter@4 flags@8 fflags@12
 * data@16(i64) udata@24 = 28 bytes. */
#define KQ_MAX 8
#define KQEV_MAX 32
struct kqev { int live; uint32_t ident, filter, flags, fflags, udata;
	off_t vsize; time_t vmtime; nlink_t vnlink;	/* VNODE watch state */
	int64_t tnext_ms, tival_ms; };			/* TIMER state */
static struct kq { int fd; struct kqev ev[KQEV_MAX]; } Kq[KQ_MAX];
static struct kq *kq_find(int fd){
	int i;
	if(fd<=0) return 0;		/* 0 marks a free slot, never a kqueue */
	for(i=0;i<KQ_MAX;i++) if(Kq[i].fd==fd) return &Kq[i];
	return 0; }
static int64_t now_ms(void){
	struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
	return (int64_t)ts.tv_sec*1000 + ts.tv_nsec/1000000; }

/* ---- KERN_PROC2 (ps): the guest process table from host /proc ---------- *
 * With the real-fork model every guest process IS a host process, so the
 * guest's process table is exactly the set of live host processes running
 * this same apsim binary.  Enumerate /proc, keep entries whose /proc/N/exe
 * matches our own, and translate each /proc/N/stat line into a NetBSD
 * struct kinfo_proc2 (680 bytes; layout verified identical under 4- and
 * 8-byte alignment rules, so the offsets below are safe on any host).  The
 * guest program NAME comes from /proc/N/comm, which load_image publishes
 * via prctl(PR_SET_NAME) at every image load. */
struct hostproc {
	int pid, ppid, pgrp, sess, tty; char st; char comm[32];
	unsigned long long utime, stime, starttime;
};
static int hostproc_scan(struct hostproc *hp, int max)
{
	static char selfexe[1024]; static int selflen=-1;
	char p[300], exe[1024]; DIR *d; struct dirent *de; int n=0;
	if(selflen<0) selflen=(int)readlink("/proc/self/exe",selfexe,sizeof selfexe -1);
	if(selflen<=0) return 0;
	if(!(d=opendir("/proc"))) return 0;
	while(n<max && (de=readdir(d))){
		FILE *f; int l; char *cp, *q;
		struct hostproc *h=&hp[n];
		if(de->d_name[0]<'0'||de->d_name[0]>'9') continue;
		snprintf(p,sizeof p,"/proc/%s/exe",de->d_name);
		l=(int)readlink(p,exe,sizeof exe -1);
		if(l!=selflen || memcmp(exe,selfexe,l)) continue;
		snprintf(p,sizeof p,"/proc/%s/stat",de->d_name);
		if(!(f=fopen(p,"r"))) continue;
		{ char line[512];
		  if(!fgets(line,sizeof line,f)){ fclose(f); continue; }
		  fclose(f);
		  cp=strrchr(line,')'); if(!cp) continue;
		  h->pid=atoi(line);
		  q=strchr(line,'('); h->comm[0]=0;
		  if(q && cp>q){ int cl=(int)(cp-q-1); if(cl>31)cl=31; memcpy(h->comm,q+1,cl); h->comm[cl]=0; }
		  if(sscanf(cp+2,"%c %d %d %d %d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %llu",
			    &h->st,&h->ppid,&h->pgrp,&h->sess,&h->tty,&h->utime,&h->stime,&h->starttime)!=8)
			continue;
		}
		n++;
	}
	closedir(d);
	return n;
}
#define KP2_SZ 680
static void kp2_fill(uint32_t g, const struct hostproc *h, uint32_t elemsz)
{
	uint32_t i; long hz=sysconf(_SC_CLK_TCK); unsigned cpu;
	static char zeros[KP2_SZ];
	uint32_t n = elemsz<KP2_SZ ? elemsz : KP2_SZ;
	(void)n;
	for(i=0;i<elemsz;i+=sizeof zeros)
		guest_write(g+i, zeros, elemsz-i<sizeof zeros ? elemsz-i : sizeof zeros);
#define KP2W(off,v) do{ if((off)+4<=elemsz) w32(g+(off),(v)); }while(0)
	KP2W(104, h->tty? 0x01:0);			/* p_eflag: EPROC_CTTY */
	KP2W(112, (h->tty? 0x00000002:0) | 0x80);	/* p_flag: P_CONTROLT|P_SINTR
							 * (sleeps show S, not D) */
	KP2W(116, h->pid); KP2W(120, h->ppid);
	KP2W(124, h->sess); KP2W(128, h->pgrp);
	KP2W(132, h->tty? h->pgrp:0);			/* p_tpgid (approx) */
	KP2W(136, Guid); KP2W(140, Guid); KP2W(144, Ggid); KP2W(148, Ggid);
	KP2W(152, Ggid); if(216+2<=elemsz) w16(g+216, 1);	/* one group */
	KP2W(220, h->tty? (uint32_t)h->tty : 0xffffffffu);	/* p_tdev; NODEV if none */
	cpu = hz>0 ? (unsigned)((h->utime+h->stime)/hz) : 0;
	KP2W(228, cpu); KP2W(232, 0);			/* p_rtime = cpu seconds */
	if(360<elemsz){ unsigned char st;
		switch(h->st){				/* LSRUN..: R->onproc S/D/I->sleep T->stop Z->zomb */
		case 'R': st=7; break; case 'T': case 't': st=4; break;
		case 'Z': st=5; break; default: st=3; break; }
		wb(g+360,st); }
	if(363<elemsz) wb(g+363,20);			/* p_nice = NZERO (else ps flags '<') */
	if(368<elemsz){ uint32_t cl=(uint32_t)strlen(h->comm); if(cl>23)cl=23;
		guest_write(g+368,h->comm,cl); }
	KP2W(432, 64); KP2W(436, 16); KP2W(440, 32); KP2W(444, 8);	/* vm pages (fiction) */
	if(456+4<=elemsz){ long bt=(long)time(0);	/* start = now - uptime + starttime */
		FILE *uf=fopen("/proc/uptime","r"); double up=0;
		if(uf){ if(fscanf(uf,"%lf",&up)!=1) up=0; fclose(uf); }
		bt-=(long)up;
		KP2W(448, 1);				/* p_uvalid */
		KP2W(456, (uint32_t)(bt + (hz>0 ? (long)(h->starttime/hz) : 0)));
		KP2W(464, hz>0?(uint32_t)(h->utime/hz):0);
		KP2W(472, hz>0?(uint32_t)(h->stime/hz):0);
	}
	if(648<elemsz) guest_write(g+648,"netbsd",7);	/* p_ename */
	KP2W(608, h->tty?2:0);				/* p_realflag ~ P_CONTROLT */
	KP2W(616, 1); KP2W(624, 1);			/* p_nlwps / p_nrlwps */
	KP2W(632, h->st=='Z' ? 5 : 2);			/* p_realstat: SZOMB / SACTIVE */
	KP2W(640, Guid); KP2W(644, Ggid);		/* p_svuid / p_svgid */
#undef KP2W
}

/* File-status flags (fcntl F_GETFL/F_SETFL) differ between the guest's BSD
 * numbering (4.2BSD FNDELAY=04 FAPPEND=010 FASYNC=0100 -- NetBSD keeps the
 * same values as O_NONBLOCK/O_APPEND/O_ASYNC) and Linux's (0x800/0x400/
 * 0x2000).  Passing them raw silently dropped O_NONBLOCK: guest 0x4 means
 * nothing to Linux, so a pipe the guest set non-blocking stayed blocking --
 * which left gdb's serial_event pipes blocking and hung its event loop's
 * drain read (serial_event_clear) forever on the first empty poll. */
static int fl_g2h(int gf){ int hf=0;
	if(gf&0x04) hf|=O_NONBLOCK;
	if(gf&0x08) hf|=O_APPEND;
	if(gf&0x40) hf|=O_ASYNC;
	return hf; }
static int fl_h2g(int hf){ int gf=hf&3;			/* access mode matches */
	if(hf&O_NONBLOCK) gf|=0x04;
	if(hf&O_APPEND)   gf|=0x08;
	if(hf&O_ASYNC)    gf|=0x40;
	return gf; }

static void do_syscall(uint32_t code, uint32_t argbase)
{
	/* argbase points at ap+NBPW (first arg word), per kernel trap.c */
	int e=0; long rv=0, rv2=0;
	if(code==0){ code=r32(argbase); argbase+=4; }	/* indirect */
	if(TraceSys) fprintf(stderr,"[L%d sys %u]", Cur?Cur->lid:0, code);
	switch(code){
	case 1:	/* exit */
		exit(sysarg(argbase,0)&0xff);
	case 4: {	/* write(fd,buf,n) */
		uint32_t fd=sysarg(argbase,0), buf=sysarg(argbase,1), n=sysarg(argbase,2);
		char *tmp;
		if(n>GIOMAX) n=GIOMAX;			/* clamp: a short write is legal */
		tmp=malloc(n?n:1); if(!tmp){ e=ENOMEM; break; } guest_read(buf,tmp,n);
		gil_block_enter();			/* a write to a full pipe/socket blocks;
					 * drop the GIL so siblings run meanwhile */
		rv=write(fd,tmp,n); if(rv<0)e=errno;
		gil_block_leave();
		free(tmp); break; }
	case 3: {	/* read(fd,buf,n) */
		uint32_t fd=sysarg(argbase,0), buf=sysarg(argbase,1), n=sysarg(argbase,2);
		char *tmp; struct dirsnap *ds=dir_find(fd);
		if(ds){	/* directory: serve struct-direct blocks from the snapshot */
			long avail=ds->len-ds->off; if((long)n>avail) n=avail; if((long)n<0) n=0;
			guest_write(buf, ds->buf+ds->off, n); ds->off+=n; rv=n; break; }
		if(n>16*1024*1024) n=16*1024*1024;
		tmp=malloc(n?n:1); if(!tmp){ e=ENOMEM; break; }
		if(LwpDbg && n<=4){	/* guest backtrace via the VAX frame chain (fp -> saved
					 * pc@+16, saved fp@+12): small reads are the interesting
					 * ones (event pipes, single-byte drains).  Symbolize the
					 * PCs against `nm` of the guest binary -- this is what
					 * located gdb's serial_event_clear hang. */
			uint32_t f=R[FP]; int d;
			LDBG("read enter fd=%u n=%u bt:", fd, n);
			for(d=0; d<18 && f>0x100 && f<0x80000000u; d++){
				fprintf(stderr," %08x", r32(f+16));
				f=r32(f+12);
			}
			fprintf(stderr,"\n");
		}
		gil_block_enter();			/* a read on a pipe/socket/tty blocks;
					 * drop the GIL so a sibling can fill it */
		rv=read(fd,tmp,n); if(rv<0)e=errno;
		gil_block_leave();
		if(LwpDbg && n<=4) LDBG("read exit  fd=%u -> %ld\n", fd, rv);
		if(Dbg) fprintf(stderr,"[read fd=%u n=%u -> %ld]\n",fd,n,rv);
		if(rv>=0) guest_write(buf,tmp,rv); free(tmp); break; }
	case 5: {	/* open(path,flags[,mode]) -- v7/4.1 use flags 0/1/2 with a
			 * separate creat(2); 4.2+ fold O_CREAT/O_TRUNC/... into
			 * open via the high bits below, which we translate. */
		char *p=hostpath(sysarg(argbase,0)); int fl=sysarg(argbase,1);
		int hf = (fl&3)==0?O_RDONLY:(fl&3)==1?O_WRONLY:O_RDWR;
		if(fl&0004) hf|=O_NONBLOCK;	/* FNDELAY */
		if(fl&0010) hf|=O_APPEND;	/* FAPPEND */
		if(fl&01000) hf|=O_CREAT;	/* FCREAT  */
		if(fl&02000) hf|=O_TRUNC;	/* FTRUNC  */
		if(fl&04000) hf|=O_EXCL;	/* FEXCL   */
		rv=open(p,hf,sysarg(argbase,2)&0777); if(rv<0)e=errno;
		else { struct stat st;			/* snapshot directories for read() */
			if(fstat(rv,&st)==0 && S_ISDIR(st.st_mode)) dir_open((int)rv,p); }
		if(TraceSys||Dbg) fprintf(stderr,"{open %s = %ld}\n", p, rv);
		break; }
	case 6:	/* close */
		dir_close((int)sysarg(argbase,0));
		{ struct kq *q=kq_find((int)sysarg(argbase,0)); if(q) q->fd=0; }
		rv=close(sysarg(argbase,0)); if(rv<0)e=errno; break;
	case 8: {	/* creat(path,mode) */
		char *p=hostpath(sysarg(argbase,0));
		rv=open(p,O_WRONLY|O_CREAT|O_TRUNC,sysarg(argbase,1)&0777); if(rv<0)e=errno; break; }
	case 19: {	/* lseek(fd,off,whence) */
		struct dirsnap *ds=dir_find((int)sysarg(argbase,0));
		if(ds){	/* directory snapshot: seekdir/telldir/rewinddir use byte offsets */
			int32_t o=(int32_t)sysarg(argbase,1); int wh=sysarg(argbase,2);
			long no = wh==0?o : wh==1?ds->off+o : ds->len+o;
			if(no<0)no=0; if(no>ds->len)no=ds->len; ds->off=no; rv=no; break; }
		rv=lseek(sysarg(argbase,0),(int32_t)sysarg(argbase,1),sysarg(argbase,2));
		if(rv<0)e=errno; break; }
	case 20:	/* getpid */
		rv=getenv("APSIM_DET")?4242:getpid(); break;
	case 64:	/* getpagesize -> NBPG*CLSIZE = 1024 on VAX */
		rv=1024; break;
	case 89:	/* getdtablesize */ rv=20; break;
	case 93: case 417: {	/* select(nfds, rfds, wfds, efds, timeout) -- guest fd ==
			 * host fd.  rogue's nap() uses select(0,0,0,0,&tv) purely to
			 * sleep, so the common path is timeout-only; the fd masks
			 * are handled generally too (32-bit guest fd_set words).
			 * 417 is NetBSD __select50 (timeval = {sec64, usec}); vi's
			 * input engine lives on it for escape-sequence timeouts. */
		uint32_t nfds=sysarg(argbase,0);
		uint32_t rp=sysarg(argbase,1), wp=sysarg(argbase,2), ep=sysarg(argbase,3);
		uint32_t tp=sysarg(argbase,4);
		fd_set rset, wset, eset, *rpp=0, *wpp=0, *epp=0;
		struct timeval tv, *tvp=0;
		uint32_t nw; int i, b, fd;
		if(code==417 && !Knetbsd){ e=EINVAL; break; }
		if(nfds>256) nfds=256;
		FD_ZERO(&rset); FD_ZERO(&wset); FD_ZERO(&eset);
		if(rp){ for(i=0;i<(int)nfds;i++) if(r32(rp+(i/32)*4)&(1u<<(i%32))) FD_SET(i,&rset); rpp=&rset; }
		if(wp){ for(i=0;i<(int)nfds;i++) if(r32(wp+(i/32)*4)&(1u<<(i%32))) FD_SET(i,&wset); wpp=&wset; }
		if(ep){ for(i=0;i<(int)nfds;i++) if(r32(ep+(i/32)*4)&(1u<<(i%32))) FD_SET(i,&eset); epp=&eset; }
		if(tp){ tv.tv_sec=(int32_t)r32(tp+0);
			tv.tv_usec=(int32_t)r32(tp + (code==417?8:4)); tvp=&tv; }
		gil_block_enter();		/* drop the GIL so siblings run while we block;
					 * EINTR is handled by the generic ERESTART filter below */
		rv=select((int)nfds, rpp, wpp, epp, tvp); if(rv<0)e=errno;
		gil_block_leave();
		if(rv<0) break;
		nw=(nfds+31)/32;	/* write the ready masks back (cleared on timeout) */
		if(rp) for(i=0;i<(int)nw;i++){ uint32_t w=0; for(b=0;b<32;b++){ fd=i*32+b; if(fd<(int)nfds&&FD_ISSET(fd,&rset)) w|=(1u<<b);} w32(rp+i*4,w); }
		if(wp) for(i=0;i<(int)nw;i++){ uint32_t w=0; for(b=0;b<32;b++){ fd=i*32+b; if(fd<(int)nfds&&FD_ISSET(fd,&wset)) w|=(1u<<b);} w32(wp+i*4,w); }
		if(ep) for(i=0;i<(int)nw;i++){ uint32_t w=0; for(b=0;b<32;b++){ fd=i*32+b; if(fd<(int)nfds&&FD_ISSET(fd,&eset)) w|=(1u<<b);} w32(ep+i*4,w); }
		break; }
	case 116: {	/* gettimeofday(tvp, tzp) */
		uint32_t tvp=sysarg(argbase,0), tzp=sysarg(argbase,1);
		struct timeval htv; unsigned char b[8]; uint32_t sec, usec;
		{ char *ep=getenv("APSIM_EPOCH");
		  if(ep){ sec=(uint32_t)strtoul(ep,0,0); usec=0; }	/* base 0: accept hex/octal/decimal */
		  else { gettimeofday(&htv,0); sec=(uint32_t)htv.tv_sec; usec=(uint32_t)htv.tv_usec; } }
		if(tvp){ memcpy(b,&sec,4); memcpy(b+4,&usec,4); guest_write(tvp,(char*)b,8); }
		if(tzp){ memset(b,0,8); guest_write(tzp,(char*)b,8); }
		rv=0; break; }
	case 24:	/* getuid -> r0=real, r1=effective (settable via APSIM_UID) */
		rv=Guid; rv2=Guid; break;
	case 47:	/* getgid */
		rv=Ggid; rv2=Ggid; break;
	case 13: {	/* time [V7..4.3] / fchdir [NetBSD] -- a genuine number collision:
			 * fts(3) descends via fchdir and treats nonzero as failure, so
			 * answering with time() here silently broke every fts consumer. */
		char *ep;
		if(Knetbsd){ if(fchdir(sysarg(argbase,0))<0) e=errno; break; }
		ep=getenv("APSIM_EPOCH");
		rv= ep ? strtoul(ep,0,0) : (getenv("APSIM_DET")?1000000000:time(0)); break; }	/* base 0: accept hex/octal/decimal */
	case 17: {	/* sbrk/break(addr) -- set program break */
		uint32_t na=sysarg(argbase,0);
		Brk=na; rv=0; break; }
	case 31:	/* stty(fd, argp) == ioctl TIOCSETP */
		e=do_tty(sysarg(argbase,0), B_TIOCSETP, sysarg(argbase,1)); break;
	case 32:	/* gtty(fd, argp) == ioctl TIOCGETP */
		e=do_tty(sysarg(argbase,0), B_TIOCGETP, sysarg(argbase,1)); break;
	case 54:	/* ioctl(fd, request, argp) */
		e=do_tty(sysarg(argbase,0), sysarg(argbase,1), sysarg(argbase,2)); break;
	case 18: {	/* stat(path, buf) */
		struct stat st; char *p=hostpath(sysarg(argbase,0));
		if(stat(p,&st)<0) e=errno; else put_guest_stat(sysarg(argbase,1),&st); break; }
	case 28: {	/* fstat(fd, buf) */
		struct stat st;
		if(fstat(sysarg(argbase,0),&st)<0) e=errno; else put_guest_stat(sysarg(argbase,1),&st); break; }
	case 10:	/* unlink(path) */
		if(unlink(hostpath_nf(sysarg(argbase,0)))<0) e=errno; break;
	case 12:	/* chdir(path) */
		if(chdir(hostpath(sysarg(argbase,0)))<0) e=errno; break;
	case 33:	/* access(path, mode) */
		if(access(hostpath(sysarg(argbase,0)), sysarg(argbase,1))<0) e=errno; break;
	case 15:	/* chmod(path, mode) */
		if(chmod(hostpath(sysarg(argbase,0)), sysarg(argbase,1)&07777)<0) e=errno; break;
	case 9:	/* link(name1, name2) */
		if(link(hostpath(sysarg(argbase,0)), hostpath_nf(sysarg(argbase,1)))<0) e=errno; break;
	case 128:	/* rename(from, to) */
		if(rename(hostpath_nf(sysarg(argbase,0)), hostpath_nf(sysarg(argbase,1)))<0) e=errno; break;
	case 41: {	/* dup(oldfd) or dup2 when the 0100 bit is set on oldfd */
		uint32_t of=sysarg(argbase,0);
		if(of & 0100) rv=dup2(of & ~0100, sysarg(argbase,1));	/* dup2(old,new) */
		else rv=dup(of);
		if(rv<0)e=errno; break; }
	case 90:	/* dup2(oldd, newd) -- 4.2/4.3 real dup2 (sh pipe fd wiring) */
		rv=dup2(sysarg(argbase,0), sysarg(argbase,1)); if(rv<0)e=errno; break;
	case 92: {	/* fcntl(fd, cmd, arg) -- cmds 0..4 (F_DUPFD/GETFD/SETFD/
			 * GETFL/SETFL) share numbers with the host; FD_CLOEXEC==1
			 * both.  Used by sh/cc for close-on-exec + fd duplication. */
		int fd=sysarg(argbase,0), cmd=sysarg(argbase,1), arg=sysarg(argbase,2);
		if(Knetbsd){	/* NetBSD's higher fcntl cmds diverge from the host's --
				 * notably F_DUPFD_CLOEXEC=12 (Linux F_SETLEASE!), which
				 * ksh uses to stash /dev/tty at a high fd; passing it raw
				 * gave a non-tty fd and broke tcsetpgrp/job control. */
			switch(cmd){
			case 0: rv=fcntl(fd,F_DUPFD,arg); break;	/* F_DUPFD */
			case 1: rv=fcntl(fd,F_GETFD); break;
			case 2: rv=fcntl(fd,F_SETFD,arg); break;
			case 3: rv=fcntl(fd,F_GETFL); if(rv>=0) rv=fl_h2g(rv); break;
			case 4: rv=fcntl(fd,F_SETFL,fl_g2h(arg)); break;
			case 5: rv=fcntl(fd,F_GETOWN); break;
			case 6: rv=fcntl(fd,F_SETOWN,arg); break;
			case 10: {	/* F_CLOSEM: close every fd >= fd */
				int i,mx=(int)sysconf(_SC_OPEN_MAX); if(mx<0||mx>4096)mx=4096;
				for(i=fd;i<mx;i++) if(!pt_is_internal(i)) close(i);	/* keep our channels */
				rv=0; break; }
			case 11: {	/* F_MAXFD: highest open fd */
				int i; rv=-1; for(i=0;i<256;i++) if(fcntl(i,F_GETFD)>=0) rv=i; break; }
			case 12: rv=fcntl(fd,F_DUPFD_CLOEXEC,arg); break;	/* F_DUPFD_CLOEXEC */
			default: rv=fcntl(fd,cmd,arg); break;
			}
			if(rv<0)e=errno; break;
		}
		if(cmd==3){ rv=fcntl(fd,F_GETFL); if(rv>=0) rv=fl_h2g(rv); }	/* 4.2 F_GETFL */
		else if(cmd==4) rv=fcntl(fd,F_SETFL,fl_g2h(arg));		/* 4.2 F_SETFL (FNDELAY=04) */
		else rv=fcntl(fd, cmd, arg);
		if(rv<0)e=errno; break; }
	case 60:	/* umask(mask) */
		rv=umask(sysarg(argbase,0)&0777); break;
	case 36:	/* sync */
		break;
	case 23:	/* setuid */ case 46: /* setgid */
		rv=0; break;			/* accepted (no-op in the sandbox) */
	case 126:	/* setreuid */ case 127: /* setregid */
		rv=0; break;			/* accepted (no-op in the sandbox) */
	case 121: {	/* writev(fd, iov, iovcnt) -- 4.2 perror() uses this */
		uint32_t fd=sysarg(argbase,0), iovp=sysarg(argbase,1), n=sysarg(argbase,2), i;
		long tot=0;
		if(n>1024) n=1024;
		for(i=0;i<n;i++){
			uint32_t base=r32(iovp+i*8), len=r32(iovp+i*8+4);
			if(len){ char *tmp; if(len>GIOMAX) len=GIOMAX;
				tmp=malloc(len); if(!tmp){ if(tot==0)e=ENOMEM; break; }
				guest_read(base,tmp,len);
				long w=write(fd,tmp,len); free(tmp);
				if(w<0){ if(tot==0)e=errno; break; }
				tot+=w; if(w<(long)len) break; }
		}
		rv=tot; break; }
	case 34:	/* nice */ rv=0; break;
	case 27:	/* alarm(sec) */ rv=alarm(sysarg(argbase,0)); break;
	case 48: {	/* ssig(sig, handler) -> old handler  (4.1 one-shot signal()) */
		int sig=sysarg(argbase,0); uint32_t h=sysarg(argbase,1);
		if(sig>=1 && sig<32){ rv=Gsig[sig]; Gsig[sig]=h; Gsig_reliable[sig]=0; Gsig_mask[sig]=0;
			Gsig_flags[sig]=0;	/* v7/4.1: interrupted syscalls EINTR */
			sync_sigign(sig); }
		else e=EINVAL;
		break; }
	case 37: {	/* kill(pid,sig) */
		int pid=(int)sysarg(argbase,0), gsig=(int)sysarg(argbase,1);
		int self = getenv("APSIM_DET") ? 4242 : (int)getpid();
		if(pid==self || pid==(int)getpid()){	/* kill self == raise: deliver in-loop */
			if(gsig>=1 && gsig<32){
				GSI[gsig].code=0;		/* SI_USER, from ourselves */
				GSI[gsig].pid=(int32_t)getpid(); GSI[gsig].uid=(int32_t)Guid;
				GSI[gsig].status=0; GSI[gsig].addr=0;
				Pending[gsig]=1; SigRaised=1; rv=0; } else e=EINVAL;
		} else {				/* other process: translate BSD->host signal */
			int hs = (gsig>=1 && gsig<32) ? sig_g2h(gsig) : gsig;
			rv=kill(pid, hs?hs:gsig); if(rv<0)e=errno;
		}
		break; }
	case 29:	/* pause */
		gil_block_enter(); pause(); gil_block_leave(); e=EINTR; break;
	case 39:	/* setpgrp (old 4.1, no-op) */ rv=0; break;
	case 81:	/* getpgrp(pid) [BSD] / getpgrp(void) [NetBSD] -> own pgrp.
			 * NetBSD takes NO argument, so a garbage pid word must not
			 * reach getpgid() -- doing so returned ESRCH and made ksh
			 * disable job control ("j_init: getpgrp() failed"). */
		rv=getpgid(Knetbsd?0:(pid_t)sysarg(argbase,0)); if(rv<0)e=errno; break;
	case 207:	/* getpgid(pid) [NetBSD] */
		rv=getpgid((pid_t)sysarg(argbase,0)); if(rv<0)e=errno; break;
	case 286:	/* getsid(pid) [NetBSD] */
		rv=getsid((pid_t)sysarg(argbase,0)); if(rv<0)e=errno; break;
	case 147:	/* setsid(void) [NetBSD] -- new session/pgrp */
		rv=setsid(); if(rv<0)e=errno; break;
	case 82:	/* setpgrp(pid, pgrp) / NetBSD setpgid(pid, pgrp) */
		rv=setpgid((pid_t)sysarg(argbase,0),(pid_t)sysarg(argbase,1)); if(rv<0)e=errno; break;
	case 2: case 66: case 282: {	/* fork / vfork(66) / NetBSD __vfork14(282) --
				 * real host fork; r1 flags parent(0)/child(1) */
		int mt = Nlwp>1;
		pid_t pid=fork();
		if(pid<0){ syscall_ret(0,0,errno); if(TraceSys)fprintf(stderr," -> err\n"); return; }
		if(pid==0){ if(mt) lwp_fork_child_reset();	/* survive a multithreaded fork */
			LDBG("fork child (mt=%d) Nlwp=%d\n", mt, Nlwp);
			R[0]=getppid(); R[1]=1; trace_reopen();	/* child: own trace file */
			if(Gptrace){		/* a forked child is untraced and is nobody's tracer
					 * yet: drop inherited channels/table (real ptrace has
					 * no TRACEFORK here) so it starts clean */
				int fi; for(fi=0;fi<PtFdN;fi++) close(PtFd[fi]);
				PtFdN=0; PtListen=-1; PtToTracer=-1; Traced=0; TraceStep=0;
				pt_init_tracer_state();
			}
		}
		else { R[0]=pid; R[1]=0; }		/* parent: child pid */
		CC_C=0;
		if(TraceSys) fprintf(stderr," -> fork %s\n", pid==0?"child":"parent");
		return; }
	case 7: {	/* old (4.1) wait(&status) -- blocking, any child */
		int st; pid_t pid;
		if(Gptrace){ int rp,rc=pt_wait(-1,&st,0,&rp);
			if(rc==-1){ e=EINTR; break; } if(rc==-2){ e=ECHILD; break; }
			if(rc==1){ R[0]=rp; R[1]=wait_status_42(st); CC_C=0; return; } }
		pid=blk_waitpid(-1,&st,0);
		if(pid<0){ e=errno; break; }
		R[0]=pid; R[1]=wait_status_42(st); CC_C=0;
		if(TraceSys) fprintf(stderr," -> pid %d st %x\n", pid, R[1]);
		return; }
	case 84: {	/* wait(&status) / wait3(&status, options, &rusage).  The 4.2/4.3
			 * kernel distinguishes wait3 by all condition codes set on entry
			 * (libc's `bispsw $0xf`): then options are in r0, &rusage in r1. */
		int st, opts=0; uint32_t rup=0; pid_t pid;
		if(CC_N&&CC_Z&&CC_V&&CC_C){ opts=(int)R[0] & (WNOHANG|WUNTRACED); rup=R[1]; }
		if(Gptrace){ int rp,rc=pt_wait(-1,&st,opts,&rp);
			if(rc==-1){ e=EINTR; break; } if(rc==-2){ e=ECHILD; break; }
			if(rc==1){ if(rup){ char z[72]; memset(z,0,sizeof z); guest_write(rup,z,sizeof z); }
				R[0]=rp; R[1]=(rp==0)?0:wait_status_42(st); CC_C=0; return; } }
		pid=blk_waitpid(-1,&st,opts);
		if(pid<0){ e=errno; break; }
		if(rup){ char z[72]; memset(z,0,sizeof z); guest_write(rup,z,sizeof z); }	/* rusage: zeroed */
		R[0]=pid; R[1]=(pid==0)?0:wait_status_42(st); CC_C=0;	/* WNOHANG: pid 0 = none ready */
		if(TraceSys) fprintf(stderr," -> pid %d st %x\n", pid, R[1]);
		return; }
	case 42: {	/* pipe -> r0=readfd, r1=writefd */
		int fds[2];
		if(pipe(fds)<0){ e=errno; break; }
		R[0]=fds[0]; R[1]=fds[1]; CC_C=0;
		if(TraceSys) fprintf(stderr," -> pipe %d,%d\n", fds[0], fds[1]);
		return; }
	case 11:	/* exec(path, argv) -- envp inherited (kept as current) */
		e=do_execve(sysarg(argbase,0), sysarg(argbase,1), 0);
		if(e==0) return;		/* new image running */
		break;
	case 59:	/* execve(path, argv, envp) */
		e=do_execve(sysarg(argbase,0), sysarg(argbase,1), sysarg(argbase,2));
		if(e==0) return;
		break;
	case 43: {	/* times(buf) [V7..4.3]  /  getegid [NetBSD] */
		uint32_t buf; clock_t c;
		if(Knetbsd){ rv=Ggid; break; }
		buf=sysarg(argbase,0); c=clock();
		w32(buf+0,(uint32_t)c); w32(buf+4,0); w32(buf+8,0); w32(buf+12,0);
		rv=(long)time(0)*60; break; }
	/* ---- 4.2BSD reliable-signal API (sigvec/sigblock/sigsetmask/sigreturn) */
	case 108: {	/* sigvec(sig, vec, ovec): struct sigvec{sv_handler,sv_mask,sv_onstack} */
		int sig=sysarg(argbase,0); uint32_t vec=sysarg(argbase,1), ovec=sysarg(argbase,2);
		if(sig<1 || sig>=32){ e=EINVAL; break; }
		if(ovec){ w32(ovec+0, Gsig[sig]); w32(ovec+4, Gsig_mask[sig]); w32(ovec+8, Gsig_onstack[sig]?1:0); }
		if(vec){ uint32_t svf=r32(vec+8);
			Gsig[sig]=r32(vec+0); Gsig_mask[sig]=r32(vec+4); Gsig_reliable[sig]=1;
			Gsig_onstack[sig] = (svf & 0x0001);		/* SV_ONSTACK */
			Gsig_flags[sig] = (svf & 0x0002) ? 0 : 2;	/* SV_INTERRUPT off
									 * = 4.2 default: restart */
			sync_sigign(sig); }
		rv=0; break; }
	case 109: {	/* sigblock(mask) -> old mask */
		uint32_t old=Gsigmask; Gsigmask |= sysarg(argbase,0); rv=old; sync_tty_sigs(); break; }
	case 110: {	/* sigsetmask(mask) -> old mask */
		uint32_t old=Gsigmask; Gsigmask = sysarg(argbase,0); rv=old;
		SigRaised=1;			/* unblocking may make a pending signal deliverable */
		sync_tty_sigs(); break; }
	case 103: case 139: {	/* sigreturn(scp): 103 in 4.3, 139 in 4.2 (libc trampoline) */
		uint32_t scp=sysarg(argbase,0);
		if(SigDepth<=0){ e=EINVAL; break; }
		do_sigreturn(scp);		/* context fully replaced -- no syscall_ret */
		if(TraceSys) fprintf(stderr," -> sigreturn\n");
		return; }
	case 111:	/* sigpause(mask): unblock per mask and wait for a signal.  The
			 * pre-suspend mask is restored by the woken handler's return
			 * (susp_restore), not here -- see sig_suspend(). */
		sig_suspend(sysarg(argbase,0)); SigRaised=1; e=EINTR; break;
	case 112: {	/* sigstack(ss, oss): struct sigstack{ char *ss_sp; int ss_onstack } */
		uint32_t ss=sysarg(argbase,0), oss=sysarg(argbase,1);
		if(oss){ w32(oss+0, AltSp); w32(oss+4, Gonstack?1:0); }
		if(ss){ AltSp = r32(ss+0); }		/* new signal stack pointer */
		rv=0; break; }
	/* ---- 4.2BSD stat family (new 64-byte struct stat) ---- */
	case 38: {	/* stat(path, buf) */
		struct stat st; char *p=hostpath(sysarg(argbase,0));
		if(stat(p,&st)<0) e=errno; else put_guest_stat42(sysarg(argbase,1),&st); break; }
	case 40: {	/* lstat(path, buf) */
		struct stat st; char *p=hostpath_nf(sysarg(argbase,0));
		if(lstat(p,&st)<0) e=errno; else put_guest_stat42(sysarg(argbase,1),&st); break; }
	case 62: {	/* fstat(fd,buf) [BSD]  /  fcntl(fd,cmd,arg) [System III] */
		struct stat st;
		if(Ksys3){ rv=fcntl(sysarg(argbase,0),sysarg(argbase,1),sysarg(argbase,2)); if(rv<0)e=errno; break; }
		if(fstat(sysarg(argbase,0),&st)<0) e=errno; else put_guest_stat42(sysarg(argbase,1),&st); break; }
	case 63: {	/* ulimit(cmd, newlimit) -- System III user limits (BSD leaves 63 unused) */
		int cmd=(int)sysarg(argbase,0);
		if(cmd==1||cmd==2) rv=0x7fffffff;	/* max file size, 512-blocks */
		else if(cmd==3) rv=0x40000000;		/* max break value */
		else if(cmd==4) rv=64;			/* max open files */
		else e=EINVAL;
		break; }
	/* ---- System V IPC (APSIM_KERNEL=svr2): all reserved/nosys in BSD ---- */
	case 45:	/* lock/plock(flag) -- lock process in memory (needs privilege) */
		if(!Ksvr2){ e=EINVAL; break; }
		e=EPERM; break;			/* faithful: unprivileged guest can't lock */
	case 52: {	/* shmsys(id, ...) : calls[] = {shmat, shmctl, shmdt, shmget} */
		int id;
		if(!Ksvr2){ e=EINVAL; break; }
		id=(int)sysarg(argbase,0);
		if(id==3){		/* shmget(key, size, shmflg) */
			rv=shmget((key_t)sysarg(argbase,1),(size_t)sysarg(argbase,2),(int)sysarg(argbase,3));
			if(rv<0)e=errno; break; }
		if(id==0){		/* shmat(shmid, addr, shmflg) -> attach address */
			int sid=(int)sysarg(argbase,1); uint32_t addr=sysarg(argbase,2);
			int fl=(int)sysarg(argbase,3); struct shmid_ds hs; void *hp;
			uint32_t npg, k, gva; int slot;
			if(shmctl(sid,IPC_STAT,&hs)<0){ e=errno; break; }
			npg=((uint32_t)hs.shm_segsz+PGMASK)>>PGBITS; if(!npg) npg=1;
			for(slot=0;slot<SHMATT_MAX && Shmatt[slot].host;slot++);
			if(slot==SHMATT_MAX){ e=EMFILE; break; }
			if(addr){
				if(fl&020000) addr &= ~PGMASK;		/* SHM_RND */
				else if(addr&PGMASK){ e=EINVAL; break; }
				gva=addr;
			} else { gva=Shm_next; Shm_next+=(npg<<PGBITS)+PGSZ; }
			for(k=0;k<npg;k++)		/* refuse overlap with a live attachment */
				if(shm_att_of(gva+(k<<PGBITS))>=0) break;
			if(k<npg){ e=EINVAL; break; }
			/* Always attach the HOST side read-write: apsim has no per-page
			 * protection, and a host-RO page would turn a guest store into a
			 * host SIGSEGV.  SHM_RDONLY thus reads correctly but does not
			 * trap guest writes -- same class of fiction as mprotect. */
			hp=shmat(sid,0,0);
			if(hp==(void*)-1){ e=errno; break; }
			for(k=0;k<npg;k++) set_page(gva+(k<<PGBITS), (unsigned char*)hp+(k<<PGBITS));
			Shmatt[slot].gva=gva; Shmatt[slot].npg=npg;
			Shmatt[slot].host=(unsigned char*)hp; Shmatt[slot].id=sid;
			rv=gva; break; }
		if(id==2){		/* shmdt(addr) */
			uint32_t addr=sysarg(argbase,1); int a=shm_att_of(addr); uint32_t k;
			if(a<0 || Shmatt[a].gva!=addr){ e=EINVAL; break; }
			for(k=0;k<Shmatt[a].npg;k++) set_page(Shmatt[a].gva+(k<<PGBITS), 0);
			shmdt(Shmatt[a].host); Shmatt[a].host=0;
			rv=0; break; }
		if(id==1){		/* shmctl(shmid, cmd, buf) */
			int sid=(int)sysarg(argbase,1), cmd=(int)sysarg(argbase,2);
			uint32_t bp=sysarg(argbase,3); struct shmid_ds hs;
			if(cmd==2){				/* IPC_STAT */
				if(shmctl(sid,IPC_STAT,&hs)<0){ e=errno; break; }
				if(bp) shmid_h2g(bp,&hs); rv=0; break; }
			if(cmd==1){				/* IPC_SET */
				if(shmctl(sid,IPC_STAT,&hs)<0){ e=errno; break; }	/* seed */
				if(bp) ipcperm_g2h(bp+0,&hs.shm_perm);
				if(shmctl(sid,IPC_SET,&hs)<0){ e=errno; break; } rv=0; break; }
			if(cmd==0){				/* IPC_RMID */
				if(shmctl(sid,IPC_RMID,0)<0){ e=errno; break; } rv=0; break; }
			if(cmd==3||cmd==4){ rv=0; break; }	/* SHM_LOCK/UNLOCK */
			e=EINVAL; break; }
		e=EINVAL; break; }
	case 49: {	/* msgsys(id, ...) : calls[] = {msgget, msgctl, msgrcv, msgsnd} */
		int id;
		if(!Ksvr2){ e=EINVAL; break; }
		id=(int)sysarg(argbase,0);
		if(id==0){		/* msgget(key, msgflg) */
			rv=msgget((key_t)sysarg(argbase,1),(int)sysarg(argbase,2));
			if(rv<0)e=errno; break; }
		if(id==3){		/* msgsnd(msqid, msgp, msgsz, msgflg) */
			int qid=(int)sysarg(argbase,1); uint32_t mp=sysarg(argbase,2);
			long sz=(int32_t)sysarg(argbase,3); int fl=(int)sysarg(argbase,4);
			char *hb;
			if(sz<0){ e=EINVAL; break; }
			hb=malloc(sizeof(long)+sz);
			*(long*)hb=(int32_t)r32(mp);		/* mtype (guest 4-byte long) */
			if(sz) guest_read(mp+4, hb+sizeof(long), sz);
			gil_block_enter(); if(msgsnd(qid,hb,sz,fl)<0)e=errno; else rv=0; gil_block_leave();
			free(hb); break; }
		if(id==2){		/* msgrcv(msqid, msgp, msgsz, msgtyp, msgflg) */
			int qid=(int)sysarg(argbase,1); uint32_t mp=sysarg(argbase,2);
			long sz=(int32_t)sysarg(argbase,3), typ=(int32_t)sysarg(argbase,4);
			int fl=(int)sysarg(argbase,5); char *hb; long n;
			if(sz<0){ e=EINVAL; break; }
			hb=malloc(sizeof(long)+sz);
			gil_block_enter(); n=msgrcv(qid,hb,sz,typ,fl); if(n<0)e=errno; gil_block_leave();
			if(n<0){ free(hb); break; }
			w32(mp,(uint32_t)*(long*)hb);		/* mtype back into guest */
			if(n) guest_write(mp+4, hb+sizeof(long), n);
			rv=n; free(hb); break; }
		if(id==1){		/* msgctl(msqid, cmd, buf) */
			int qid=(int)sysarg(argbase,1), cmd=(int)sysarg(argbase,2);
			uint32_t bp=sysarg(argbase,3); struct msqid_ds m;
			if(cmd==2){				/* IPC_STAT */
				if(msgctl(qid,IPC_STAT,&m)<0){ e=errno; break; }
				if(bp) msqid_h2g(bp,&m); rv=0; break; }
			if(cmd==1){				/* IPC_SET */
				if(msgctl(qid,IPC_STAT,&m)<0){ e=errno; break; }	/* seed */
				if(bp) msqid_g2h(bp,&m);
				if(msgctl(qid,IPC_SET,&m)<0){ e=errno; break; } rv=0; break; }
			if(cmd==0){				/* IPC_RMID */
				if(msgctl(qid,IPC_RMID,0)<0)e=errno; else rv=0; break; }
			e=EINVAL; break; }
		e=EINVAL; break; }
	case 53: {	/* semsys(id, ...) : calls[] = {semctl, semget, semop} */
		int id;
		if(!Ksvr2){ e=EINVAL; break; }
		id=(int)sysarg(argbase,0);
		if(id==1){		/* semget(key, nsems, semflg) */
			rv=semget((key_t)sysarg(argbase,1),(int)sysarg(argbase,2),(int)sysarg(argbase,3));
			if(rv<0)e=errno; break; }
		if(id==2){		/* semop(semid, sops, nsops) */
			int sid=(int)sysarg(argbase,1); uint32_t sp=sysarg(argbase,2);
			unsigned n=sysarg(argbase,3), i; struct sembuf *hb;
			if(n==0){ rv=0; break; }
			hb=malloc(n*sizeof *hb);		/* guest sembuf = 6 bytes each */
			for(i=0;i<n;i++){ hb[i].sem_num=r16(sp+i*6+0);
				hb[i].sem_op =(int16_t)r16(sp+i*6+2);
				hb[i].sem_flg=(int16_t)r16(sp+i*6+4); }
			if(semop(sid,hb,n)<0)e=errno; else rv=0;
			free(hb); break; }
		if(id==0){		/* semctl(semid, semnum, cmd, arg) */
			int sid=(int)sysarg(argbase,1), num=(int)sysarg(argbase,2);
			int cmd=(int)sysarg(argbase,3); uint32_t arg=sysarg(argbase,4);
			int hc=semcmd_g2h(cmd); union semun_h su; struct semid_ds sd;
			su.val=0;
			if(hc<0){ e=EINVAL; break; }
			if(cmd==2){				/* IPC_STAT */
				su.buf=&sd; if(semctl(sid,0,IPC_STAT,su)<0){ e=errno; break; }
				if(arg) semid_h2g(arg,&sd); rv=0; break; }
			if(cmd==1){				/* IPC_SET */
				su.buf=&sd; if(semctl(sid,0,IPC_STAT,su)<0){ e=errno; break; }
				if(arg){ ipcperm_g2h(arg+0,&sd.sem_perm); }
				if(semctl(sid,0,IPC_SET,su)<0){ e=errno; break; } rv=0; break; }
			if(cmd==0){				/* IPC_RMID */
				if(semctl(sid,0,IPC_RMID,su)<0)e=errno; else rv=0; break; }
			if(cmd==8){				/* SETVAL: arg = int value */
				su.val=(int)arg; if(semctl(sid,num,SETVAL,su)<0)e=errno; else rv=0; break; }
			if(cmd==6||cmd==9){			/* GETALL / SETALL: arg -> ushort[nsems] */
				unsigned short *arr; int ns,k;
				su.buf=&sd; if(semctl(sid,0,IPC_STAT,su)<0){ e=errno; break; }
				ns=(int)sd.sem_nsems; arr=malloc((ns?ns:1)*sizeof(short));
				if(cmd==9){ for(k=0;k<ns;k++) arr[k]=r16(arg+k*2); }
				su.array=arr;
				if(semctl(sid,0,hc,su)<0){ e=errno; free(arr); break; }
				if(cmd==6){ for(k=0;k<ns;k++) w16(arg+k*2,arr[k]); }
				free(arr); rv=0; break; }
			{ int r=semctl(sid,num,hc,su);		/* GETVAL/GETPID/GETNCNT/GETZCNT */
			  if(r<0)e=errno; else rv=r; } break; }
		e=EINVAL; break; }
	/* ---- BSD sockets (opt-in via APSIM_NET; AF_UNIX + AF_INET) ---- */
	case 97:	/* socket(domain, type, protocol) */
		if(!Gnet){ e=EAFNOSUPPORT; break; }
		rv=socket(sysarg(argbase,0),sysarg(argbase,1),sysarg(argbase,2)); if(rv<0)e=errno; break;
	case 135: {	/* socketpair(domain, type, protocol, sv[2]) */
		int sv[2]; if(!Gnet){ e=EAFNOSUPPORT; break; }
		if(socketpair(sysarg(argbase,0),sysarg(argbase,1),sysarg(argbase,2),sv)<0){ e=errno; break; }
		{ uint32_t p=sysarg(argbase,3); w32(p,sv[0]); w32(p+4,sv[1]); } rv=0; break; }
	case 104: {	/* bind(fd, addr, addrlen) */
		struct sockaddr_storage ss; int hl=sockaddr_g2h(sysarg(argbase,1),&ss);
		if(hl<0){ e=EAFNOSUPPORT; break; }
		if(bind(sysarg(argbase,0),(struct sockaddr*)&ss,hl)<0) e=errno; break; }
	case 98: {	/* connect(fd, addr, addrlen) */
		struct sockaddr_storage ss; int hl=sockaddr_g2h(sysarg(argbase,1),&ss);
		if(hl<0){ e=EAFNOSUPPORT; break; }
		gil_block_enter();
		if(connect(sysarg(argbase,0),(struct sockaddr*)&ss,hl)<0) e=errno;
		gil_block_leave(); break; }
	case 106:	/* listen(fd, backlog) */
		if(listen(sysarg(argbase,0),sysarg(argbase,1))<0) e=errno; break;
	case 99: {	/* accept(fd, addr, addrlen) */
		struct sockaddr_storage ss; socklen_t sl=sizeof ss;
		gil_block_enter(); rv=accept(sysarg(argbase,0),(struct sockaddr*)&ss,&sl); if(rv<0)e=errno; gil_block_leave();
		if(rv<0){ break; }
		sockaddr_h2g((struct sockaddr*)&ss, sysarg(argbase,1), sysarg(argbase,2)); break; }
	case 101: {	/* send(fd, buf, len, flags) */
		uint32_t fd=sysarg(argbase,0),b=sysarg(argbase,1),n=sysarg(argbase,2),fl=sysarg(argbase,3);
		char *t; if(n>GIOMAX) n=GIOMAX; t=malloc(n?n:1); if(!t){ e=ENOMEM; break; }
		guest_read(b,t,n); rv=send(fd,t,n,fl); if(rv<0)e=errno; free(t); break; }
	case 102: {	/* recv(fd, buf, len, flags) */
		uint32_t fd=sysarg(argbase,0),b=sysarg(argbase,1),n=sysarg(argbase,2),fl=sysarg(argbase,3);
		char *t; if(n>GIOMAX) n=GIOMAX; t=malloc(n?n:1); if(!t){ e=ENOMEM; break; }
		gil_block_enter(); rv=recv(fd,t,n,fl); if(rv<0)e=errno; gil_block_leave();
		if(rv>=0) guest_write(b,t,rv); free(t); break; }
	case 133: {	/* sendto(fd, buf, len, flags, to, tolen) */
		uint32_t fd=sysarg(argbase,0),b=sysarg(argbase,1),n=sysarg(argbase,2),fl=sysarg(argbase,3),to=sysarg(argbase,4);
		struct sockaddr_storage ss; int hl = to? sockaddr_g2h(to,&ss) : 0;
		char *t; if(n>GIOMAX) n=GIOMAX; t=malloc(n?n:1); if(!t){ e=ENOMEM; break; } guest_read(b,t,n);
		rv=sendto(fd,t,n,fl, (to&&hl>=0)?(struct sockaddr*)&ss:0, hl>0?hl:0); if(rv<0)e=errno; free(t); break; }
	case 125: {	/* recvfrom(fd, buf, len, flags, from, fromlen) */
		uint32_t fd=sysarg(argbase,0),b=sysarg(argbase,1),n=sysarg(argbase,2),fl=sysarg(argbase,3),from=sysarg(argbase,4),flp=sysarg(argbase,5);
		struct sockaddr_storage ss; socklen_t sl=sizeof ss;
		char *t; if(n>GIOMAX) n=GIOMAX; t=malloc(n?n:1); if(!t){ e=ENOMEM; break; }
		gil_block_enter(); rv=recvfrom(fd,t,n,fl,(struct sockaddr*)&ss,&sl); if(rv<0)e=errno; gil_block_leave();
		if(rv>=0){ guest_write(b,t,rv); if(from) sockaddr_h2g((struct sockaddr*)&ss,from,flp); } free(t); break; }
	case 134:	/* shutdown(fd, how) */
		if(shutdown(sysarg(argbase,0),sysarg(argbase,1))<0) e=errno; break;
	case 150: {	/* getsockname(fd, addr, addrlen) */
		struct sockaddr_storage ss; socklen_t sl=sizeof ss;
		if(getsockname(sysarg(argbase,0),(struct sockaddr*)&ss,&sl)<0){ e=errno; break; }
		sockaddr_h2g((struct sockaddr*)&ss, sysarg(argbase,1), sysarg(argbase,2)); break; }
	case 141: {	/* getpeername(fd, addr, addrlen) */
		struct sockaddr_storage ss; socklen_t sl=sizeof ss;
		if(getpeername(sysarg(argbase,0),(struct sockaddr*)&ss,&sl)<0){ e=errno; break; }
		sockaddr_h2g((struct sockaddr*)&ss, sysarg(argbase,1), sysarg(argbase,2)); break; }
	case 105: {	/* setsockopt(fd, level, optname, optval, optlen) */
		int hl,ho; uint32_t fd=sysarg(argbase,0), val=sysarg(argbase,3), len=sysarg(argbase,4);
		char buf[64];
		if(sockopt_g2h((int)sysarg(argbase,1),(int)sysarg(argbase,2),&hl,&ho)<0){ rv=0; break; }
		if(len>sizeof buf) len=sizeof buf;
		guest_read(val,buf,len);
		if(setsockopt(fd,hl,ho,buf,len)<0) e=errno; break; }
	case 118: {	/* getsockopt(fd, level, optname, optval, optlenp) */
		int hl,ho; uint32_t fd=sysarg(argbase,0), val=sysarg(argbase,3), lp=sysarg(argbase,4);
		socklen_t sl; char buf[64];
		if(sockopt_g2h((int)sysarg(argbase,1),(int)sysarg(argbase,2),&hl,&ho)<0){
			if(val&&lp){ uint32_t l=r32(lp); char z[4]={0,0,0,0}; guest_write(val,z,l>4?4:l); } rv=0; break; }
		sl=lp?r32(lp):0; if(sl>sizeof buf) sl=sizeof buf;
		if(getsockopt(fd,hl,ho,buf,&sl)<0){ e=errno; break; }
		if(val) guest_write(val,buf,sl); if(lp) w32(lp,sl); break; }
	case 114: {	/* sendmsg(fd, msghdr, flags) -- iov gathered; msg_name + msg_accrights (SCM_RIGHTS) */
		uint32_t fd=sysarg(argbase,0), mp=sysarg(argbase,1), fl=sysarg(argbase,2);
		uint32_t np=r32(mp+0), iovp=r32(mp+8), iovc=r32(mp+12), arp=r32(mp+16), arl=r32(mp+20);
		struct msghdr mh; struct iovec iv; struct sockaddr_storage ss;
		char *gb; long total; int hl; char cbuf[CMSG_SPACE(16*sizeof(int))];
		memset(&mh,0,sizeof mh);
		gb=iov_gather(iovp,iovc,&total); iv.iov_base=gb; iv.iov_len=total; mh.msg_iov=&iv; mh.msg_iovlen=1;
		if(np){ hl=sockaddr_g2h(np,&ss); if(hl>=0){ mh.msg_name=&ss; mh.msg_namelen=hl; } }
		if(arp && arl>0){ int nfds=arl/4, k; struct cmsghdr *c=(struct cmsghdr*)cbuf; int *fds;
			if(nfds>16) nfds=16;
			mh.msg_control=cbuf; mh.msg_controllen=CMSG_SPACE(nfds*sizeof(int));
			c->cmsg_level=SOL_SOCKET; c->cmsg_type=SCM_RIGHTS; c->cmsg_len=CMSG_LEN(nfds*sizeof(int));
			fds=(int*)CMSG_DATA(c); for(k=0;k<nfds;k++) fds[k]=(int)r32(arp+k*4); }	/* guest fd == host fd */
		rv=sendmsg(fd,&mh,fl); if(rv<0)e=errno; free(gb); break; }
	case 113: {	/* recvmsg(fd, msghdr, flags) */
		uint32_t fd=sysarg(argbase,0), mp=sysarg(argbase,1), fl=sysarg(argbase,2);
		uint32_t np=r32(mp+0), iovp=r32(mp+8), iovc=r32(mp+12), arp=r32(mp+16), arl=r32(mp+20);
		struct msghdr mh; struct iovec iv; struct sockaddr_storage ss;
		char *rb; size_t total=0; uint32_t i; char cbuf[CMSG_SPACE(16*sizeof(int))];
		memset(&mh,0,sizeof mh);
		if(iovc>1024) iovc=1024;
		for(i=0;i<iovc;i++){ int32_t l=(int32_t)r32(iovp+i*8+4);	/* checked, capped sum */
			if(l<=0) continue; if((size_t)l > GIOMAX-total){ total=GIOMAX; break; } total+=(size_t)l; }
		rb=malloc(total?total:1); if(!rb){ e=ENOMEM; break; }
		iv.iov_base=rb; iv.iov_len=total; mh.msg_iov=&iv; mh.msg_iovlen=1;
		if(np){ mh.msg_name=&ss; mh.msg_namelen=sizeof ss; }
		if(arp && arl>0){ mh.msg_control=cbuf; mh.msg_controllen=sizeof cbuf; }
		gil_block_enter(); rv=recvmsg(fd,&mh,fl); if(rv<0)e=errno; gil_block_leave();
		if(rv<0){ free(rb); break; }
		iov_scatter(iovp,iovc,rb,rv); free(rb);
		if(np) sockaddr_h2g((struct sockaddr*)&ss, np, mp+4);	/* addr + msg_namelen */
		if(arp){ int got=0; struct cmsghdr *c;			/* received fds -> msg_accrights */
			for(c=CMSG_FIRSTHDR(&mh); c; c=CMSG_NXTHDR(&mh,c))
				if(c->cmsg_level==SOL_SOCKET && c->cmsg_type==SCM_RIGHTS){
					int n=(int)((c->cmsg_len-CMSG_LEN(0))/sizeof(int)), k; int *fds=(int*)CMSG_DATA(c);
					for(k=0;k<n && (uint32_t)(got*4)<arl;k++){ w32(arp+got*4, fds[k]); got++; } }
			w32(mp+20, got*4); }
		break; }
	/* ---- 4.2BSD filesystem / process syscalls (host passthrough) ---- */
	case 14:	/* mknod(path, mode, dev) */
		if(mknod(hostpath(sysarg(argbase,0)), sysarg(argbase,1), sysarg(argbase,2))<0) e=errno; break;
	case 16:	/* chown(name, uid, gid) */
		if(chown(hostpath(sysarg(argbase,0)), (uid_t)sysarg(argbase,1), (gid_t)sysarg(argbase,2))<0) e=errno; break;
	case 30: {	/* utime(file, time_t timep[2]) -- {actime, modtime}, or 0 = now */
		uint32_t tp=sysarg(argbase,1); char *p=hostpath(sysarg(argbase,0));
		if(tp){ struct timeval tv[2];
			tv[0].tv_sec=(int32_t)r32(tp+0); tv[0].tv_usec=0;
			tv[1].tv_sec=(int32_t)r32(tp+4); tv[1].tv_usec=0;
			if(utimes(p,tv)<0) e=errno; }
		else if(utimes(p,0)<0) e=errno;
		break; }
	case 35: {	/* ftime(struct timeb *) -- {time, millitm, timezone, dstflag} */
		uint32_t tp=sysarg(argbase,0), sec, ms=0; char *ep=getenv("APSIM_EPOCH");
		if(ep) sec=(uint32_t)strtoul(ep,0,0);
		else if(getenv("APSIM_DET")) sec=1000000000;
		else { struct timeval htv; gettimeofday(&htv,0); sec=(uint32_t)htv.tv_sec; ms=(uint32_t)(htv.tv_usec/1000); }
		if(tp){ w32(tp+0,sec); w16(tp+4,ms); w16(tp+6,0); w16(tp+8,0); }
		rv=0; break; }
	case 44:	/* profil(buff, bufsiz, offset, scale) -- accepted (no PC sampling) */
		rv=0; break;
	case 57:	/* symlink(target,linkpath) [BSD]  /  utssys(cbuf,mv,type) [System III] */
		if(Ksys3){	/* type 0 = uname (36-byte utsname), type 2 = ustat */
			uint32_t cb=sysarg(argbase,0); int type=sysarg(argbase,2);
			if(type==0){ char u[36], hn[65];
				memset(u,0,sizeof u); memcpy(u,"sys3",4);
				if(gethostname(hn,sizeof hn)==0){ hn[8]=0; memcpy(u+9,hn,strlen(hn)); } else memcpy(u+9,"apsim",5);
				memcpy(u+18,"3.0",3); memcpy(u+27,"1",1);
				guest_write(cb,u,sizeof u); rv=0; }
			else e=EINVAL;
			break; }
		if(symlink(gstr(sysarg(argbase,0)), hostpath_nf(sysarg(argbase,1)))<0) e=errno; break;
	case 58: {	/* readlink(path, buf, bufsiz) -> byte count */
		char tmp[1024]; uint32_t bs=sysarg(argbase,2);
		int n=readlink(hostpath_nf(sysarg(argbase,0)), tmp, sizeof tmp);
		if(n<0){ e=errno; break; }
		if((uint32_t)n>bs) n=bs;
		guest_write(sysarg(argbase,1), tmp, n); rv=n; break; }
	case 129:	/* truncate(path, length) */
		if(truncate(hostpath(sysarg(argbase,0)), (off_t)(int32_t)sysarg(argbase,1))<0) e=errno; break;
	case 130:	/* ftruncate(fd, length) */
		if(ftruncate(sysarg(argbase,0), (off_t)(int32_t)sysarg(argbase,1))<0) e=errno; break;
	case 136:	/* mkdir(path, mode) */
		if(mkdir(hostpath(sysarg(argbase,0)), sysarg(argbase,1)&07777)<0) e=errno; break;
	case 137:	/* rmdir(path) */
		if(rmdir(hostpath(sysarg(argbase,0)))<0) e=errno; break;
	case 120: {	/* readv(fd, iov, iovcnt) -- mirror of writev */
		uint32_t fd=sysarg(argbase,0), iovp=sysarg(argbase,1), n=sysarg(argbase,2), i;
		long tot=0;
		if(n>1024) n=1024;
		for(i=0;i<n;i++){
			uint32_t base=r32(iovp+i*8), len=r32(iovp+i*8+4);
			if(len){ char *t; long rd; int se; if(len>GIOMAX) len=GIOMAX;
				t=malloc(len); if(!t){ if(tot==0)e=ENOMEM; break; }
				gil_block_enter(); rd=read(fd,t,len); se=errno; gil_block_leave();
				if(rd<0){ free(t); if(tot==0)e=se; break; }
				guest_write(base,t,rd); free(t);
				tot+=rd; if(rd<(long)len) break; }
		}
		rv=tot; break; }
	case 117: {	/* getrusage(who, rusage) -- zero-filled 72-byte 4.2 struct */
		uint32_t rp=sysarg(argbase,1); char z[72];
		memset(z,0,sizeof z); if(rp) guest_write(rp,z,sizeof z); rv=0; break; }
	case 83: {	/* setitimer(which, newval, oldval) -- ITIMER_REAL via host */
		int which=sysarg(argbase,0); uint32_t np=sysarg(argbase,1), op=sysarg(argbase,2);
		struct itimerval nv, ov;
		if(which!=ITIMER_REAL){ rv=0; break; }		/* VIRTUAL/PROF: accept as no-op */
		memset(&nv,0,sizeof nv);
		if(np){ nv.it_interval.tv_sec=(int32_t)r32(np+0); nv.it_interval.tv_usec=(int32_t)r32(np+4);
			nv.it_value.tv_sec=(int32_t)r32(np+8);  nv.it_value.tv_usec=(int32_t)r32(np+12); }
		if(setitimer(ITIMER_REAL,&nv,&ov)<0){ e=errno; break; }
		if(op){ w32(op+0,ov.it_interval.tv_sec); w32(op+4,ov.it_interval.tv_usec);
			w32(op+8,ov.it_value.tv_sec);  w32(op+12,ov.it_value.tv_usec); }
		rv=0; break; }
	case 86: {	/* getitimer(which, val) */
		int which=sysarg(argbase,0); uint32_t vp=sysarg(argbase,1); struct itimerval ov;
		if(which!=ITIMER_REAL){ if(vp){ int k; for(k=0;k<16;k+=4) w32(vp+k,0); } rv=0; break; }
		if(getitimer(ITIMER_REAL,&ov)<0){ e=errno; break; }
		if(vp){ w32(vp+0,ov.it_interval.tv_sec); w32(vp+4,ov.it_interval.tv_usec);
			w32(vp+8,ov.it_value.tv_sec);  w32(vp+12,ov.it_value.tv_usec); }
		rv=0; break; }
	/* ---- more 4.2/4.3 user-mode syscalls ---- */
	case 95:	/* fsync(fd) */
		if(fsync(sysarg(argbase,0))<0) e=errno; break;
	case 123:	/* fchown(fd, uid, gid) */
		if(fchown(sysarg(argbase,0),(uid_t)sysarg(argbase,1),(gid_t)sysarg(argbase,2))<0) e=errno; break;
	case 124:	/* fchmod(fd, mode) */
		if(fchmod(sysarg(argbase,0), sysarg(argbase,1)&07777)<0) e=errno; break;
	case 131:	/* flock(fd, op) -- BSD LOCK_SH/EX/NB/UN match Linux */
		gil_block_enter();
		if(flock(sysarg(argbase,0), sysarg(argbase,1))<0) e=errno;
		gil_block_leave(); break;
	case 138: {	/* utimes(file, struct timeval[2]) -- microsecond file times */
		uint32_t tp=sysarg(argbase,1); char *p=hostpath(sysarg(argbase,0));
		if(tp){ struct timeval tv[2];
			tv[0].tv_sec=(int32_t)r32(tp+0); tv[0].tv_usec=(int32_t)r32(tp+4);
			tv[1].tv_sec=(int32_t)r32(tp+8); tv[1].tv_usec=(int32_t)r32(tp+12);
			if(utimes(p,tv)<0) e=errno; }
		else if(utimes(p,0)<0) e=errno; break; }
	case 146: {	/* killpg(pgrp, sig) */
		int pg=(int)sysarg(argbase,0), gsig=(int)sysarg(argbase,1);
		int hs=(gsig>=1 && gsig<32)?sig_g2h(gsig):gsig;
		if(killpg(pg, hs?hs:gsig)<0) e=errno; break; }
	case 96:	/* setpriority(which, who, prio) */
		if(setpriority(sysarg(argbase,0),sysarg(argbase,1),(int)(int32_t)sysarg(argbase,2))<0) e=errno; break;
	case 100:	/* getpriority(which, who) */
		errno=0; rv=getpriority(sysarg(argbase,0),sysarg(argbase,1));
		if(rv==-1 && errno) e=errno; break;
	case 79: {	/* getgroups(gidsetsize, gidset) -- one group (the guest gid) */
		uint32_t sz=sysarg(argbase,0), gp=sysarg(argbase,1);
		if(sz>0 && gp) w32(gp, Ggid);
		rv=1; break; }
	case 80:	/* setgroups -- accepted (no-op in the sandbox) */ rv=0; break;
	case 144: {	/* getrlimit(resource, rlp) -> unlimited */
		uint32_t rlp=sysarg(argbase,1);
		if(rlp){ w32(rlp+0,0x7fffffff); w32(rlp+4,0x7fffffff); } rv=0; break; }
	case 145:	/* setrlimit -- accepted */ rv=0; break;
	case 87: {	/* gethostname(name, namelen) */
		uint32_t np=sysarg(argbase,0), nl=sysarg(argbase,1); char h[256]; uint32_t l;
		if(gethostname(h,sizeof h)<0){ e=errno; break; }
		h[sizeof h-1]=0; l=strlen(h)+1; if(l>nl) l=nl; if(np) guest_write(np,h,l); rv=0; break; }
	case 88:	/* sethostname -- accepted (no-op) */ rv=0; break;
	case 142:	/* gethostid -> 0 */ rv=0; break;
	case 143:	/* sethostid -- accepted */ rv=0; break;
	/* ---- NetBSD/vax (ELF) personality: numbers that diverge from BSD ---- */
	case 197: {	/* mmap(addr,len,prot,flags,fd,pad,off_t pos) -- NetBSD 6-arg+pad */
		uint32_t addr=sysarg(argbase,0), len=sysarg(argbase,1);
		int flags=(int)sysarg(argbase,3), fd=(int)sysarg(argbase,4);
		uint32_t alog=((uint32_t)flags>>24)&0xff;	/* NetBSD MAP_ALIGNED(n): align to 1<<n.
					 * jemalloc requires chunk-aligned chunks and computes
					 * every pointer->metadata lookup by masking with the
					 * chunk alignment -- ignoring this corrupts the heap. */
		if(!Knetbsd){ e=EINVAL; break; }
		len=(len+PGMASK)&~PGMASK;
		if(alog){
			uint32_t align;
			if(alog<PGBITS) alog=PGBITS;
			if(alog>28){ e=ENOMEM; break; }	/* >256MB alignment: refuse */
			align=1u<<alog;
			NB_mmap_next=(NB_mmap_next+align-1)&~(align-1);
			if(Dbg) fprintf(stderr,"{mmap MAP_ALIGNED(%u) -> 0x%08x}\n",alog,NB_mmap_next);
		}
		/* Address selection and content population are independent:
		 * MAP_FIXED picks the caller's address but the file (or the
		 * zero-fill for MAP_ANON) must still land there -- ld.elf_so
		 * maps every library's data segment MAP_FIXED inside the range
		 * it reserved, and the old "honor the address, load nothing"
		 * handed rtld an image whose data segment read as zeros. */
		if(flags&0x10) rv=addr;				/* MAP_FIXED */
		else { rv=NB_mmap_next; NB_mmap_next+=len; }
		if(flags&0x1000){				/* MAP_ANON: zero-fill.
				 * Fresh pages are calloc'd, but a re-mapped range
				 * (rtld's bss overlay on the tail of a file map)
				 * holds stale bytes that MUST vanish. */
			static char zpg[4096]; uint32_t o, n;
			for(o=0;o<len;o+=n){ n=len-o>4096?4096:len-o; guest_write(rv+o,zpg,n); }
		} else if(fd>=0){				/* file-backed: read it in */
			off_t pos; unsigned char *tmp; long got;
			static char zpg[4096]; uint32_t o, n;
			pos=(off_t)sysarg(argbase,6) | ((off_t)sysarg(argbase,7)<<32);
			tmp=malloc(len); got=pread(fd,tmp,len,pos);
			if(got<0){ e=errno; free(tmp); break; }
			if(got>0) guest_write(rv,(char*)tmp,got);
			for(o=got;o<len;o+=n){ n=len-o>4096?4096:len-o; guest_write(rv+o,zpg,n); }
			free(tmp);
		} else e=EINVAL;
		break; }
	case 73:	/* munmap -- accept (sparse VA is not reclaimed) */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 74:	/* mprotect -- accept (no per-page protection emulated) */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 75:	/* madvise -- accept */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 273:	/* minherit -- accept */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 202: {	/* __sysctl(name,namelen,old,oldlenp,new,newlen) */
		uint32_t namep=sysarg(argbase,0), nlen=sysarg(argbase,1);
		uint32_t oldp=sysarg(argbase,2), oldlenp=sysarg(argbase,3);
		uint32_t top,sub,want,i; static uint32_t sctl_seed=0x2545f491u;
		if(!Knetbsd){ e=EINVAL; break; }
		top = nlen>=1 ? r32(namep)   : 0;
		sub = nlen>=2 ? r32(namep+4) : 0;
		want = oldlenp ? r32(oldlenp) : 0;
		if(top==1 && sub==81){		/* CTL_KERN.KERN_ARND -> random bytes (stack guard) */
			for(i=0;oldp && i<want;i++){ sctl_seed=sctl_seed*1103515245u+12345u; wb(oldp+i,(sctl_seed>>16)&0xff); }
			if(oldlenp) w32(oldlenp,want); rv=0; break; }
		if(top==6 && sub==7){		/* CTL_HW.HW_PAGESIZE */
			if(oldp && want>=4) w32(oldp,PGSZ); if(oldlenp) w32(oldlenp,4); rv=0; break; }
		if(top==6 && (sub==3 || sub==16)){	/* CTL_HW.HW_NCPU / HW_NCPUONLINE:
					 * exactly one CPU everywhere, so libc's
					 * hardware_concurrency() is 1 and thread pools
					 * (gdb's DWARF workers) don't fan out */
			if(oldp && want>=4) w32(oldp,1); if(oldlenp) w32(oldlenp,4); rv=0; break; }
		if(top==1 && sub==47){		/* KERN_PROC2: {op, arg, elemsz, count} */
			uint32_t op  = nlen>=3 ? r32(namep+8)  : 0;
			uint32_t arg = nlen>=4 ? r32(namep+12) : 0;
			uint32_t esz = nlen>=5 ? r32(namep+16) : KP2_SZ;
			uint32_t cnt = nlen>=6 ? r32(namep+20) : ~0u;
			static struct hostproc hp[128]; int n, k, m=0;
			if(esz==0 || esz>4096){ e=EINVAL; break; }
			n=hostproc_scan(hp,128);
			for(k=0;k<n;k++){
				struct hostproc *h=&hp[k]; int keep=1;
				switch(op){
				case 1: keep = ((uint32_t)h->pid==arg); break;	/* PID */
				case 2: keep = ((uint32_t)h->pgrp==arg); break;	/* PGRP */
				case 3: keep = ((uint32_t)h->sess==arg); break;	/* SESSION */
				case 4: keep = (arg==0xffffffffu) ? (h->tty==0)	/* TTY; NODEV */
						: ((uint32_t)h->tty==arg); break;
				case 5: case 6: keep = (arg==Guid); break;	/* UID/RUID */
				default: break;					/* ALL */
				}
				if(!keep) continue;
				if(oldp && (uint32_t)(m+1)*esz<=want && (!cnt || (uint32_t)m<cnt))
					kp2_fill(oldp+(uint32_t)m*esz, h, esz);
				m++;
			}
			if(oldp && cnt && (uint32_t)m>cnt) m=cnt;
					/* the count limit caps the copy-out only; the
					 * SIZING call (kvm_getproc2 passes count 0 with
					 * a null buffer) must still report everything */
			if(oldlenp) w32(oldlenp, (uint32_t)m*esz + (oldp?0:esz));
					/* sizing call: pad by one entry, as the kernel
					 * does, so ps's buffer absorbs new arrivals */
			rv=0; break; }
		if(top==1 && sub==64){		/* KERN_LWP: {pid, elemsz, count} -- one LWP
					 * per process in apsim; ps cross-checks these
					 * against KERN_PROC2 and rejects a process
					 * whose LWP list is missing or inconsistent */
			int32_t qpid = nlen>=3 ? (int32_t)r32(namep+8) : -1;
			uint32_t esz = nlen>=4 ? r32(namep+12) : 128;
			static struct hostproc hp[128]; int n, k, m=0;
			static char zl[128];
			if(esz==0||esz>4096){ e=EINVAL; break; }
			n=hostproc_scan(hp,128);
			for(k=0;k<n;k++){
				struct hostproc *h=&hp[k]; unsigned char st; uint32_t cl, o;
				if(qpid>0 && h->pid!=qpid) continue;
				if(oldp && (uint32_t)(m+1)*esz<=want){
					uint32_t gl=oldp+(uint32_t)m*esz;
					for(o=0;o<esz;o+=sizeof zl)
						guest_write(gl+o, zl, esz-o<sizeof zl?esz-o:sizeof zl);
					switch(h->st){
					case 'R': st=7; break; case 'T': case 't': st=4; break;
					case 'Z': st=5; break; default: st=3; break; }
					if(32+4<=esz)  w32(gl+32,1);		/* l_lid */
					if(36+4<=esz)  w32(gl+36,0x80);		/* l_flag: L_SINTR */
					if(58<esz)     wb(gl+58,st);		/* l_stat */
					if(64+5<=esz && st==3) guest_write(gl+64,"wait",5);	/* l_wmesg */
					if(104+4<=esz) w32(gl+104,(uint32_t)h->pid);
					cl=(uint32_t)strlen(h->comm); if(cl>19)cl=19;
					if(108+cl<=esz) guest_write(gl+108,h->comm,cl);
				}
				m++;
			}
			if(oldlenp) w32(oldlenp,(uint32_t)m*esz + (oldp?0:esz));
			rv=0; break; }
		if(top==1 && sub==48){		/* KERN_PROC_ARGS: {pid, op} */
			int32_t qpid = nlen>=3 ? (int32_t)r32(namep+8) : -1;
			uint32_t op  = nlen>=4 ? r32(namep+12) : 1;
			char cm[64]; FILE *cf; uint32_t l;
			if(qpid<0) qpid=getpid();
			snprintf(cm,sizeof cm,"/proc/%d/comm",qpid);
			cf=fopen(cm,"r"); cm[0]=0;
			if(cf){ if(fgets(cm,sizeof cm,cf)){ char *nl=strchr(cm,'\n'); if(nl)*nl=0; }
				fclose(cf); }
			if(op==2||op==4){	/* NARGV/NENV: an int */
				if(oldp && want>=4) w32(oldp, op==2?1:0);
				if(oldlenp) w32(oldlenp,4); rv=0; break; }
			l=strlen(cm)+1;		/* ARGV/PATHNAME: one string */
			if(op==3) l=0;		/* ENV: empty */
			if(oldp && l){ uint32_t nn=want<l?want:l; guest_write(oldp,cm,nn); }
			if(oldlenp) w32(oldlenp,l);
			rv=0; break; }
		if(top==1 && sub==83){		/* KERN_BOOTTIME: struct timeval {sec64,usec} */
			FILE *uf=fopen("/proc/uptime","r"); double up=0; int64_t bt;
			if(uf){ if(fscanf(uf,"%lf",&up)!=1) up=0; fclose(uf); }
			bt=(int64_t)time(0)-(int64_t)up;
			if(oldp && want>=12){ w32(oldp,(uint32_t)bt); w32(oldp+4,(uint32_t)(bt>>32)); w32(oldp+8,0); }
			if(oldlenp) w32(oldlenp,12);
			rv=0; break; }
		{			/* string nodes: hostname + the uname family */
			const char *s=0; char hn[256];
			if(top==1 && sub==10){		/* KERN_HOSTNAME */
				if(gethostname(hn,sizeof hn)) strcpy(hn,"apsim");
				hn[sizeof hn-1]=0; s=hn; }
			else if(top==1 && sub==1)  s="NetBSD";		/* KERN_OSTYPE */
			else if(top==1 && sub==2)  s="10.0";		/* KERN_OSRELEASE */
			else if(top==1 && sub==4)  s="NetBSD 10.0 (APSIM)";	/* KERN_VERSION */
			else if(top==6 && sub==1)  s="vax";		/* HW_MACHINE */
			else if(top==6 && sub==2)  s="VAX 11/780 (apsim)";	/* HW_MODEL */
			else if(top==6 && sub==12) s="vax";		/* HW_MACHINE_ARCH */
			if(s){ uint32_t l=strlen(s)+1;
				if(oldp){ uint32_t n=want<l?want:l; guest_write(oldp,s,n); }
				if(oldlenp) w32(oldlenp,l); rv=0; break; } }
		if(oldlenp) w32(oldlenp,0); rv=0; break; }	/* unknown: empty result, succeed */
	case 26: {	/* ptrace(request, pid, addr, data) -- opt-in APSIM_PTRACE.
			 * syscall 26 = ptrace in both the BSD a.out lineage and NetBSD,
			 * so this serves every personality (struct reg order matches). */
		int req=(int)sysarg(argbase,0), pid=(int)sysarg(argbase,1);
		uint32_t addr=sysarg(argbase,2), data=sysarg(argbase,3); long prv=0; int er;
		if(!Gptrace){ e=EINVAL; break; }
		if(req==PT_TRACE_ME){ Traced=1; rv=0; break; }	/* tracee declares itself */
		er=pt_tracer_op(req,pid,addr,data,&prv);
		if(er){ e=er; break; }
		rv=prv; break; }
	case 344: case 455: {	/* kqueue() / kqueue1(flags) */
		int i;
		if(!Knetbsd){ e=EINVAL; break; }
		for(i=0;i<KQ_MAX && Kq[i].fd>0;i++);
		if(i==KQ_MAX){ e=EMFILE; break; }
		rv=open("/dev/null",O_RDONLY|(code==455 && (sysarg(argbase,0)&0x400000)?O_CLOEXEC:0));
		if(rv<0){ e=errno; break; }
		Kq[i].fd=(int)rv; memset(Kq[i].ev,0,sizeof Kq[i].ev);
		break; }
	case 435: case 501: {	/* __kevent50/__kevent100(kq, chg, nchg, evl, nev, ts) */
		struct kq *q; uint32_t chg, nchg, evl, nev, tsp, i, nout=0;
		int64_t deadline=-1;
		if(!Knetbsd){ e=EINVAL; break; }
		q=kq_find((int)sysarg(argbase,0));
		if(!q){ e=EBADF; break; }
		chg=sysarg(argbase,1); nchg=sysarg(argbase,2);
		evl=sysarg(argbase,3); nev=sysarg(argbase,4); tsp=sysarg(argbase,5);
		if(nchg>64||nev>64){ e=EINVAL; break; }
		if(tsp) deadline = now_ms() + (int64_t)(int32_t)r32(tsp)*1000 + (int32_t)r32(tsp+8)/1000000;
		for(i=0;i<nchg;i++){		/* apply the changelist */
			uint32_t c=chg+i*28, id=r32(c), fil=r32(c+4), fl=r32(c+8);
			int k, free_=-1, found=-1;
			for(k=0;k<KQEV_MAX;k++){
				if(q->ev[k].live && q->ev[k].ident==id && q->ev[k].filter==fil) found=k;
				else if(!q->ev[k].live && free_<0) free_=k;
			}
			if(fl&0x0002){ if(found>=0) q->ev[found].live=0; continue; }	/* EV_DELETE */
			if(!(fl&0x0001)) continue;					/* !EV_ADD */
			k = found>=0?found:free_;
			if(k<0) continue;
			q->ev[k].live=1; q->ev[k].ident=id; q->ev[k].filter=fil;
			q->ev[k].flags=fl; q->ev[k].fflags=r32(c+12); q->ev[k].udata=r32(c+24);
			if(fil==3){ struct stat st;			/* VNODE: baseline */
				if(fstat((int)id,&st)==0){ q->ev[k].vsize=st.st_size;
					q->ev[k].vmtime=st.st_mtime; q->ev[k].vnlink=st.st_nlink; } }
			if(fil==6){ int64_t iv=(int64_t)(int32_t)r32(c+16);	/* TIMER: ms */
				q->ev[k].tival_ms=iv>0?iv:1; q->ev[k].tnext_ms=now_ms()+q->ev[k].tival_ms; }
		}
		for(;;){			/* poll loop until an event or the timeout */
			int k;
			for(k=0;k<KQEV_MAX && nout<nev;k++){
				struct kqev *v=&q->ev[k];
				uint32_t trig=0; int64_t data=0;
				if(!v->live) continue;
				if(v->filter==0||v->filter==1){		/* READ/WRITE */
					struct pollfd pf; pf.fd=(int)v->ident;
					pf.events = v->filter==0?POLLIN:POLLOUT; pf.revents=0;
					if(poll(&pf,1,0)>0 && (pf.revents&(pf.events|POLLHUP))){
						trig=1; if(v->filter==0){ int na=0;
							if(ioctl(pf.fd,FIONREAD,&na)==0) data=na; } }
				} else if(v->filter==3){		/* VNODE */
					struct stat st;
					if(fstat((int)v->ident,&st)<0 || st.st_nlink==0){
						if(v->fflags&0x0001){ trig=0x0001; }	/* NOTE_DELETE */
					} else {
						uint32_t ff=0;
						if(st.st_size>v->vsize && (v->fflags&(0x0002|0x0004))) ff|=0x0002|0x0004;
						else if(st.st_mtime!=v->vmtime && (v->fflags&0x0002)) ff|=0x0002;
						if(ff){ trig=ff&v->fflags;
							v->vsize=st.st_size; v->vmtime=st.st_mtime; }
					}
				} else if(v->filter==6){		/* TIMER */
					if(now_ms()>=v->tnext_ms){ trig=1;
						data=1; v->tnext_ms += v->tival_ms; }
				}
				if(trig){
					uint32_t o=evl+nout*28;
					w32(o,v->ident); w32(o+4,v->filter); w32(o+8,v->flags&0x0020);
					w32(o+12, v->filter==3?trig:0);
					w32(o+16,(uint32_t)data); w32(o+20,(uint32_t)(data>>32));
					w32(o+24,v->udata);
					if(v->flags&0x0010) v->live=0;		/* EV_ONESHOT */
					nout++;
				}
			}
			if(nout || nev==0) break;
			if(deadline>=0 && now_ms()>=deadline) break;
			{ struct timespec del={0,100000000}; int rc, se;	/* 100ms tick */
			  gil_block_enter(); rc=nanosleep(&del,0); se=errno; gil_block_leave();
			  if(rc<0 && se==EINTR){ e=EINTR; break; } }
			if(SigRaised){ e=EINTR; break; }
		}
		if(!e) rv=nout;
		break; }
	case 305:	/* issetugid -> 0 (not set-id) */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 311:	/* _lwp_self -> current lwp id */
		if(!Knetbsd){ e=EINVAL; break; } rv = Cur? Cur->lid : 1; break;
	case 316:	/* _lwp_getprivate -> stored TCB pointer */
		if(!Knetbsd){ e=EINVAL; break; } rv=NB_lwp_private; break;
	case 317:	/* _lwp_setprivate(ptr) -- store TLS/TCB pointer */
		if(!Knetbsd){ e=EINVAL; break; } NB_lwp_private=sysarg(argbase,0); rv=0; break;
	/* ---- libpthread on a single LWP.  A process with one thread never has
	 * another LWP to wait for, so park/unpark are trivial: the fast-path
	 * park (no timeout) assumes a pending unpark and returns 0; a timed park
	 * (cond_timedwait) sleeps and returns ETIMEDOUT; unpark/unpark_all have
	 * nobody to wake and return success.  ___lwp_park60(clockid, flags,
	 * ts, unpark, hint, unparkhint): ts at arg2 = {sec64, nsec}. */
	case 478: case 320: case 434: {	/* _lwp_park: block until unparked/timeout.
			 * ___lwp_park60(clockid, flags, ts, unpark, hint, unparkhint);
			 * compat forms put ts@arg0, unpark-lid@arg1.  A park can also
			 * unpark another LWP in the same call (the `unpark` arg). */
		uint32_t tsp, uarg; int64_t ms=-1;
		if(!Knetbsd){ e=EINVAL; break; }
		lwp_main_init();
		if(code==478){ tsp=sysarg(argbase,2); uarg=sysarg(argbase,3);
			if(tsp) ms=(int64_t)(int32_t)r32(tsp)*1000 + (int32_t)r32(tsp+8)/1000000; }
		else { tsp=sysarg(argbase,0); uarg=sysarg(argbase,1);
			if(tsp) ms=(int64_t)(int32_t)r32(tsp)*1000 + (int32_t)r32(tsp+(code==434?8:4))/1000000; }
		if(uarg) lwp_unpark_lid((int)uarg);
		if(Cur->unpark){ Cur->unpark=0; rv=0; break; }	/* a token was waiting */
		Cur->state=LWP_PARK; Cur->waitlid=-1;
		Cur->deadline = (ms>=0)? lwp_now_ms()+ms : -1;
		{ int w=lwp_park_wait(); if(w) e=w; else rv=0; }  /* blocks this thread; EINTR
					 * flows through the ERESTART filter (re-park or deliver) */
		break; }
	case 321: {	/* _lwp_unpark(lwp, hint) */
		if(!Knetbsd){ e=EINVAL; break; }
		lwp_main_init(); lwp_unpark_lid((int)sysarg(argbase,0)); rv=0; break; }
	case 322: {	/* _lwp_unpark_all(targets, ntargets, hint) -> count */
		uint32_t lp=sysarg(argbase,0), n=sysarg(argbase,1), i;
		if(!Knetbsd){ e=EINVAL; break; }
		lwp_main_init();
		if(lp) for(i=0;i<n && i<1024;i++) lwp_unpark_lid((int)r32(lp+i*4));
		rv=n; break; }
	case 313: case 314:	/* _lwp_suspend / _lwp_continue -- accept (cooperative) */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 310:	/* _lwp_exit -- terminate the current LWP (this host thread ends) */
		if(!Knetbsd){ e=EINVAL; break; }
		lwp_main_init();
		if(Nlwp<=1) exit(0);			/* last LWP: the process exits */
		Nlwp--;
		Cur->state = Cur->detached ? LWP_FREE : LWP_ZOMB;
		LDBG("exit lid=%d Nlwp=%d\n", Cur->lid, Nlwp);
		lwp_wake_waiters(Cur->lid);
		gil_drop();				/* release the GIL, then leave the thread */
		pthread_exit(0);
		/* NOTREACHED */
	case 312: {	/* _lwp_wait(lid, &departed) -- reap/await a departed LWP */
		int wlid=(int)sysarg(argbase,0); uint32_t dep=sysarg(argbase,1); int i;
		struct glwp *z=0;
		if(!Knetbsd){ e=EINVAL; break; }
		lwp_main_init();
		for(i=0;i<NLWP;i++) if(Lwp[i].state==LWP_ZOMB && (wlid==0 || Lwp[i].lid==wlid)){ z=&Lwp[i]; break; }
		if(z){ if(dep) w32(dep,(uint32_t)z->lid); z->state=LWP_FREE; rv=0; break; }
		if(wlid && !lwp_by_lid(wlid)){ e=ESRCH; break; }
		Cur->state=LWP_PARK; Cur->deadline=-1;	/* block until one exits */
		Cur->waitlid=wlid; Cur->waitdep=dep;
		{ int w=lwp_park_wait(); if(w) e=w; else rv=0; }  /* wake writes *departed */
		break; }
	case 318: {	/* _lwp_kill(lwp, sig) -- deliver sig to a specific LWP */
		int tl=(int)sysarg(argbase,0), gs=(int)sysarg(argbase,1);
		struct glwp *t;
		if(!Knetbsd){ e=EINVAL; break; }
		if(gs<0||gs>=32){ e=EINVAL; break; }
		lwp_main_init();
		t = (tl<=0) ? Cur : lwp_by_lid(tl);	/* <=0 targets the caller (lwpid 0/self) */
		if(!t){ e=ESRCH; break; }
		if(gs==0){ rv=0; break; }		/* sig 0: existence check only */
		t->tpending[gs]=1; SigRaised=1;		/* thread-directed: delivered on t, its mask */
		lwp_poke(t);				/* rouse t if parked or blocked in a syscall */
		rv=0; break; }
	case 323:	/* _lwp_setname -- accept */
	case 319:	/* _lwp_detach -- accept */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 324:	/* _lwp_getname(lwp, name, len) -> "" */
		if(!Knetbsd){ e=EINVAL; break; }
		{ uint32_t nb=sysarg(argbase,1), nl=sysarg(argbase,2); if(nb&&nl) wb(nb,0); } rv=0; break;
	case 325: {	/* _lwp_ctl(features, &addr) -- per-LWP fast-info area.
			 * struct lwpctl { volatile int lc_curcpu, lc_pctr; }; hand back
			 * a small guest region with lc_curcpu = 0 (cpu 0, not NONE). */
		uint32_t ap2=sysarg(argbase,1);
		if(!Knetbsd){ e=EINVAL; break; }
		if(!NB_lwpctl){ NB_lwpctl=NB_mmap_next; NB_mmap_next+=PGSZ; w32(NB_lwpctl,0); w32(NB_lwpctl+4,0); }
		if(ap2) w32(ap2, NB_lwpctl);
		rv=0; break; }
	case 346:	/* _sched_setparam -- accept (single LWP, one priority) */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 416:	/* __posix_fadvise50(fd, PAD, off64, len64, advice) -- advisory
			 * I/O hint (xz issues it); nothing to model, accept */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 309: {	/* _lwp_create(ucontext, flags, &new_lwp) -- spawn a green LWP
			 * sharing the guest address space.  The start context's machine
			 * state (gregs at ucp+36: r0-r11, ap, fp, sp, pc, psl) becomes the
			 * new LWP's registers; _UC_TLSBASE means the TLS pointer sits at
			 * [sp] (pop it, as cpu_setmcontext does). */
		uint32_t ucp=sysarg(argbase,0), flags=sysarg(argbase,1), nlp=sysarg(argbase,2), fl, psl;
		struct glwp *l; int i;
		if(!Knetbsd){ e=EINVAL; break; }
		lwp_main_init();
		l=lwp_alloc(); if(!l){ e=EAGAIN; break; }
		for(i=0;i<12;i++) l->start_R[i]=r32(ucp+36+4*i);
		l->start_R[12]=r32(ucp+36+48); l->start_R[13]=r32(ucp+36+52);
		l->start_R[14]=r32(ucp+36+56); l->start_R[15]=r32(ucp+36+60);
		psl=r32(ucp+36+64);
		l->start_cc[0]=(psl>>3)&1; l->start_cc[1]=(psl>>2)&1; l->start_cc[2]=(psl>>1)&1; l->start_cc[3]=psl&1;
		fl=r32(ucp+0);
		if(fl & 0x00080000){ l->start_priv=r32(l->start_R[14]); l->start_R[14]+=4; }	/* _UC_TLSBASE */
		l->start_sigmask=Gsigmask; l->waitlid=-1;
		l->detached=(flags&1)?1:0;		/* LWP_DETACHED */
		l->state=LWP_RUN; Nlwp++;
		if(nlp) w32(nlp,(uint32_t)l->lid);
		if(pthread_create(&l->th,0,lwp_thread_main,l)!=0){	/* spawn the host thread */
			l->state=LWP_FREE; Nlwp--; e=EAGAIN; break; }
		pthread_detach(l->th);			/* never joined; LWP lifecycle is via glwp */
		LDBG("create lid=%d Nlwp=%d\n", l->lid, Nlwp);
		rv=0; break; }
	case 418: {	/* __gettimeofday50(tv, tz) -- 64-bit time_t */
		uint32_t tvp=sysarg(argbase,0); struct timeval tv;
		if(!Knetbsd){ e=EINVAL; break; }
		gettimeofday(&tv,0);
		if(tvp){ w32(tvp+0,(uint32_t)tv.tv_sec); w32(tvp+4,(uint32_t)((uint64_t)tv.tv_sec>>32)); w32(tvp+8,tv.tv_usec); }
		rv=0; break; }
	case 430: {	/* __nanosleep50(rqtp, rmtp) -- timespec {time_t64, long nsec} */
		uint32_t rq=sysarg(argbase,0), rm=sysarg(argbase,1); struct timespec req, rem;
		if(!Knetbsd){ e=EINVAL; break; }
		req.tv_sec=(int32_t)r32(rq+0); req.tv_nsec=(int32_t)r32(rq+8);
		{ int rc; gil_block_enter(); rc=nanosleep(&req,&rem); e=rc<0?errno:0; gil_block_leave(); }
		if(e){						/* EINTR: report remaining */
			if(rm){ w32(rm+0,(uint32_t)rem.tv_sec); w32(rm+4,0); w32(rm+8,rem.tv_nsec); } }
		break; }
	case 425: case 426: {	/* __setitimer50(which,new,old) / __getitimer50(which,val)
			 * NetBSD alarm(3) is setitimer(ITIMER_REAL) in libc, so every
			 * timeout user (ftp, ping, ...) lands here.  itimerval is a
			 * pair of 64-bit-time_t timevals: {sec64@0, usec@8} = 12 each,
			 * interval@0 value@12.  VIRTUAL/PROF tick on host CPU time,
			 * which runs hot relative to emulated instructions -- fine for
			 * their profiling role. */
		int which=(int)sysarg(argbase,0), hw;
		uint32_t np, op; struct itimerval nv, ov;
		if(!Knetbsd){ e=EINVAL; break; }
		hw = which==0?ITIMER_REAL : which==1?ITIMER_VIRTUAL :
		     which==2?ITIMER_PROF : -1;
		if(hw<0){ e=EINVAL; break; }
		memset(&ov,0,sizeof ov);
		if(code==426){
			op=sysarg(argbase,1);
			if(getitimer(hw,&ov)<0){ e=errno; break; }
		} else {
			np=sysarg(argbase,1); op=sysarg(argbase,2);
			if(!np){ e=EFAULT; break; }
			memset(&nv,0,sizeof nv);
			nv.it_interval.tv_sec=(int32_t)r32(np+0);  nv.it_interval.tv_usec=(int32_t)r32(np+8);
			nv.it_value.tv_sec=(int32_t)r32(np+12);    nv.it_value.tv_usec=(int32_t)r32(np+20);
			if(setitimer(hw,&nv,&ov)<0){ e=errno; break; }
		}
		if(op){
			w32(op+0,(uint32_t)ov.it_interval.tv_sec);  w32(op+4,0);
			w32(op+8,(uint32_t)ov.it_interval.tv_usec);
			w32(op+12,(uint32_t)ov.it_value.tv_sec);    w32(op+16,0);
			w32(op+20,(uint32_t)ov.it_value.tv_usec);
		}
		rv=0; break; }
	case 427: {	/* __clock_gettime50(clk, ts) -- 64-bit time_t */
		int clk=(int)sysarg(argbase,0); uint32_t tsp=sysarg(argbase,1); struct timespec ts;
		if(!Knetbsd){ e=EINVAL; break; }
		clock_gettime(clk==3?CLOCK_MONOTONIC:CLOCK_REALTIME,&ts);
		if(tsp){ w32(tsp+0,(uint32_t)ts.tv_sec); w32(tsp+4,(uint32_t)((uint64_t)ts.tv_sec>>32)); w32(tsp+8,ts.tv_nsec); }
		rv=0; break; }
	/* ---- the *at family (NetBSD 10 coreutils reach for these; ln was the
	 * first to hit linkat).  dirfd passes through (AT_FDCWD is -100 on both
	 * sides); absolute paths still take the guest-root mapping, which host
	 * *at calls ignore the dirfd for, so both cases compose.  The AT_* flag
	 * bits differ: NetBSD EACCESS/NOFOLLOW/FOLLOW/REMOVEDIR =
	 * 0x100/0x200/0x400/0x800 vs Linux 0x200/0x100/0x400/0x200. ---- */
#define AT_G2H(f) ( ((f)&0x100?AT_EACCESS:0) | ((f)&0x200?AT_SYMLINK_NOFOLLOW:0) \
		  | ((f)&0x400?AT_SYMLINK_FOLLOW:0) | ((f)&0x800?AT_REMOVEDIR:0) )
	case 457: {	/* linkat(fd1, name1, fd2, name2, flags) */
		int f1=(int32_t)sysarg(argbase,0), f2=(int32_t)sysarg(argbase,2);
		char *n1, *n2;
		if(!Knetbsd){ e=EINVAL; break; }
		n1=strdup(hostpath(sysarg(argbase,1))); n2=strdup(hostpath(sysarg(argbase,3)));
		rv=linkat(f1==-100?AT_FDCWD:f1, n1, f2==-100?AT_FDCWD:f2, n2,
			  AT_G2H(sysarg(argbase,4)) & AT_SYMLINK_FOLLOW);
		if(rv<0)e=errno; free(n1); free(n2); break; }
	case 458: {	/* renameat(fromfd, from, tofd, to) */
		int f1=(int32_t)sysarg(argbase,0), f2=(int32_t)sysarg(argbase,2);
		char *n1, *n2;
		if(!Knetbsd){ e=EINVAL; break; }
		n1=strdup(hostpath_nf(sysarg(argbase,1))); n2=strdup(hostpath_nf(sysarg(argbase,3)));
		rv=renameat(f1==-100?AT_FDCWD:f1, n1, f2==-100?AT_FDCWD:f2, n2);
		if(rv<0)e=errno; free(n1); free(n2); break; }
	case 461: {	/* mkdirat(fd, path, mode) */
		int fd=(int32_t)sysarg(argbase,0);
		if(!Knetbsd){ e=EINVAL; break; }
		rv=mkdirat(fd==-100?AT_FDCWD:fd, hostpath(sysarg(argbase,1)), sysarg(argbase,2)&07777);
		if(rv<0)e=errno; break; }
	case 462: {	/* faccessat(fd, path, mode, flag) */
		int fd=(int32_t)sysarg(argbase,0);
		if(!Knetbsd){ e=EINVAL; break; }
		rv=faccessat(fd==-100?AT_FDCWD:fd, hostpath(sysarg(argbase,1)),
			     sysarg(argbase,2), AT_G2H(sysarg(argbase,3)));
		if(rv<0)e=errno; break; }
	case 463: {	/* fchmodat(fd, path, mode, flag) */
		int fd=(int32_t)sysarg(argbase,0); uint32_t fl=sysarg(argbase,3);
		if(!Knetbsd){ e=EINVAL; break; }
		if(fl&0x200){ rv=0; break; }	/* NOFOLLOW = lchmod: symlink modes are a no-op */
		rv=fchmodat(fd==-100?AT_FDCWD:fd, hostpath(sysarg(argbase,1)), sysarg(argbase,2)&07777, 0);
		if(rv<0)e=errno; break; }
	case 464: {	/* fchownat(fd, path, uid, gid, flag) */
		int fd=(int32_t)sysarg(argbase,0);
		if(!Knetbsd){ e=EINVAL; break; }
		rv=fchownat(fd==-100?AT_FDCWD:fd, hostpath(sysarg(argbase,1)),
			    (uid_t)sysarg(argbase,2), (gid_t)sysarg(argbase,3),
			    AT_G2H(sysarg(argbase,4)) & AT_SYMLINK_NOFOLLOW);
		if(rv<0)e=errno; break; }
	case 466: {	/* fstatat(fd, path, buf, flag) */
		int fd=(int32_t)sysarg(argbase,0); struct stat st;
		if(!Knetbsd){ e=EINVAL; break; }
		if(fstatat(fd==-100?AT_FDCWD:fd, hostpath(sysarg(argbase,1)), &st,
			   AT_G2H(sysarg(argbase,3)) & AT_SYMLINK_NOFOLLOW)<0) e=errno;
		else put_guest_stat_nb(sysarg(argbase,2),&st); break; }
	case 467: {	/* utimensat(fd, path, ts[2], flag) -- timespec {sec64, nsec}
			 * = 12 bytes each; UTIME_NOW/OMIT values match Linux */
		int fd=(int32_t)sysarg(argbase,0); uint32_t tp=sysarg(argbase,2);
		struct timespec ts[2];
		if(!Knetbsd){ e=EINVAL; break; }
		if(tp){ ts[0].tv_sec=(int32_t)r32(tp+0);  ts[0].tv_nsec=(int32_t)r32(tp+8);
			ts[1].tv_sec=(int32_t)r32(tp+12); ts[1].tv_nsec=(int32_t)r32(tp+20); }
		rv=utimensat(fd==-100?AT_FDCWD:fd, hostpath(sysarg(argbase,1)), tp?ts:0,
			     AT_G2H(sysarg(argbase,3)) & AT_SYMLINK_NOFOLLOW);
		if(rv<0)e=errno; break; }
	case 468: {	/* openat(fd, path, flags, mode) -- same flag bits as open(5) */
		int fd=(int32_t)sysarg(argbase,0), fl=sysarg(argbase,2);
		int hf = (fl&3)==0?O_RDONLY:(fl&3)==1?O_WRONLY:O_RDWR;
		char *p;
		if(!Knetbsd){ e=EINVAL; break; }
		p=hostpath(sysarg(argbase,1));
		if(fl&0x000004) hf|=O_NONBLOCK;
		if(fl&0x000008) hf|=O_APPEND;
		if(fl&0x000200) hf|=O_CREAT;
		if(fl&0x000400) hf|=O_TRUNC;
		if(fl&0x000800) hf|=O_EXCL;
		if(fl&0x000100) hf|=O_NOFOLLOW;
		if(fl&0x200000) hf|=O_DIRECTORY;
		if(fl&0x400000) hf|=O_CLOEXEC;
		rv=openat(fd==-100?AT_FDCWD:fd, p, hf, sysarg(argbase,3)&07777);
		if(rv<0)e=errno;
		else { struct stat st;			/* snapshot directories for read() */
			if(fstat(rv,&st)==0 && S_ISDIR(st.st_mode)) dir_open((int)rv,p); }
		break; }
	case 469: {	/* readlinkat(fd, path, buf, bufsiz) */
		int fd=(int32_t)sysarg(argbase,0); char hb[1024]; long n;
		uint32_t gb=sysarg(argbase,2), gl=sysarg(argbase,3);
		if(!Knetbsd){ e=EINVAL; break; }
		if(gl>sizeof hb) gl=sizeof hb;
		n=readlinkat(fd==-100?AT_FDCWD:fd, hostpath_nf(sysarg(argbase,1)), hb, gl);
		if(n<0){ e=errno; break; }
		guest_write(gb,hb,n); rv=n; break; }
	case 470: {	/* symlinkat(target, fd, linkpath) */
		int fd=(int32_t)sysarg(argbase,1);
		char *t, *l;
		if(!Knetbsd){ e=EINVAL; break; }
		t=strdup(gstr(sysarg(argbase,0)));	/* target is NOT root-mapped */
		l=strdup(hostpath_nf(sysarg(argbase,2)));
		rv=symlinkat(t, fd==-100?AT_FDCWD:fd, l);
		if(rv<0)e=errno; free(t); free(l); break; }
	case 471: {	/* unlinkat(fd, path, flag) */
		int fd=(int32_t)sysarg(argbase,0);
		if(!Knetbsd){ e=EINVAL; break; }
		rv=unlinkat(fd==-100?AT_FDCWD:fd, hostpath_nf(sysarg(argbase,1)),
			    AT_G2H(sysarg(argbase,2)) & AT_REMOVEDIR);
		if(rv<0)e=errno; break; }
	case 477: {	/* clock_nanosleep(clock, flags, rqtp, rmtp) -- sleep(1) uses
			 * this now; timespec is the 64-bit-time_t {sec64, nsec} */
		int clk=(int)sysarg(argbase,0), fl=(int)sysarg(argbase,1), err;
		uint32_t rq=sysarg(argbase,2), rm=sysarg(argbase,3);
		struct timespec req, rem;
		if(!Knetbsd){ e=EINVAL; break; }
		req.tv_sec=(int32_t)r32(rq+0); req.tv_nsec=(int32_t)r32(rq+8);
		memset(&rem,0,sizeof rem);
		err=clock_nanosleep(clk==3?CLOCK_MONOTONIC:CLOCK_REALTIME,
				    (fl&1)?TIMER_ABSTIME:0, &req, &rem);
		if(err){ e=err;
			if(err==EINTR && rm && !(fl&1)){
				w32(rm+0,(uint32_t)rem.tv_sec); w32(rm+4,0);
				w32(rm+8,(uint32_t)rem.tv_nsec); } }
		else rv=0;
		break; }
	case 439: {	/* __stat50(path, buf) */
		struct stat st; if(!Knetbsd){ e=EINVAL; break; }
		if(stat(hostpath(sysarg(argbase,0)),&st)<0) e=errno; else put_guest_stat_nb(sysarg(argbase,1),&st); break; }
	case 440: {	/* __fstat50(fd, buf) */
		struct stat st; if(!Knetbsd){ e=EINVAL; break; }
		if(fstat(sysarg(argbase,0),&st)<0) e=errno; else put_guest_stat_nb(sysarg(argbase,1),&st); break; }
	case 441: {	/* __lstat50(path, buf) */
		struct stat st; if(!Knetbsd){ e=EINVAL; break; }
		if(lstat(hostpath_nf(sysarg(argbase,0)),&st)<0) e=errno; else put_guest_stat_nb(sysarg(argbase,1),&st); break; }
	case 390: {	/* __getdents30(fd, buf, count) -- modern NetBSD dirent:
			 * d_fileno u64 @0, d_reclen u16 @8, d_namlen u16 @10,
			 * d_type u8 @12, name @13; reclen = (13+len+1+7)&~7 */
		int fd=(int)sysarg(argbase,0); uint32_t gbuf=sysarg(argbase,1), cnt=sysarg(argbase,2);
		char hb[4096]; long n, off; uint32_t out=0; long long resume=-1;
		off_t before;
		if(!Knetbsd){ e=EINVAL; break; }
		before=lseek(fd,0,SEEK_CUR);
		n=syscall(SYS_getdents64, fd, hb, sizeof hb);
		if(n<0){ e=errno; break; }
		for(off=0; off<n; ){
			uint64_t ino; int64_t doff; uint16_t hrl; unsigned char typ; char *nm;
			uint32_t nl, rl, z;
			memcpy(&ino,hb+off,8); memcpy(&doff,hb+off+8,8);
			memcpy(&hrl,hb+off+16,2); typ=hb[off+18]; nm=hb+off+19;
			nl=strlen(nm); rl=(13u+nl+1+7u)&~7u;
			if(out+rl>cnt){		/* push unconsumed entries back to the kernel */
				lseek(fd, resume>=0?(off_t)resume:before, SEEK_SET);
				if(out==0) e=EINVAL;
				break; }
			w32(gbuf+out+0,(uint32_t)ino); w32(gbuf+out+4,(uint32_t)(ino>>32));
			w16(gbuf+out+8,(uint16_t)rl); w16(gbuf+out+10,(uint16_t)nl);
			wb(gbuf+out+12,typ);
			guest_write(gbuf+out+13, nm, nl+1);
			for(z=out+13+nl+1; z<out+rl; z++) wb(gbuf+z,0);
			out+=rl; resume=doff; off+=hrl;
		}
		rv=out; break; }
	case 449: {	/* __wait450(pid, status, options, rusage) */
		int pid, opts, st; uint32_t stp, rup; pid_t r;
		if(!Knetbsd){ e=EINVAL; break; }
		pid=(int)sysarg(argbase,0); stp=sysarg(argbase,1);
		opts=(int)sysarg(argbase,2)&(WNOHANG|WUNTRACED); rup=sysarg(argbase,3);
		if(Gptrace){ int rp,rc=pt_wait(pid,&st,opts,&rp);
			if(rc==-1){ e=EINTR; break; } if(rc==-2){ e=ECHILD; break; }
			if(rc==1){ if(stp) w32(stp, rp? wait_status_42(st):0);
				if(rup){ char z[80]; memset(z,0,sizeof z); guest_write(rup,z,sizeof z); }
				rv=rp; break; } }
		r=blk_waitpid(pid,&st,opts);
		if(r<0){ e=errno; break; }
		if(stp) w32(stp, r? wait_status_42(st):0);
		if(rup){ char z[80]; memset(z,0,sizeof z); guest_write(rup,z,sizeof z); }  /* rusage50: 2 tv + 14 longs */
		rv=r; break; }
	case 293: {	/* __sigprocmask14(how, set, oset) -- sigset_t = 4 words, we use word 0 */
		int how; uint32_t us, uo, old=Gsigmask;
		if(!Knetbsd){ e=EINVAL; break; }
		how=(int)sysarg(argbase,0); us=sysarg(argbase,1); uo=sysarg(argbase,2);
		if(uo){ w32(uo,old); w32(uo+4,0); w32(uo+8,0); w32(uo+12,0); }
		if(us){ uint32_t m=r32(us);
			if(how==1) Gsigmask|=m;			/* SIG_BLOCK */
			else if(how==2) Gsigmask&=~m;		/* SIG_UNBLOCK */
			else if(how==3) Gsigmask=m;		/* SIG_SETMASK */
			else { e=EINVAL; break; }
			Gsigmask &= ~(sigbit(9)|sigbit(17)); }	/* KILL/STOP unblockable */
		sync_tty_sigs();		/* a (un)blocked tty stop signal flips host disposition */
		SigRaised=1;
		rv=0; break; }
	case 294: {	/* __sigsuspend14(set) -- like sigpause with the new sigset */
		uint32_t sp=sysarg(argbase,0);
		if(!Knetbsd){ e=EINVAL; break; }
		sig_suspend(sp? r32(sp):0); SigRaised=1; e=EINTR; break; }
	case 340: {	/* __sigaction_sigtramp(sig, nsa, osa, tramp, vers)
			 * struct sigaction: handler@0, sigset_t mask@4 (16 bytes), flags@20.
			 * A vers-3 trampoline (libc __sigtramp_siginfo_3, the only vers
			 * NetBSD 10/vax libc registers) switches delivery to the NATIVE
			 * siginfo/ucontext frame; otherwise the synthetic path serves. */
		int s; uint32_t nsa, osa, tramp, vers;
		if(!Knetbsd){ e=EINVAL; break; }
		s=(int)sysarg(argbase,0); nsa=sysarg(argbase,1); osa=sysarg(argbase,2);
		tramp=sysarg(argbase,3); vers=sysarg(argbase,4);
		if(s<1||s>31){ e=EINVAL; break; }
		if(osa){ w32(osa+0,Gsig[s]); w32(osa+4,Gsig_mask[s]);
			 w32(osa+8,0); w32(osa+12,0); w32(osa+16,0); w32(osa+20,Gsig_flags[s]); }
		if(nsa){ Gsig[s]=r32(nsa+0); Gsig_mask[s]=r32(nsa+4); Gsig_reliable[s]=1;
			Gsig_flags[s]=r32(nsa+20);	/* sa_flags: RESTART/RESETHAND/NODEFER */
			Gsig_onstack[s]=(Gsig_flags[s]&1);	/* SA_ONSTACK */
			NbTramp[s] = (vers==3 && Gsig[s]>1) ? tramp : 0;
			sync_sigign(s); }
		if(TraceSys) fprintf(stderr," [sig %d h=0x%08x fl=0x%x tramp=0x%08x v%u]",
			s, nsa?Gsig[s]:0xffffffffu, nsa?Gsig_flags[s]:0, tramp, vers);
		rv=0; break; }
	case 308: {	/* setcontext(ucp) -- the return half of native delivery: the
			 * trampoline re-enters the kernel here after the handler, and
			 * the whole CPU/mask/sigstack state comes from guest memory. */
		uint32_t ucp=sysarg(argbase,0), fl; int k;
		if(!Knetbsd){ e=EINVAL; break; }
		if(!ucp){ e=EINVAL; break; }
		fl=r32(ucp+0);
		if(fl&0x04){					/* _UC_CPU */
			for(k=0;k<12;k++) R[k]=r32(ucp+36+4*k);
			R[AP]=r32(ucp+36+48); R[FP]=r32(ucp+36+52);
			R[SP]=r32(ucp+36+56); R[PC]=r32(ucp+36+60);
			unpack_ps(r32(ucp+36+64));
		}
		if(fl&0x01) Gsigmask = r32(ucp+8) & ~(sigbit(9)|sigbit(17));	/* _UC_SIGMASK */
		if(fl&0x00010000) Gonstack=1;			/* _UC_SETSTACK */
		if(fl&0x00020000) Gonstack=0;			/* _UC_CLRSTACK */
		SigRaised=1;			/* mask change may free a pending signal */
		if(TraceSys) fprintf(stderr," -> setcontext pc=0x%08x\n",R[PC]);
		return; }			/* context fully replaced -- no syscall_ret */
	case 307: {	/* getcontext(ucp) -- resuming the stored context re-returns
			 * from getcontext with r0=0 (stored, not live) */
		uint32_t ucp=sysarg(argbase,0); int k;
		if(!Knetbsd){ e=EINVAL; break; }
		w32(ucp+0, 0x01|0x02|0x04);	/* _UC_SIGMASK|_UC_STACK|_UC_CPU */
		w32(ucp+4, 0);
		w32(ucp+8, Gsigmask); w32(ucp+12,0); w32(ucp+16,0); w32(ucp+20,0);
		w32(ucp+24,0); w32(ucp+28,0); w32(ucp+32, AltSp?0:4);	/* SS_DISABLE */
		w32(ucp+36+0, 0);				/* r0: success on resume */
		for(k=1;k<12;k++) w32(ucp+36+4*k, R[k]);
		w32(ucp+36+48, R[AP]); w32(ucp+36+52, R[FP]);
		w32(ucp+36+56, R[SP]); w32(ucp+36+60, R[PC]);
		w32(ucp+36+64, pack_ps());
		rv=0; break; }
	case 453: {	/* pipe2(fildes[2], flags) -- NetBSD O_NONBLOCK=4, O_CLOEXEC=0x400000 */
		int hf=0, fds[2]; uint32_t gp, gfl;
		if(!Knetbsd){ e=EINVAL; break; }
		gp=sysarg(argbase,0); gfl=sysarg(argbase,1);
		if(gfl&4) hf|=O_NONBLOCK;
		if(gfl&0x400000) hf|=O_CLOEXEC;
		if(pipe2(fds,hf)<0){ e=errno; break; }
		w32(gp,fds[0]); w32(gp+4,fds[1]); rv=0; break; }
	case 209: {	/* poll(fds, nfds, timeout) -- struct pollfd and event bits match */
		uint32_t gp=sysarg(argbase,0), nf=sysarg(argbase,1), i;
		int tmo=(int)(int32_t)sysarg(argbase,2); struct pollfd *pf;
		if(!Knetbsd){ e=EINVAL; break; }
		if(nf>256){ e=EINVAL; break; }
		pf=malloc(nf*sizeof *pf);
		for(i=0;i<nf;i++){ pf[i].fd=(int32_t)r32(gp+i*8); pf[i].events=r16(gp+i*8+4); pf[i].revents=0; }
		gil_block_enter();		/* drop the GIL so siblings run while we block */
		rv=poll(pf,nf,tmo); if(rv<0)e=errno;
		gil_block_leave();
		if(rv>=0) for(i=0;i<nf;i++) w16(gp+i*8+6, pf[i].revents);
		free(pf); break; }
	case 25:	/* geteuid [NetBSD] */
		if(!Knetbsd){ e=EINVAL; break; } rv=Guid; break;
	case 181:	/* setgid  -- accept (single-user sandbox) */
	case 182:	/* setegid -- accept */
	case 183:	/* seteuid -- accept */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 194: {	/* getrlimit(res, rlp) -- NetBSD rlim_t is 64-bit: 2 x u64.
			 * Resource-specific for the ones libc/libpthread actually read:
			 * RLIMIT_STACK(3) must be a sane FINITE size or libpthread's
			 * main-thread stack sizing rejects it ("Stacksize limit too
			 * low"); RLIMIT_NOFILE(8) bounds fd scans.  Others: infinity. */
		int res=(int)sysarg(argbase,0); uint32_t rlp=sysarg(argbase,1);
		uint32_t cl=0xffffffff, ch=0x7fffffff, ml=0xffffffff, mh=0x7fffffff;
		if(!Knetbsd){ e=EINVAL; break; }
		if(res==3){ cl=8u<<20; ch=0; ml=64u<<20; mh=0; }		/* stack 8M/64M */
		else if(res==8){ cl=1024; ch=0; ml=1024; mh=0; }		/* NOFILE */
		if(rlp){ w32(rlp+0,cl); w32(rlp+4,ch); w32(rlp+8,ml); w32(rlp+12,mh); }
		rv=0; break; }
	case 195:	/* setrlimit -- accept */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 485: {	/* __fstatvfs190(fd, buf, flags) -- opendir() gates on this
			 * (MNT_UNION / NFS detection); real host data, presented as ffs */
		uint32_t bp=sysarg(argbase,1);
		if(!Knetbsd){ e=EINVAL; break; }
		if(bp) e=put_guest_statvfs(bp, 0, (int)sysarg(argbase,0));
		break; }
	case 484: {	/* __statvfs190(path, buf, flags) */
		uint32_t bp=sysarg(argbase,1);
		if(!Knetbsd){ e=EINVAL; break; }
		if(bp) e=put_guest_statvfs(bp, hostpath(sysarg(argbase,0)), -1);
		break; }
	case 483: {	/* __getvfsstat90(buf, bufsize, flags) -> number of mounts.
			 * The guest sees exactly one mounted filesystem: its root. */
		uint32_t bp=sysarg(argbase,0), bs=sysarg(argbase,1);
		if(!Knetbsd){ e=EINVAL; break; }
		if(!bp){ rv=1; break; }			/* NULL: just the count */
		if(bs<NB_STATVFS_SZ){ rv=0; break; }	/* no room for any entry */
		e=put_guest_statvfs(bp, Root?Root:"/", -1);
		if(!e) rv=1; break; }
	case 199: {	/* lseek(fd, pad, off_t offset, whence) -- NetBSD 64-bit off_t;
			 * returns the new offset in r0(lo)/r1(hi) */
		int fd, wh; int64_t off; off_t r;
		if(!Knetbsd){ e=EINVAL; break; }
		fd=(int)sysarg(argbase,0);
		off=(int64_t)(((uint64_t)sysarg(argbase,3)<<32)|sysarg(argbase,2));
		wh=(int)sysarg(argbase,4);
		r=lseek(fd,(off_t)off,wh);
		if(r<0){ e=errno; break; }
		rv=(uint32_t)r; rv2=(uint32_t)((uint64_t)r>>32); break; }
	case 274:	/* lchmod(path, mode) -- Linux has no lchmod; chmod unless symlink */
		if(!Knetbsd){ e=EINVAL; break; }
		{ struct stat lst; char *p=hostpath_nf(sysarg(argbase,0));
		  if(lstat(p,&lst)==0 && S_ISLNK(lst.st_mode)) { rv=0; break; }	/* modes on symlinks: no-op */
		  if(chmod(p,sysarg(argbase,1)&07777)<0) e=errno; }
		break;
	case 275:	/* lchown(path, uid, gid) */
		if(!Knetbsd){ e=EINVAL; break; }
		if(lchown(hostpath_nf(sysarg(argbase,0)),(uid_t)sysarg(argbase,1),(gid_t)sysarg(argbase,2))<0) e=errno;
		break;
	case 423:	/* __futimes50(fd, tv[2]) -- timeval50 {time_t64, usec32} = 12 bytes */
	case 424: {	/* __lutimes50(path, tv[2]) */
		uint32_t tp=sysarg(argbase,1); struct timeval tv[2], *tvp=0;
		if(!Knetbsd){ e=EINVAL; break; }
		if(tp){ tv[0].tv_sec=(int32_t)r32(tp+0);  tv[0].tv_usec=(int32_t)r32(tp+8);
			tv[1].tv_sec=(int32_t)r32(tp+12); tv[1].tv_usec=(int32_t)r32(tp+20); tvp=tv; }
		if(code==423){ if(futimes((int)sysarg(argbase,0),tvp)<0) e=errno; }
		else { if(lutimes(hostpath_nf(sysarg(argbase,0)),tvp)<0) e=errno; }
		break; }
	case 420: {	/* __utimes50(path, tv[2]) */
		uint32_t tp=sysarg(argbase,1); struct timeval tv[2], *tvp=0;
		if(!Knetbsd){ e=EINVAL; break; }
		if(tp){ tv[0].tv_sec=(int32_t)r32(tp+0);  tv[0].tv_usec=(int32_t)r32(tp+8);
			tv[1].tv_sec=(int32_t)r32(tp+12); tv[1].tv_usec=(int32_t)r32(tp+20); tvp=tv; }
		if(utimes(hostpath(sysarg(argbase,0)),tvp)<0) e=errno; break; }
	case 173: {	/* pread(fd, buf, nbyte, pad, off_t off) -- db(3) reads pwd.db this way */
		uint32_t gb=sysarg(argbase,1), n=sysarg(argbase,2); char *t; long got; off_t off;
		if(!Knetbsd){ e=EINVAL; break; }
		off=(off_t)(((uint64_t)sysarg(argbase,5)<<32)|sysarg(argbase,4));
		if(n>0x100000){ e=EINVAL; break; }
		t=malloc(n); got=pread((int)sysarg(argbase,0),t,n,off);
		if(got<0) e=errno; else { guest_write(gb,t,got); rv=got; }
		free(t); break; }
	case 174: {	/* pwrite(fd, buf, nbyte, pad, off_t off) */
		uint32_t gb=sysarg(argbase,1), n=sysarg(argbase,2); char *t; long got; off_t off;
		if(!Knetbsd){ e=EINVAL; break; }
		off=(off_t)(((uint64_t)sysarg(argbase,5)<<32)|sysarg(argbase,4));
		if(n>0x100000){ e=EINVAL; break; }
		t=malloc(n); guest_read(gb,t,n);
		got=pwrite((int)sysarg(argbase,0),t,n,off);
		if(got<0) e=errno; else rv=got;
		free(t); break; }
	case 191:	/* pathconf(path, name) */
	case 192:	/* fpathconf(fd, name) */
	case 499: {	/* lpathconf(path, name) -- ls -l probes _PC_ACL_EXTENDED */
		int name=(int)sysarg(argbase,1);
		if(!Knetbsd){ e=EINVAL; break; }
		switch(name){
		case 1: rv=32767; break;		/* _PC_LINK_MAX */
		case 2: rv=255; break;			/* _PC_MAX_CANON */
		case 3: rv=255; break;			/* _PC_MAX_INPUT */
		case 4: rv=255; break;			/* _PC_NAME_MAX */
		case 5: rv=1024; break;			/* _PC_PATH_MAX */
		case 6: rv=512; break;			/* _PC_PIPE_BUF */
		case 7: rv=1; break;			/* _PC_CHOWN_RESTRICTED */
		case 8: rv=1; break;			/* _PC_NO_TRUNC */
		case 9: rv=0xff; break;			/* _PC_VDISABLE */
		case 11: rv=32; break;			/* _PC_FILESIZEBITS */
		case 12: rv=1024; break;		/* _PC_SYMLINK_MAX */
		default: rv=0; break;			/* ACL_EXTENDED etc: no */
		}
		break; }
	case 445: {	/* __getrusage50(who, rusage) -- zero-filled: 2 x timeval50
			 * {time_t64, suseconds32} + 14 longs = 80 bytes */
		uint32_t rp=sysarg(argbase,1); char z[80];
		if(!Knetbsd){ e=EINVAL; break; }
		memset(z,0,sizeof z); if(rp) guest_write(rp,z,sizeof z); rv=0; break; }
	case 281: {	/* __sigaltstack14(ss, oss) -- struct {sp, size, flags};
			 * maps onto the sigstack(2) alternate-stack pointer */
		uint32_t ss=sysarg(argbase,0), oss=sysarg(argbase,1);
		if(!Knetbsd){ e=EINVAL; break; }
		if(oss){ w32(oss+0,AltSp); w32(oss+4,AltSp?0x4000:0);	/* SS_DISABLE if none */
			 w32(oss+8,AltSp?0:4); }
		if(ss){ uint32_t fl=r32(ss+8);
			if(fl&4) AltSp=0;			/* SS_DISABLE */
			else AltSp=r32(ss+0)+r32(ss+4); }	/* stack grows down: sp+size */
		rv=0; break; }
	case 343:	/* rasctl(addr, len, op) -- restartable atomic sequences.
			 * libc registers RAS windows to build atomic ops on CPUs
			 * without them; with one LWP per guest process, registration
			 * as a no-op preserves the semantics. */
		if(!Knetbsd){ e=EINVAL; break; } rv=0; break;
	case 394:	/* __socket30(domain, type, protocol) */
		if(!Knetbsd){ e=EINVAL; break; }
		if(!Gnet){ e=EAFNOSUPPORT; break; }
		rv=socket(sysarg(argbase,0),sysarg(argbase,1),sysarg(argbase,2)); if(rv<0)e=errno; break;
	case 296: {	/* __getcwd(buf, len) */
		char hc[1024]; uint32_t gb, gl, l;
		if(!Knetbsd){ e=EINVAL; break; }
		gb=sysarg(argbase,0); gl=sysarg(argbase,1);
		if(!getcwd(hc,sizeof hc)){ e=errno; break; }
		if(Root && strncmp(hc,Root,strlen(Root))==0){	/* present the guest view */
			char *p=hc+strlen(Root);
			memmove(hc, *p?p:"/", strlen(*p?p:"/")+1); }
		l=strlen(hc)+1; if(l>gl){ e=ERANGE; break; }
		guest_write(gb,hc,l); rv=0; break; }
	default:
		fprintf(stderr, "apsim: syscall %u unimplemented -> EINVAL (pc=0x%08x)\n", code, R[PC]);
		e=EINVAL; break;		/* real kernel fails unused/unknown numbers */
	}
	/* ERESTART: a blocking call came back EINTR, but the guest may only see
	 * that error if a handler installed with interrupt semantics is about to
	 * run.  Otherwise -- handler with SA_RESTART (the 4.2 sigvec default), a
	 * job-control stop, an ignored signal, or a host signal with no guest
	 * mapping at all -- the interruption must be invisible: back the PC up to
	 * the chmk so the call re-issues once the boundary action is done.  The
	 * registers a re-issue depends on (r0/r1 for wait3, the CC bits selecting
	 * it) are untouched here and are saved/restored around any handler.
	 * select/poll/pause/sigsuspend are never restarted (any handler => EINTR),
	 * per the historical BSD behaviour Linux still documents in signal(7);
	 * for stop/ignore they restart too, which for pause/sigsuspend just
	 * re-enters the wait -- exactly POSIX's "stops do not wake it". */
	if(e==EINTR){
		int s, handler=0, interrupts=0;
		int never = (code==93 || code==417 || code==209 || code==29 || code==111
			  || code==294 || code==435 || code==501);
		for(s=1;s<32;s++){
			if((!Pending[s] && !Cur->tpending[s]) || (Gsigmask & sigbit(s))) continue;
			if(Gsig[s]>1){ handler=1; if(!(Gsig_flags[s]&2)) interrupts=1; }
		}
		if(!handler || !(never || interrupts)){
			R[PC]=ChmkPC;
			if(TraceSys) fprintf(stderr," -> restart\n");
			return;
		}
	}
	syscall_ret((uint32_t)rv,(uint32_t)rv2,e);
	if(TraceSys) fprintf(stderr, e?" -> err %d\n":" -> %ld\n", e, rv);
}

/* ---- calls / callg / ret ---------------------------------------------- *
 * VAX procedure call: push args (calls) or point at arg list (callg), build
 * a call frame [saved PSW+mask+regs+ap+fp+pc], set ap/fp, enter at
 * entry+2 (past the 2-byte register save mask). */
static void do_call(uint32_t dest, uint32_t arglist, int is_calls, uint32_t argcount)
{
	uint16_t mask = r16(dest);
	uint32_t sp = R[SP], i;
	int spa = sp & 3;		/* stack-alignment bytes, recorded in frame */
	sp &= ~3u;
	/* push saved registers r11..r0 per mask: r11 highest address, r0 the
	 * lowest, so a ret restoring r0..r11 from low to high matches */
	for(i=12;i-- > 0;)
		if(mask & (1u<<i)){ sp-=4; w32(sp,R[i]); }
	sp-=4; w32(sp,R[PC]);		/* saved PC (return addr) */
	sp-=4; w32(sp,R[FP]);		/* saved FP */
	sp-=4; w32(sp,R[AP]);		/* saved AP */
	/* frame longword: SPA<31:30> | S<29> | mask<27:16> | saved PSW<15:0> */
	sp-=4; w32(sp, ((uint32_t)spa<<30) | ((uint32_t)(is_calls?1:0)<<29)
		       | ((uint32_t)(mask&0xfff)<<16));
	sp-=4; w32(sp,0);		/* condition-handler longword (0) */
	R[FP]=sp;			/* fp points at the condition-handler word */
	R[AP]=arglist;
	R[SP]=sp;
	CC_N=CC_Z=CC_V=CC_C=0;		/* entry mask would set trap-enables; cc cleared */
	R[PC]=dest+2;			/* enter past the 2-byte register-save mask */
	(void)argcount;
}

static void do_ret(void)
{
	uint32_t sp=R[FP];
	uint32_t frameword;
	uint16_t mask; int spa, s; uint32_t i;
	sp+=4;				/* skip condition-handler longword */
	frameword=r32(sp); sp+=4;
	mask=(frameword>>16)&0x0fff; spa=(frameword>>30)&3; s=(frameword>>29)&1;
	R[AP]=r32(sp); sp+=4;
	R[FP]=r32(sp); sp+=4;
	R[PC]=r32(sp); sp+=4;
	for(i=0;i<12;i++)
		if(mask&(1u<<i)){ R[i]=r32(sp); sp+=4; }
	sp += spa;			/* undo calls' longword alignment */
	if(s){				/* calls: remove the arg count word + args */
		uint32_t n = r32(sp) & 0xff;
		sp += 4 + 4*n;
	}
	R[SP]=sp;
}

/* ---- helpers for setting integer condition codes ---------------------- */
static void setNZ(int32_t v){ CC_N=v<0; CC_Z=v==0; }

/* sign-extend by type width to 64 for overflow checks */
static int64_t sext64(uint32_t v,int type)
{
	if(type==TYPB) return (int8_t)v;
	if(type==TYPW) return (int16_t)v;
	return (int32_t)v;
}
static uint32_t maskby(uint32_t v,int type)
{
	if(type==TYPB) return v&0xff;
	if(type==TYPW) return v&0xffff;
	return v;
}

/* ---- packed decimal + editpc (4.1 printf %d/%e/%f go through these) ----- *
 * A packed decimal string of `len' digits occupies len/2+1 bytes: two
 * digits per byte, most-significant digit in the low nibble of the first
 * byte, and the sign in the low nibble of the last byte (0xC/0xA/0xE/0xF
 * positive, 0xB/0xD negative). */
static int packed_digit(uint32_t addr, int len, int i /*0=MS*/)
{
	int nbytes=len/2+1, d=len-1-i, ni=d+1, bi=nbytes-1-ni/2, b=rb(addr+bi);
	return (ni&1)? (b>>4)&0xf : b&0xf;
}
static int packed_sign_neg(uint32_t addr, int len)
{
	int s=rb(addr+len/2)&0xf; return (s==0x0b||s==0x0d);
}
/* read a packed-decimal string as a signed 64-bit integer (values wider than
 * ~18 digits overflow -- rare; the same practical limit as cvtlp above). */
static int64_t packed_to_i64(uint32_t addr, int len)
{
	int64_t v=0; int k;
	for(k=0;k<len;k++) v=v*10+packed_digit(addr,len,k);
	return packed_sign_neg(addr,len) ? -v : v;
}
/* val is 64-bit so the intermediate 17-digit packed values the float path
 * builds (e.g. 1.5e16) don't overflow; the real cvtlp instruction still
 * passes a 32-bit longword, which promotes cleanly. */
static void cvtlp(int64_t val, int len, uint32_t dst)
{
	int nbytes=len/2+1, i, neg=val<0;
	uint64_t a = neg? (uint64_t)(-val) : (uint64_t)val;
	for(i=0;i<nbytes;i++) wb(dst+i,0);
	wb(dst+nbytes-1, neg?0x0d:0x0c);		/* sign nibble */
	for(i=0;i<len;i++){				/* i=0 => least significant */
		int ni=i+1, bi=nbytes-1-ni/2, dig=a%10; a/=10;
		unsigned char b=rb(dst+bi);
		wb(dst+bi, (ni&1)? (b&0x0f)|(dig<<4) : (b&0xf0)|dig);
	}
	/* CC after cvtlp: N=neg&&nonzero, Z=zero, V=digits lost (a!=0) */
	CC_N = neg && (val!=0); CC_Z = (val==0); CC_V = (a!=0); CC_C=0;
}
static void editpc(int len, uint32_t src, uint32_t patt, uint32_t dst)
{
	int neg = packed_sign_neg(src,len);
	int signif=0, srci=0, zero=1, k;
	unsigned char fill=0x20, plus=0x20, minus='-', signch;
	uint32_t dp=dst; int b;
	for(k=0;k<len;k++) if(packed_digit(src,len,k)) zero=0;
	signch = neg?minus:plus;
	for(;;){
		b=rb(patt++);
		if(b==0x00) break;			/* EO$END */
		if(b==0x01){ if(!signif){ wb(dp++,signch); signif=1; } continue; }/* END_FLOAT */
		if(b==0x02){ signif=0; continue; }	/* CLEAR_SIGNIF */
		if(b==0x03){ signif=1; continue; }	/* SET_SIGNIF */
		if(b==0x04){ wb(dp++,signch); continue; }/* STORE_SIGN */
		if(b==0x40){ fill=rb(patt++); continue; }		/* LOAD_FILL */
		if(b==0x41){ signch=rb(patt++); continue; }		/* LOAD_SIGN */
		if(b==0x42){ int c=rb(patt++); plus=c; if(!neg)signch=c; continue; }/* LOAD_PLUS */
		if(b==0x43){ int c=rb(patt++); minus=c; if(neg)signch=c; continue; }/* LOAD_MINUS */
		if(b==0x44){ int c=rb(patt++); wb(dp++, signif?c:fill); continue; }/* INSERT */
		if(b==0x45){ (void)rb(patt++); continue; }		/* BLANK_ZERO (approx) */
		if((b&0xf0)==0x80){ int n=b&0xf; while(n--) wb(dp++,fill); continue; }/* FILL */
		if((b&0xf0)==0x90){ int n=b&0xf; while(n-- && srci<len){	/* MOVE */
			int dig=packed_digit(src,len,srci++); if(dig) signif=1;
			wb(dp++, signif? '0'+dig : fill); } continue; }
		if((b&0xf0)==0xa0){ int n=b&0xf; while(n-- && srci<len){	/* FLOAT */
			int dig=packed_digit(src,len,srci++);
			if(dig && !signif){ wb(dp++,signch); signif=1; }
			wb(dp++, signif? '0'+dig : fill); } continue; }
		/* unknown operator: stop defensively */
		break;
	}
	R[0]=0; R[1]=src; R[2]=0; R[3]=patt; R[4]=0; R[5]=dp;
	CC_N = neg && !zero; CC_Z = zero; CC_V = 0; CC_C = signif;
}

/* the main execution loop lives in exec(); FP ops are dispatched here.
 * Returns 1 if the opcode was a recognized/handled FP instruction. */
static int fp_dispatch(int op, struct opnd *ops, int type);

#include "apsim_exec.h"

/* ---- FP11 floating point ----------------------------------------------- *
 * VAX F/D formats: sign, 8-bit excess-128 exponent, hidden-1 fraction,
 * stored word-swapped.  The normalized fraction is in [0.5,1) -- the hidden
 * bit has weight 1/2 -- so a stored (sign,exp,frac) denotes
 *   (1 + frac/2^fbits) * 2^(exp-129)
 * (the -129, not -128, is the /2 for the hidden bit being the half place;
 * getting this wrong made every constant read 2x too large). */
/* (The former host-`double` VAX-float converters lived here.  All FP is now
 * done bit-exactly in software via cross/vaxfp.h -- no host float/double is
 * used anywhere in the instruction emulation, so results are identical on
 * every host.) */
/* ---- bit-exact (softfloat) helpers: unpack raw operand, store Vfp, set CC --
 * The host-double path above is 3 mantissa bits short of VAX D and does not
 * reproduce real-VAX results; these use vaxfp.h so add/sub/mul/div/cmp/mov/mneg
 * and F<->D/int converts are bit-for-bit correct (verified: apsim then rebuilds
 * the genuine libnm.a byte-for-byte). */
static Vfp vfp_op(struct opnd *o, int isd)
{ return isd ? vfp_unpack_d(o->val,o->val2) : vfp_unpack_f(o->val); }
static void vfp_setcc(Vfp v)
{ CC_N = (v.cls==VFP_NORM && v.sign); CC_Z = (v.cls==VFP_ZERO); CC_V=0; CC_C=0; }
static int vfp_store(struct opnd *o, Vfp v, int isd)
{
	if(isd){ uint32_t lo,hi; vfp_pack_d(v,&lo,&hi); store_opnd_q(o,lo,hi); }
	else store_opnd(o, TYPF, vfp_pack_f(v));
	vfp_setcc(v); return 1;
}
/* G_floating (0xFD escape, 8 bytes): reuses Vfp/vaxfp; opcode low byte mirrors
 * the F range (addg2=0x40 like addf2, movg=0x50 like movf).  H_floating uses
 * the 128-bit Hfp path over the 16-byte (val..val4) operand descriptor. */
static Vfp vfp_op_g(struct opnd *o){ return vfp_unpack_g(o->val, o->val2); }
static int vfp_store_g(struct opnd *o, Vfp v)
{ uint32_t lo,hi; vfp_pack_g(v,&lo,&hi); store_opnd_q(o,lo,hi); vfp_setcc(v); return 1; }
static Hfp hfp_op(struct opnd *o){ return hfp_unpack(o->val,o->val2,o->val3,o->val4); }
static void hfp_setcc(Hfp v){ CC_N=(v.cls==VFP_NORM&&v.sign); CC_Z=(v.cls==VFP_ZERO); CC_V=0; CC_C=0; }
static int hfp_store(struct opnd *o, Hfp v)
{ uint32_t a,b,c,d; hfp_pack(v,&a,&b,&c,&d); store_opnd_o(o,a,b,c,d); hfp_setcc(v); return 1; }

static int fp_dispatch_gh(int op, struct opnd *ops)
{
	switch(op){
	/* ---- G arithmetic (2- & 3-operand; sub/div = ops[1] OP ops[0]) ---- */
	case 0x140: return vfp_store_g(&ops[1], vfp_add(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x141: return vfp_store_g(&ops[2], vfp_add(vfp_op_g(&ops[0]),vfp_op_g(&ops[1]),VAXFP_FBITS_G));
	case 0x142: return vfp_store_g(&ops[1], vfp_sub(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x143: return vfp_store_g(&ops[2], vfp_sub(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x144: return vfp_store_g(&ops[1], vfp_mul(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x145: return vfp_store_g(&ops[2], vfp_mul(vfp_op_g(&ops[0]),vfp_op_g(&ops[1]),VAXFP_FBITS_G));
	case 0x146: return vfp_store_g(&ops[1], vfp_div(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x147: return vfp_store_g(&ops[2], vfp_div(vfp_op_g(&ops[1]),vfp_op_g(&ops[0]),VAXFP_FBITS_G));
	case 0x150: return vfp_store_g(&ops[1], vfp_op_g(&ops[0]));			/* movg  */
	case 0x152: return vfp_store_g(&ops[1], vfp_neg(vfp_op_g(&ops[0])));		/* mnegg */
	case 0x153: vfp_setcc(vfp_op_g(&ops[0])); return 1;				/* tstg  */
	case 0x151: { int c=vfp_cmp(vfp_op_g(&ops[0]),vfp_op_g(&ops[1]));		/* cmpg  */
		CC_N=c<0; CC_Z=c==0; CC_V=0; CC_C=0; return 1; }
	/* ---- G conversions ---- */
	case 0x133: return vfp_store(&ops[1], vfp_round_to(vfp_op_g(&ops[0]),VAXFP_FBITS_F), 0);	/* cvtgf */
	case 0x199: return vfp_store_g(&ops[1], vfp_unpack_f(ops[0].val));		/* cvtfg */
	case 0x14c: return vfp_store_g(&ops[1], vfp_from_long((int8_t)ops[0].val));	/* cvtbg */
	case 0x14d: return vfp_store_g(&ops[1], vfp_from_long((int16_t)ops[0].val));	/* cvtwg */
	case 0x14e: return vfp_store_g(&ops[1], vfp_from_long((int32_t)ops[0].val));	/* cvtlg */
	case 0x148: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; } /* cvtgb */
	case 0x149: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; } /* cvtgw */
	case 0x14a: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),0); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }		/* cvtgl  */
	case 0x14b: { int32_t r=vfp_to_long(vfp_op_g(&ops[0]),1); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }		/* cvtrgl */
	case 0x14f: {	/* acbg limit,add,index.m,disp -- add then compare-and-branch */
		Vfp lim=vfp_op_g(&ops[0]), add=vfp_op_g(&ops[1]), idx=vfp_op_g(&ops[2]);
		idx=vfp_add(idx,add,VAXFP_FBITS_G); vfp_store_g(&ops[2],idx);
		if(add.sign ? vfp_cmp(idx,lim)>=0 : vfp_cmp(idx,lim)<=0) R[15]=ops[3].addr;
		return 1; }
	case 0x155: {	/* polyg x, degree, tbl -> r0:r1 (Horner, like polyd) */
		Vfp x=vfp_op_g(&ops[0]), acc=vfp_zero(); int deg=ops[1].val&0xffff, k;
		uint32_t tbl=ops[2].addr, lo, hi;
		for(k=0;k<=deg;k++){
			Vfp c=vfp_unpack_g(r32(tbl+k*8), r32(tbl+k*8+4));
			acc=vfp_add(vfp_mul(acc,x,VAXFP_FBITS_G), c, VAXFP_FBITS_G);
		}
		vfp_pack_g(acc,&lo,&hi); R[0]=lo; R[1]=hi; R[2]=0; R[3]=tbl;
		vfp_setcc(acc); return 1; }
	case 0x154: {	/* emodg mulr, mulrx.rw, muld, int.wl, fract.wg */
		Vfp mulr=vfp_op_g(&ops[0]), muld=vfp_op_g(&ops[2]);
		Vfp prod=vfp_mul(mulr,muld,VAXFP_FBITS_G);	/* mulrx extension bits ignored */
		int32_t ip=vfp_to_long(prod,0);
		Vfp fp=vfp_sub(prod, vfp_from_long(ip), VAXFP_FBITS_G);
		store_opnd(&ops[3],TYPL,(uint32_t)ip); vfp_store_g(&ops[4],fp);
		return 1; }

	/* ---- H_floating (128-bit) + octaword move/clear ---- */
	case 0x160: return hfp_store(&ops[1], hfp_add(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* addh2 */
	case 0x161: return hfp_store(&ops[2], hfp_add(hfp_op(&ops[0]),hfp_op(&ops[1])));	/* addh3 */
	case 0x162: return hfp_store(&ops[1], hfp_sub(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* subh2 */
	case 0x163: return hfp_store(&ops[2], hfp_sub(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* subh3 */
	case 0x164: return hfp_store(&ops[1], hfp_mul(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* mulh2 */
	case 0x165: return hfp_store(&ops[2], hfp_mul(hfp_op(&ops[0]),hfp_op(&ops[1])));	/* mulh3 */
	case 0x166: return hfp_store(&ops[1], hfp_div(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* divh2 */
	case 0x167: return hfp_store(&ops[2], hfp_div(hfp_op(&ops[1]),hfp_op(&ops[0])));	/* divh3 */
	case 0x170: return hfp_store(&ops[1], hfp_op(&ops[0]));				/* movh  */
	case 0x172: return hfp_store(&ops[1], hfp_neg(hfp_op(&ops[0])));			/* mnegh */
	case 0x173: hfp_setcc(hfp_op(&ops[0])); return 1;				/* tsth  */
	case 0x171: { int c=hfp_cmp(hfp_op(&ops[0]),hfp_op(&ops[1]));			/* cmph  */
		CC_N=c<0; CC_Z=c==0; CC_V=0; CC_C=0; return 1; }
	case 0x17c: store_opnd_o(&ops[0],0,0,0,0); CC_N=0;CC_Z=1;CC_V=0;CC_C=0; return 1;	/* clrh/clro */
	case 0x17e: store_opnd(&ops[1],TYPL,ops[0].addr);				/* movah/movao */
		CC_N=((int32_t)ops[0].addr<0); CC_Z=(ops[0].addr==0); CC_V=0; return 1;
	case 0x17f: R[SP]-=4; w32(R[SP],ops[0].addr);					/* pushah/pushao */
		CC_N=((int32_t)ops[0].addr<0); CC_Z=(ops[0].addr==0); CC_V=0; return 1;
	case 0x17d: {	/* movo: raw octaword (16-byte) move */
		uint32_t a=ops[0].val,b=ops[0].val2,c=ops[0].val3,d=ops[0].val4;
		store_opnd_o(&ops[1],a,b,c,d);
		CC_N=((int32_t)d<0); CC_Z=(!a&&!b&&!c&&!d); CC_V=0;CC_C=0; return 1; }
	case 0x16c: return hfp_store(&ops[1], hfp_from_long((int8_t)ops[0].val));	/* cvtbh */
	case 0x16d: return hfp_store(&ops[1], hfp_from_long((int16_t)ops[0].val));	/* cvtwh */
	case 0x16e: return hfp_store(&ops[1], hfp_from_long((int32_t)ops[0].val));	/* cvtlh */
	case 0x168: { int32_t r=hfp_to_long(hfp_op(&ops[0]),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; }	/* cvthb */
	case 0x169: { int32_t r=hfp_to_long(hfp_op(&ops[0]),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; }	/* cvthw */
	case 0x16a: { int32_t r=hfp_to_long(hfp_op(&ops[0]),0); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }	/* cvthl  */
	case 0x16b: { int32_t r=hfp_to_long(hfp_op(&ops[0]),1); store_opnd(&ops[1],TYPL,r); setNZ(r);CC_V=0;CC_C=0; return 1; }	/* cvtrhl */
	case 0x198: return hfp_store(&ops[1], vfp_to_hfp(vfp_unpack_f(ops[0].val)));			/* cvtfh */
	case 0x132: return hfp_store(&ops[1], vfp_to_hfp(vfp_unpack_d(ops[0].val,ops[0].val2)));		/* cvtdh */
	case 0x156: return hfp_store(&ops[1], vfp_to_hfp(vfp_unpack_g(ops[0].val,ops[0].val2)));		/* cvtgh */
	case 0x1f6: return vfp_store(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])),VAXFP_FBITS_F), 0);	/* cvthf */
	case 0x1f7: return vfp_store(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])),VAXFP_FBITS_D), 1);	/* cvthd */
	case 0x176: return vfp_store_g(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])),VAXFP_FBITS_G));	/* cvthg */
	case 0x16f: {	/* acbh limit,add,index.m,disp */
		Hfp lim=hfp_op(&ops[0]), add=hfp_op(&ops[1]), idx=hfp_op(&ops[2]);
		idx=hfp_add(idx,add); hfp_store(&ops[2],idx);
		if(add.sign ? hfp_cmp(idx,lim)>=0 : hfp_cmp(idx,lim)<=0) R[15]=ops[3].addr;
		return 1; }
	case 0x175: {	/* polyh x, degree, tbl -> r0:r3 */
		Hfp x=hfp_op(&ops[0]), acc=hfp_zero(); int deg=ops[1].val&0xffff, k;
		uint32_t tbl=ops[2].addr, a,b,c,d;
		for(k=0;k<=deg;k++){ Hfp cf=hfp_unpack(r32(tbl+k*16),r32(tbl+k*16+4),r32(tbl+k*16+8),r32(tbl+k*16+12));
			acc=hfp_add(hfp_mul(acc,x),cf); }
		hfp_pack(acc,&a,&b,&c,&d); R[0]=a;R[1]=b;R[2]=c;R[3]=d; R[4]=0;R[5]=tbl; hfp_setcc(acc); return 1; }
	case 0x174: {	/* emodh mulr,mulrx.rw,muld,int.wl,fract.wh */
		Hfp mulr=hfp_op(&ops[0]), muld=hfp_op(&ops[2]), prod=hfp_mul(mulr,muld);
		int32_t ip=hfp_to_long(prod,0); Hfp fp=hfp_sub(prod,hfp_from_long(ip));
		store_opnd(&ops[3],TYPL,(uint32_t)ip); hfp_store(&ops[4],fp); return 1; }
	}
	return 0;
}

/* ---- VAX Vector Architecture (VAX 6000-400 / 9000) -------------------------
 * 16 vector registers V0-V15, each 64 elements x 64 bits; VLR (7-bit length),
 * VMR (64-bit mask, one bit per element), VCR (7-bit count).  All ops ride the
 * 0xFD escape (opcode 0x1xx; see as/instrs.esc).  The Va/Vb/Vc register numbers
 * and the mask/exception flags are packed into a 16-bit VECTOR CONTROL WORD --
 * a normal read operand (ops[0]): <15>MOE <14>MTF <13>MI/EXC <12>0 <11:8>Va
 * <7:4>Vb <3:0>Vc.  Semantics per the VSI VAX MACRO & Instruction Set Ref, Ch10:
 * VV = Va OP Vb -> Vc; VS = scalar OP Vb -> Vc; masked so only elements i<VLR
 * with VMR<i> matching MTF (when MOE=1) are written.  Float uses vaxfp softfloat.
 */
static uint64_t Vreg[16][64];	/* [register][element] */
static int Vlr = 0;		/* vector length register (0..64) */
static uint64_t Vmr = 0;	/* vector mask register (bit i = element i) */
static int Vcr = 0;		/* vector count register */

static Vfp vec_unpack(uint64_t e, int dt)	/* dt: 1=G,2=F,3=D */
{
	if(dt==2) return vfp_unpack_f((uint32_t)e);
	if(dt==1) return vfp_unpack_g((uint32_t)e, (uint32_t)(e>>32));
	return vfp_unpack_d((uint32_t)e, (uint32_t)(e>>32));
}
static uint64_t vec_pack(Vfp v, int dt)
{
	uint32_t lo,hi;
	if(dt==2) return vfp_pack_f(v);
	if(dt==1) vfp_pack_g(v,&lo,&hi); else vfp_pack_d(v,&lo,&hi);
	return (uint64_t)lo | ((uint64_t)hi<<32);
}
static int vec_fbits(int dt){ return dt==2?VAXFP_FBITS_F : dt==1?VAXFP_FBITS_G : VAXFP_FBITS_D; }

static int vec_dispatch(int op, struct opnd *ops)
{
	int byte = op & 0xff, i;

	/* ---- processor-register moves + sync (no control word) ----
	 * MTVP/MFVP regnum codes are an apsim convention (0=VLR,1=VMRLO,2=VMRHI,
	 * 3=VCR); the real VMS codes live in a manual figure and only matter for
	 * running genuine VMS vector binaries, which is out of scope. */
	if(byte==0xa9){	/* mtvp regnum.rw, src.rl */
		int reg=ops[0].val&0xffff; uint32_t v=ops[1].val;
		switch(reg){
		case 0: Vlr = v>64?64:(int)(v&0x7f); break;
		case 1: Vmr = (Vmr & ~0xffffffffULL) | v; break;
		case 2: Vmr = (Vmr & 0xffffffffULL) | ((uint64_t)v<<32); break;
		case 3: Vcr = v & 0x7f; break;
		}
		return 1; }
	if(byte==0x31){	/* mfvp regnum.rw, dst.wl */
		int reg=ops[0].val&0xffff; uint32_t v=0;
		switch(reg){
		case 0: v=Vlr; break; case 1: v=(uint32_t)Vmr; break;
		case 2: v=(uint32_t)(Vmr>>32); break; case 3: v=Vcr; break;
		}
		store_opnd(&ops[1],TYPL,v); return 1; }
	if(byte==0xa8) return 1;	/* vsync: single-threaded, in-order sim -> no-op */

	/* everything else: ops[0] = 16-bit vector control word */
	{
	int cw = ops[0].val & 0xffff;
	int Vc=cw&0xf, Vb=(cw>>4)&0xf, Va=(cw>>8)&0xf;
	int moe=(cw>>15)&1, mtf=(cw>>14)&1;
	#define VECON(i)  (!moe || (((Vmr>>(i))&1)==(unsigned)mtf))

	/* memory: strided load/store (base+ i*stride) and gather/scatter (base+Vb[i]) */
	if(byte==0x34||byte==0x36||byte==0x9c||byte==0x9e){	/* vldl/vldq/vstl/vstq */
		uint32_t base=ops[1].addr; int32_t stride=(int32_t)ops[2].val;
		int isq=(byte==0x36||byte==0x9e), isst=(byte==0x9c||byte==0x9e);
		for(i=0;i<Vlr;i++){ if(!VECON(i)) continue; uint32_t a=base+(uint32_t)(i*stride);
			if(isst){ w32(a,(uint32_t)Vreg[Vc][i]); if(isq) w32(a+4,(uint32_t)(Vreg[Vc][i]>>32)); }
			else { uint64_t e=r32(a); if(isq) e|=((uint64_t)r32(a+4)<<32); Vreg[Vc][i]=e; } }
		return 1; }
	if(byte==0x35||byte==0x37||byte==0x9d||byte==0x9f){	/* vgathl/vgathq/vscatl/vscatq */
		uint32_t base=ops[1].addr; int isq=(byte==0x37||byte==0x9f), issc=(byte==0x9d||byte==0x9f);
		for(i=0;i<Vlr;i++){ if(!VECON(i)) continue; uint32_t a=base+(uint32_t)Vreg[Vb][i];
			if(issc){ w32(a,(uint32_t)Vreg[Vc][i]); if(isq) w32(a+4,(uint32_t)(Vreg[Vc][i]>>32)); }
			else { uint64_t e=r32(a); if(isq) e|=((uint64_t)r32(a+4)<<32); Vreg[Vc][i]=e; } }
		return 1; }

	/* iota: masked-compressed index*stride vector, count -> VCR */
	if(byte==0xed){ int32_t stride=(int32_t)ops[1].val; int j=0;
		for(i=0;i<Vlr;i++) if((int)((Vmr>>i)&1)==mtf) Vreg[Vc][j++]=(uint32_t)(i*stride);
		Vcr=j; return 1; }

	/* merge: enabled elements take Va/scalar, others take Vb */
	if(byte==0xee||byte==0xef){ int vs=(byte==0xef); uint64_t sc=vs?(uint64_t)ops[1].val:0;
		for(i=0;i<Vlr;i++){ int en=((int)((Vmr>>i)&1)==mtf);
			Vreg[Vc][i]= en ? (vs?sc:Vreg[Va][i]) : Vreg[Vb][i]; }
		return 1; }

	if(byte==0xec) return 1;	/* vvcvt: convert-function codes are in a manual
					 * figure (not in the text); recognized, deferred. */

	int vs=byte&1;			/* odd opcode = vector-scalar */
	int dt=(byte>>1)&3;		/* 0=L,1=G,2=F,3=D */
	int grp=byte&0xf8;		/* operation group: 80 add,88 sub,a0 mul,a8 div,c0 cmp */
	uint64_t sc = vs ? ((dt==0||dt==2) ? (uint64_t)ops[1].val
			   : ((uint64_t)ops[1].val | ((uint64_t)ops[1].val2<<32))) : 0;

	/* compare: set VMR<i> from the relation (compare fn in cw<3:0>).  Codes
	 * 1..6 = GTR/EQL/GEQ/LSS/NEQ/LEQ (apsim convention; real codes are in a
	 * manual figure, immaterial since we encode and decode both sides). */
	if(grp==0xc0){ int fn=cw&0xf;
		for(i=0;i<Vlr;i++){ if(!VECON(i)) continue;
			uint64_t a=vs?sc:Vreg[Va][i], b=Vreg[Vb][i]; int rel,t;
			if(dt==0){ int32_t x=(int32_t)a,y=(int32_t)b; rel=x<y?-1:x>y?1:0; }
			else rel=vfp_cmp(vec_unpack(a,dt),vec_unpack(b,dt));
			switch(fn){ case 1:t=rel>0;break; case 2:t=rel==0;break; case 3:t=rel>=0;break;
				    case 4:t=rel<0;break; case 5:t=rel!=0;break; case 6:t=rel<=0;break; default:t=0; }
			if(t) Vmr|=(1ULL<<i); else Vmr&=~(1ULL<<i); }
		return 1; }

	/* arithmetic + logical/shift, element-wise under mask */
	for(i=0;i<Vlr;i++){ if(!VECON(i)) continue;
		uint64_t a=vs?sc:Vreg[Va][i], b=Vreg[Vb][i], r;
		if(dt==0 && byte>=0xc8){		/* longword logical/shift */
			uint32_t x=(uint32_t)a,y=(uint32_t)b,z;
			switch(byte&0xfe){
			case 0xc8: z=x|y; break;	/* bis */
			case 0xcc: z=y&~x; break;	/* bic: Vb AND NOT Va */
			case 0xe8: z=x^y; break;	/* xor */
			case 0xe0: z=x>>(y&31); break;	/* srl */
			case 0xe4: z=x<<(y&31); break;	/* sll */
			default: z=0; break; }
			r=(uint64_t)z | (b & 0xffffffff00000000ULL);	/* Vb<63:32> passthrough */
		} else if(dt==0){			/* longword integer add/sub/mul */
			uint32_t x=(uint32_t)a,y=(uint32_t)b,z;
			z = grp==0x80?x+y : grp==0x88?x-y : x*y;	/* add/sub/mul */
			r=(uint64_t)z;
		} else {				/* F/D/G float add/sub/mul/div */
			Vfp fa=vec_unpack(a,dt), fb=vec_unpack(b,dt), fr; int fbn=vec_fbits(dt);
			fr = grp==0x80?vfp_add(fa,fb,fbn) : grp==0x88?vfp_sub(fa,fb,fbn)
			   : grp==0xa0?vfp_mul(fa,fb,fbn) : vfp_div(fa,fb,fbn);
			r=vec_pack(fr,dt);
		}
		Vreg[Vc][i]=r;
	}
	return 1;
	#undef VECON
	}
}

static int fp_dispatch(int op, struct opnd *ops, int type)
{
	if(op & 0x100){
		int b=op&0xff;	/* vector ops share the 0xFD escape with G/H; route by byte */
		if(b==0x31||(b>=0x34&&b<=0x37)||(b>=0x80&&b<=0x8f)||(b>=0x9c&&b<=0x9f)||
		   (b>=0xa0&&b<=0xaf)||(b>=0xc0&&b<=0xef))
			return vec_dispatch(op, ops);
		return fp_dispatch_gh(op, ops);	/* 0xFD-escape G/H_floating */
	}
	switch(op){
	case 0x40: case 0x60:	/* addf2/addd2 */
	case 0x41: case 0x61:	/* addf3/addd3 */
	case 0x42: case 0x62:	/* subf2/subd2 */
	case 0x43: case 0x63:	/* subf3/subd3 */
	case 0x44: case 0x64:	/* mulf2/muld2 */
	case 0x45: case 0x65:	/* mulf3/muld3 */
	case 0x46: case 0x66:	/* divf2/divd2 */
	case 0x47: case 0x67:	/* divf3/divd3 */
	case 0x50: case 0x70:	/* movf/movd */
	case 0x51: case 0x71:	/* cmpf/cmpd */
	case 0x52: case 0x72:	/* mnegf/mnegd */
	case 0x53: case 0x73:	/* tstf/tstd */
	case 0x76:	/* cvtdf */
	case 0x56:	/* cvtfd */
		break;
	case 0x4f: case 0x6f: {	/* acbf/acbd  limit,add,index.m,disp.bw (soft) */
		int isd=(op&0x20)!=0, fb=isd?VAXFP_FBITS_D:VAXFP_FBITS_F;
		Vfp lim=vfp_op(&ops[0],isd), add=vfp_op(&ops[1],isd), idx=vfp_op(&ops[2],isd);
		idx=vfp_add(idx,add,fb); vfp_store(&ops[2],idx,isd);
		if(add.sign ? vfp_cmp(idx,lim)>=0 : vfp_cmp(idx,lim)<=0) R[15]=ops[3].addr;
		return 1; }
	case 0x4a: case 0x4b:	/* cvtfl/cvtrfl: F -> long (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_f(ops[0].val), op==0x4b);
		  store_opnd(&ops[1],TYPL,(uint32_t)r); setNZ(r);CC_V=0;CC_C=0; return 1; }
	case 0x6a: case 0x6b:	/* cvtdl/cvtrdl: D -> long (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_d(ops[0].val,ops[0].val2), op==0x6b);
		  store_opnd(&ops[1],TYPL,(uint32_t)r); setNZ(r);CC_V=0;CC_C=0; return 1; }
	case 0x4c:	/* cvtbf: byte -> F */
		return vfp_store(&ops[1], vfp_from_long((int8_t)ops[0].val), 0);
	case 0x4d:	/* cvtwf: word -> F */
		return vfp_store(&ops[1], vfp_from_long((int16_t)ops[0].val), 0);
	case 0x4e:	/* cvtlf: long -> F (bit-exact, rounds if >23 sig bits) */
		return vfp_store(&ops[1], vfp_from_long((int32_t)ops[0].val), 0);
	case 0x6c:	/* cvtbd: byte -> D */
		return vfp_store(&ops[1], vfp_from_long((int8_t)ops[0].val), 1);
	case 0x6d:	/* cvtwd: word -> D */
		return vfp_store(&ops[1], vfp_from_long((int16_t)ops[0].val), 1);
	case 0x6e:	/* cvtld: long -> D (bit-exact) */
		return vfp_store(&ops[1], vfp_from_long((int32_t)ops[0].val), 1);
	case 0x48:	/* cvtfb: F -> byte (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_f(ops[0].val),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x49:	/* cvtfw: F -> word (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_f(ops[0].val),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x68:	/* cvtdb: D -> byte (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_d(ops[0].val,ops[0].val2),0); store_opnd(&ops[1],TYPB,r&0xff); setNZ((int8_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x69:	/* cvtdw: D -> word (soft) */
		{ int32_t r=vfp_to_long(vfp_unpack_d(ops[0].val,ops[0].val2),0); store_opnd(&ops[1],TYPW,r&0xffff); setNZ((int16_t)r);CC_V=0;CC_C=0; return 1; }
	case 0x54: case 0x74: {	/* emodf/emodd: extended multiply, split int/fract (soft) */
		int isd=(op&0x20)!=0, fb=isd?VAXFP_FBITS_D:VAXFP_FBITS_F;
		Vfp mulr=vfp_op(&ops[0],isd), muld=vfp_op(&ops[2],isd);	/* mulrx (ops[1]) extension ignored */
		Vfp prod=vfp_mul(mulr,muld,fb);
		int32_t ip=vfp_to_long(prod,0);
		Vfp fp=vfp_sub(prod, vfp_from_long(ip), fb);
		store_opnd(&ops[3],TYPL,(uint32_t)ip); vfp_store(&ops[4],fp,isd);
		return 1; }
	case 0x55: case 0x75: {	/* polyf/polyd: Horner, result -> r0(:r1) (soft) */
		int isd=(op&0x20)!=0, step=isd?8:4, fb=isd?VAXFP_FBITS_D:VAXFP_FBITS_F, k;
		int degree=ops[1].val&0xffff; uint32_t tbl=ops[2].addr;
		Vfp x=vfp_op(&ops[0],isd), acc=vfp_zero();
		for(k=0;k<=degree;k++){
			Vfp c = isd ? vfp_unpack_d(r32(tbl+k*step),r32(tbl+k*step+4)) : vfp_unpack_f(r32(tbl+k*step));
			acc = vfp_add(vfp_mul(acc,x,fb), c, fb);
		}
		if(isd){ uint32_t lo,hi; vfp_pack_d(acc,&lo,&hi); R[0]=lo; R[1]=hi; }
		else R[0]=vfp_pack_f(acc);
		R[2]=0; R[3]=tbl; vfp_setcc(acc);
		return 1; }
	default: return 0;
	}
	{
		int isd = (op&0x20)!=0;
		int fb  = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F;
		/* bit-exact softfloat.  ops[].val (+val2 for D) hold the raw VAX bits. */
		switch(op){
		case 0x56:	/* cvtfd: F -> D (exact widening) */
			return vfp_store(&ops[1], vfp_round_to(vfp_unpack_f(ops[0].val),VAXFP_FBITS_D), 1);
		case 0x76:	/* cvtdf: D -> F (rounds) */
			return vfp_store(&ops[1], vfp_round_to(vfp_unpack_d(ops[0].val,ops[0].val2),VAXFP_FBITS_F), 0);
		case 0x50: case 0x70:	/* movf/movd */
			return vfp_store(&ops[1], vfp_op(&ops[0],isd), isd);
		case 0x52: case 0x72:	/* mnegf/mnegd */
			return vfp_store(&ops[1], vfp_neg(vfp_op(&ops[0],isd)), isd);
		case 0x53: case 0x73:	/* tstf/tstd */
			vfp_setcc(vfp_op(&ops[0],isd)); return 1;
		case 0x51: case 0x71: {	/* cmpf/cmpd */
			int c=vfp_cmp(vfp_op(&ops[0],isd), vfp_op(&ops[1],isd));
			CC_N=(c<0); CC_Z=(c==0); CC_V=0; CC_C=0; return 1; }
		/* 2-op: dst OP= src (dst=ops[1],src=ops[0]).  3-op: dst = src2 OP src1
		 * (src1=ops[0],src2=ops[1],dst=ops[2]); non-commutative sub/div follow
		 * the integer subl3/divl3 convention (ops[1] OP ops[0]). */
		case 0x40: case 0x60: return vfp_store(&ops[1], vfp_add(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x41: case 0x61: return vfp_store(&ops[2], vfp_add(vfp_op(&ops[0],isd),vfp_op(&ops[1],isd),fb), isd);
		case 0x42: case 0x62: return vfp_store(&ops[1], vfp_sub(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x43: case 0x63: return vfp_store(&ops[2], vfp_sub(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x44: case 0x64: return vfp_store(&ops[1], vfp_mul(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x45: case 0x65: return vfp_store(&ops[2], vfp_mul(vfp_op(&ops[0],isd),vfp_op(&ops[1],isd),fb), isd);
		case 0x46: case 0x66: return vfp_store(&ops[1], vfp_div(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		case 0x47: case 0x67: return vfp_store(&ops[2], vfp_div(vfp_op(&ops[1],isd),vfp_op(&ops[0],isd),fb), isd);
		}
	}
	(void)type;
	return 1;
}

/* ---- a.out loader ------------------------------------------------------ */
#define OMAGIC 0407
#define NMAGIC 0410
#define ZMAGIC 0413

/* Best-effort era detection: does the text invoke a 4.2-only syscall?  Every
 * V7/3BSD/4.1 syscall number is <=63; 4.2 added the higher numbers and reused
 * 38/40 (which 3BSD left unused) for stat/lstat.  Scans for `chmk $N` (opcode
 * 0xbc + short-literal or word-immediate operand). */
static int text_uses_42_syscall(const unsigned char *b, uint32_t n)
{
	uint32_t i;
	for(i=0;i+1<n;i++){
		if(b[i]!=0xbc) continue;			/* chmk */
		{ int c=b[i+1], num;
		  if(c<0x40) num=c;				/* short literal */
		  else if(c==0x8f && i+3<n) num=b[i+2]|(b[i+3]<<8);	/* word immediate */
		  else continue;
		  if(num>=64 || num==38 || num==40) return 1;	/* 4.2-only */
		}
	}
	return 0;
}

/* ---- ELF32-VAX loader (NetBSD/vax) ------------------------------------- *
 * NetBSD/vax userland is statically-linked ELF32 (EM_VAX): the same VAX ISA
 * and the same `chmk`/carry syscall ABI as the a.out lineage -- only the
 * container, the syscall numbers, and the struct layouts differ.  Map each
 * PT_LOAD at its p_vaddr (guest pages are calloc'd, so the bss tail past
 * p_filesz reads back as zero for free) and start at e_entry, which already
 * points at real code -- there is no a.out entry-mask word to skip. */
static int Knetbsd;			/* NetBSD ELF personality (set when an ELF loads) */
/* ELF facts stashed for the NetBSD process-start stack (auxv) */
static uint32_t NB_phdr_va, NB_phent, NB_phnum, NB_entry;
static uint32_t NB_mmap_next=0x40000000;	/* bump allocator for anonymous mmap */
/* NB_lwp_private is declared __thread near the LWP scheduler (per-LWP TLS). */

static uint32_t rd32le(const unsigned char *p){ return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24; }
static uint32_t rd16le(const unsigned char *p){ return p[0]|p[1]<<8; }

/* Load one ELF image's PT_LOADs at p_vaddr+base (base nonzero only for the
 * ET_DYN interpreter).  Fills *interp with a PT_INTERP path if present.
 * Returns e_entry (+base); *ptop = highest mapped VA (for the brk). */
#define RTLD_BASE 0x70000000u		/* where ld.elf_so itself is placed */
static uint32_t NB_interp_base;		/* 0 = static; else AT_BASE for rtld */
static uint32_t load_elf_obj(const char *path, uint32_t base, char *interp,
			     uint32_t *ptop, int is_main)
{
	FILE *f=fopen(path,"rb");
	unsigned char eh[52], ph[32];
	uint32_t entry, phoff, phnum, phentsize, i, top=0;
	long flen;
	if(!f) die("%s: cannot open", path);
	fseek(f,0,SEEK_END); flen=ftell(f); fseek(f,0,SEEK_SET);
	if(fread(eh,1,52,f)!=52) die("%s: short ELF header", path);
	if(eh[4]!=1 || eh[5]!=1) die("%s: not ELF32 little-endian", path);
	if(rd16le(eh+18)!=75) die("%s: not EM_VAX (e_machine=%u)", path, rd16le(eh+18));
	entry     = rd32le(eh+24);
	phoff     = rd32le(eh+28);
	phentsize = rd16le(eh+42);
	phnum     = rd16le(eh+44);
	if(is_main){ NB_entry = entry; NB_phent = phentsize; NB_phnum = phnum; NB_phdr_va = 0; }
	for(i=0;i<phnum;i++){
		uint32_t ptype, poff, pvaddr, pfilesz, pmemsz;
		fseek(f, phoff+i*phentsize, SEEK_SET);
		if(fread(ph,1,32,f)!=32) die("%s: short program header", path);
		ptype = rd32le(ph+0);
		poff    = rd32le(ph+4);
		pvaddr  = rd32le(ph+8) + base;
		pfilesz = rd32le(ph+16);
		pmemsz  = rd32le(ph+20);
		if(ptype==3 && interp){			/* PT_INTERP */
			uint32_t n=pfilesz; if(n>255) n=255;
			fseek(f, poff, SEEK_SET);
			if(fread(interp,1,n,f)!=n) die("%s: short PT_INTERP", path);
			interp[n]=0;
			continue;
		}
		if(ptype!=1) continue;			/* PT_LOAD only */
		if(pfilesz){
			unsigned char *seg;
			if(flen<0 || (uint64_t)poff+pfilesz > (uint64_t)flen)	/* must fit the file */
				die("%s: PT_LOAD off/filesz (0x%x/0x%x) exceed the %ld-byte file", path, poff, pfilesz, flen);
			seg=malloc(pfilesz); if(!seg) die("%s: out of memory loading segment", path);
			fseek(f, poff, SEEK_SET);
			if(fread(seg,1,pfilesz,f)!=pfilesz){ free(seg); die("%s: short PT_LOAD read", path); }
			guest_write(pvaddr, seg, pfilesz);
			free(seg);
		}
		if(is_main && poff<=phoff && phoff<poff+pfilesz)	/* segment holding the phdrs */
			NB_phdr_va = pvaddr + (phoff - poff);
		if(pvaddr+pmemsz>top) top=pvaddr+pmemsz;	/* bss reads as 0 (calloc'd pages) */
	}
	fclose(f);
	if(ptop) *ptop=top;
	return entry+base;
}

static uint32_t load_elf(const char *path)
{
	char interp[256]; uint32_t top=0, entry, start;
	interp[0]=0;
	entry = load_elf_obj(path, 0, interp, &top, 1);
	Brk = (top + PGMASK) & ~PGMASK;
	NB_interp_base = 0;
	start = entry;
	if(interp[0]){
		/* Dynamic: the kernel maps the interpreter too and starts THERE;
		 * ld.elf_so relocates itself, loads the DT_NEEDED libraries via
		 * open+mmap, and jumps to the main program's entry (from AT_ENTRY).
		 * The interp path is a guest path -- map it under APSIM_ROOT. */
		NB_interp_base = RTLD_BASE;
		start = load_elf_obj(hostpath_s(interp), RTLD_BASE, 0, 0, 0);
		if(Dbg||Trace) fprintf(stderr,"apsim: interp %s at 0x%08x\n", interp, RTLD_BASE);
	}
	Knetbsd=1; KernAuto=0;				/* ELF VAX == NetBSD personality */
	if(Dbg||Trace) fprintf(stderr,"apsim: loaded ELF32-VAX, entry=0x%08x brk=0x%08x\n", start, Brk);
	/* NetBSD/vax setregs starts a process at e_entry + 2: the entry symbol
	 * begins with a 2-byte procedure register-save mask.  Static crt0 pads
	 * the slot with `nop;nop` (why entering at +0 used to work) but
	 * ld.elf_so's _rtld_start has a real `.word 0` there -- 0x00 opcodes,
	 * i.e. halt -- so honoring the convention is mandatory. */
	return start+2;
}

/* Dispatch on the file's magic: ELF -> load_elf (entry is real code); a.out ->
 * load_aout (+2 to skip the entry mask word).  Returns the ready-to-run PC. */
static uint32_t load_image(const char *path)
{
	FILE *f=fopen(path,"rb"); unsigned char m[4];
	if(!f) die("%s: cannot open", path);
	if(fread(m,1,4,f)!=4){ fclose(f); die("%s: short header", path); }
	fclose(f);
	/* publish the guest program name as this host process's comm: it is
	 * where KERN_PROC2 (guest ps) reads p_comm back from, and it survives
	 * in-process guest exec, which the host argv does not reflect */
	{ const char *b=strrchr(path,'/'); prctl(PR_SET_NAME, b?b+1:path); }
	if(m[0]==0x7f && m[1]=='E' && m[2]=='L' && m[3]=='F') return load_elf(path);
	if(!ForceNetbsd) Knetbsd=0;		/* a.out is BSD unless APSIM_KERNEL=netbsd forced it */
	return load_aout(path) + 2;
}

static uint32_t load_aout(const char *path)
{
	FILE *f=fopen(path,"rb");
	uint32_t magic,text,data,bss,syms,entry,trsize,drsize;
	unsigned char hdr[32];
	uint32_t toff, va, i;
	unsigned char *buf;
	long flen;
	if(!f) die("%s: cannot open", path);
	if(fread(hdr,1,32,f)!=32) die("%s: short header", path);
	magic=hdr[0]|hdr[1]<<8|hdr[2]<<16|(uint32_t)hdr[3]<<24;
	text =hdr[4]|hdr[5]<<8|hdr[6]<<16|(uint32_t)hdr[7]<<24;
	data =hdr[8]|hdr[9]<<8|hdr[10]<<16|(uint32_t)hdr[11]<<24;
	bss  =hdr[12]|hdr[13]<<8|hdr[14]<<16|(uint32_t)hdr[15]<<24;
	syms =hdr[16]|hdr[17]<<8|hdr[18]<<16|(uint32_t)hdr[19]<<24;
	entry=hdr[20]|hdr[21]<<8|hdr[22]<<16|(uint32_t)hdr[23]<<24;
	trsize=hdr[24]|hdr[25]<<8|hdr[26]<<16|(uint32_t)hdr[27]<<24;
	drsize=hdr[28]|hdr[29]<<8|hdr[30]<<16|(uint32_t)hdr[31]<<24;
	(void)syms;(void)trsize;(void)drsize;
	if(magic!=OMAGIC && magic!=NMAGIC && magic!=ZMAGIC)
		die("%s: not a VAX a.out (magic 0%o)", path, magic);
	toff = (magic==ZMAGIC)?1024:32;
	fseek(f,0,SEEK_END); flen=ftell(f); fseek(f,toff,SEEK_SET);
	{ uint64_t need=(uint64_t)text+data;		/* checked: no 32-bit wrap, must fit the file */
	  if(flen<0 || (uint64_t)toff+need > (uint64_t)flen)
		die("%s: header text/data (0x%x/0x%x) exceed the %ld-byte file", path, text, data, flen);
	  buf=malloc(need?need:1); if(!buf) die("%s: out of memory loading image", path);
	  if(fread(buf,1,need,f)!=need) die("%s: short read", path); }
	fclose(f);
	if(KernAuto){				/* re-detect the era for each loaded image */
		Kern = text_uses_42_syscall(buf, text) ? 42 : 41;
		if(!DirfmtExplicit) Dir42 = (Kern>=42);
		if(Dbg||Trace) fprintf(stderr,"apsim: kernel auto-detected %s (%s dirs)\n",
			Kern>=42?"4.2+":"<=4.1", Dir42?"FFS":"16-byte");
	}
	/* text at VA 0; data follows (NMAGIC/ZMAGIC page-align data start) */
	va=0;
	for(i=0;i<text;i++) wb(va+i, buf[i]);
	{
		uint32_t datava = (magic==OMAGIC)?text:((text+PGSZ-1)&~(PGSZ-1));
		/* 4.1 rounds to NBPG=512, not host PGSZ; data VA = round(text,512) */
		datava = (magic==OMAGIC)?text:((text+511)&~511u);
		for(i=0;i<data;i++) wb(datava+i, buf[text+i]);
		Brk = datava+data+bss;
	}
	free(buf);
	(void)flen;
	return entry;
}

/* ---- stack / argv-envp setup (mirrors kernel exec) --------------------- */
#define USRSTACK (0x80000000u - 8u*512u)	/* 0x7ffff000 */

static uint32_t setup_stack(int argc, char **argv, char **envp)
{
	uint32_t sp, ucp, ap;
	int nc=0, na=0, ne=0, i;
	int envc=0;
	for(i=0;i<argc;i++) nc+=strlen(argv[i])+1, na++;
	for(i=0;envp && envp[i];i++) nc+=strlen(envp[i])+1, na++, ne++, envc++;
	/* string area just below USRSTACK */
	ucp = USRSTACK - nc - 4;
	/* pointer array: argc word + na ptrs + null + null */
	ap = ucp - (na*4) - 3*4;
	sp = ap;
	w32(ap, na-ne); ap+=4;			/* argc */
	{
		uint32_t strp = ucp;
		for(i=0;i<argc;i++){
			w32(ap, strp); ap+=4;
			guest_write(strp, argv[i], strlen(argv[i])+1);
			strp += strlen(argv[i])+1;
		}
		w32(ap,0); ap+=4;			/* argv null */
		for(i=0;envp && envp[i];i++){
			w32(ap, strp); ap+=4;
			guest_write(strp, envp[i], strlen(envp[i])+1);
			strp += strlen(envp[i])+1;
		}
		w32(ap,0); ap+=4;			/* envp null */
	}
	return sp;
}

/* ---- NetBSD/vax process start ----------------------------------------- *
 * NetBSD's crt0 __start enters with r9 = &ps_strings, r7 = cleanup(0).  Its
 * ___start reads argc/argv/environ out of the ps_strings struct, then finds
 * the ELF auxv at ps_argvstr[argc+envc+2] -- i.e. a contiguous SVR4 stack:
 *   argc, argv[], NULL, envp[], NULL, {AT_type,AT_val}..., AT_NULL
 * We lay that down, put a struct ps_strings at PS_STRINGS (USRSTACK-16)
 * pointing into it, and return SP (= &argc); the caller sets r9/r7. */
#define NB_AT_NULL 0
#define NB_AT_PHDR 3
#define NB_AT_PHENT 4
#define NB_AT_PHNUM 5
#define NB_AT_PAGESZ 6
#define NB_AT_BASE 7
#define NB_AT_FLAGS 8
#define NB_AT_ENTRY 9
#define NB_AT_STACKBASE 13
#define NB_AT_EUID 2000
#define NB_AT_RUID 2001
#define NB_AT_EGID 2002
#define NB_AT_RGID 2003
static uint32_t NB_ps_strings;		/* r9 for the started image */

static uint32_t setup_stack_nb(int argc, char **argv, char **envp)
{
	uint32_t aux[32]; unsigned na=0;
	uint32_t nc=0, ps, strbase, arr, p, strp, argv_arr, env_arr, words;
	int envc=0, i;
	for(i=0;i<argc;i++) nc += strlen(argv[i])+1;
	for(i=0;envp && envp[i];i++){ nc += strlen(envp[i])+1; envc++; }
	aux[na++]=NB_AT_PHDR;   aux[na++]=NB_phdr_va;
	aux[na++]=NB_AT_PHENT;  aux[na++]=NB_phent;
	aux[na++]=NB_AT_PHNUM;  aux[na++]=NB_phnum;
	aux[na++]=NB_AT_PAGESZ; aux[na++]=PGSZ;
	aux[na++]=NB_AT_BASE;   aux[na++]=NB_interp_base;	/* 0 = static */
	aux[na++]=NB_AT_FLAGS;  aux[na++]=0;
	aux[na++]=NB_AT_ENTRY;  aux[na++]=NB_entry;
	aux[na++]=NB_AT_STACKBASE; aux[na++]=USRSTACK;
	aux[na++]=NB_AT_EUID;   aux[na++]=Guid;
	aux[na++]=NB_AT_RUID;   aux[na++]=Guid;
	aux[na++]=NB_AT_EGID;   aux[na++]=Ggid;
	aux[na++]=NB_AT_RGID;   aux[na++]=Ggid;
	aux[na++]=NB_AT_NULL;   aux[na++]=0;
	ps = USRSTACK - 16;			/* struct ps_strings */
	strbase = (ps - nc) & ~3u;		/* string area just below it */
	words = 1 + argc + 1 + envc + 1 + na;	/* argc, argv, 0, envp, 0, aux pairs */
	arr = (strbase - words*4) & ~7u;
	p = arr; strp = strbase;
	w32(p, argc); p+=4;
	argv_arr = p;
	for(i=0;i<argc;i++){ w32(p, strp); p+=4;
		guest_write(strp, argv[i], strlen(argv[i])+1); strp += strlen(argv[i])+1; }
	w32(p,0); p+=4;
	env_arr = p;
	for(i=0;envp && envp[i];i++){ w32(p, strp); p+=4;
		guest_write(strp, envp[i], strlen(envp[i])+1); strp += strlen(envp[i])+1; }
	w32(p,0); p+=4;
	for(i=0;i<(int)na;i++){ w32(p, aux[i]); p+=4; }
	w32(ps+0, argv_arr); w32(ps+4, argc); w32(ps+8, env_arr); w32(ps+12, envc);
	NB_ps_strings = ps;
	return arr;
}

int main(int argc, char **argv)
{
	uint32_t entry, sp;
	char **genv, *defenv[8]; int ai=1, ne=0, i;
	char *penv;

	while(ai<argc && argv[ai][0]=='-' && argv[ai][1]){
		if(!strcmp(argv[ai],"-s")) TraceSys=1;
		else if(!strcmp(argv[ai],"-t")) Trace=1;
		else break;
		ai++;
	}
	if(ai>=argc){ fprintf(stderr,"usage: apsim [-s] [-t] program [args...]\n"); return 1; }

	/* Install host catchers for the async signals we forward to the guest
	 * (4.1 one-shot delivery).  Replaces the old blanket SIGALRM ignore now
	 * that guest handlers actually run; an armed alarm() with no guest
	 * handler now terminates the guest cleanly (SIG_DFL), as on real Unix. */
	install_signal_handlers();

	Root = getenv("APSIM_ROOT");
	{ char *dv=getenv("APSIM_DBG"); Dbg = dv? atoi(dv) : 0; if(dv && !Dbg) Dbg=1; }
	{ char *w=getenv("APSIM_WATCH"); if(w) g_watch=(uint32_t)strtoul(w,0,0); }
	{ char *u=getenv("APSIM_UID"), *g=getenv("APSIM_GID");
	  if(u) Guid=atoi(u); if(g) Ggid=atoi(g); }
	{ char *k=getenv("APSIM_KERNEL");	/* emulated-kernel era -> ABI defaults */
	  if(!k || strstr(k,"auto")) KernAuto=1;	/* default: auto-detect per image */
	  else if(strstr(k,"netbsd")||strstr(k,"nbsd")){ Knetbsd=1; ForceNetbsd=1; }	/* force NetBSD ABI for an a.out (test probes) */
	  else if(strstr(k,"svr2")||strstr(k,"sysv")||strstr(k,"system v")||strstr(k,"s5")) { Ksys3=1; Ksvr2=1; }	/* System V R2 = sys3 core + SysV IPC */
	  else if(strstr(k,"sys3")||strstr(k,"iii")||strstr(k,"s3")) Ksys3=1;	/* System III */
	  else if(strstr(k,"4.3")||strstr(k,"43")) Kern=43;
	  else if(strstr(k,"4.2")||strstr(k,"42")) Kern=42;
	  else if(strstr(k,"4.1")||strstr(k,"41")) Kern=41;
	  else if(strchr(k,'3')) Kern=30;		/* 3bsd */
	  else if(strstr(k,"v7")||strstr(k,"V7")) Kern=7; }
	{ char *df=getenv("APSIM_DIRFMT");	/* explicit directory format overrides the era */
	  if(df){ DirfmtExplicit=1; Dir42 = (strstr(df,"4.2")||strstr(df,"4.3")||strchr(df,'n')); }
	  else Dir42 = (Kern>=42); }		/* era default; "auto" refines it at load */
	Gnet = getenv("APSIM_NET") != 0;	/* opt-in: enable BSD sockets */
	Gptrace = getenv("APSIM_PTRACE") != 0;	/* opt-in: enable ptrace debug channel */
	LwpDbg = getenv("APSIM_LWPDBG") != 0;	/* opt-in: trace LWP/fork lifecycle */
	pt_init_tracer_state();
	lwp_main_init();			/* the running context is LWP 1 */
	Progname = argv[ai];
	initoptab();
	trace_reopen();

	entry = load_image(argv[ai]);

	/* guest environment */
	penv = getenv("APSIM_ENV");
	if(penv){
		static char ebuf[1024]; char *p;
		strncpy(ebuf,penv,sizeof ebuf-1);
		for(p=strtok(ebuf,"|"); p && ne<7; p=strtok(0,"|")) defenv[ne++]=p;
	} else {
		defenv[ne++]="HOME=/";
		defenv[ne++]="PATH=/bin:/usr/bin";
		defenv[ne++]="TERM=dumb";
	}
	defenv[ne]=0; genv=defenv;

	sp = Knetbsd ? setup_stack_nb(argc-ai, argv+ai, genv)
		     : setup_stack(argc-ai, argv+ai, genv);
	R[SP]=sp; R[FP]=sp; R[AP]=sp;
	R[PC]=entry;			/* load_image already applied the a.out entry-mask skip */
	if(Knetbsd){ R[9]=NB_ps_strings; R[7]=0; }	/* NetBSD crt0: r9=ps_strings, r7=cleanup */
	(void)i;
	gil_take();			/* the initial thread (LWP 1) holds the GIL to run */
	exec();
	return 0;
}
