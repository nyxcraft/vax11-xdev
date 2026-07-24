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
#include <sys/prctl.h> /* PR_SET_NAME: guest program name -> /proc comm (ps) */
#include <sys/ipc.h>   /* SysV IPC (APSIM_KERNEL=svr2): msgsys/semsys/shmsys */
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <poll.h>	 /* NetBSD personality: poll passthrough */
#include <sys/syscall.h> /* NetBSD personality: host getdents64 for __getdents30 */
#include <sys/statvfs.h> /* NetBSD personality: statvfs/getvfsstat */
#include <pthread.h>	 /* one host thread per guest LWP + the GIL */

/* glibc no longer defines union semun; declare it for semctl(). */
union semun_h {
	int val;
	struct semid_ds *buf;
	unsigned short *array;
};

/* apsim is ONE translation unit: the sections below are #included in order, so
 * every file-scope `static` (the register file, page table, signal and LWP
 * state, ...) stays shared with no extern churn and the build remains a single
 * `cc apsim.c`.  Order matters -- each unit may use anything a preceding one
 * defines.  (Same pattern as apsim_exec.h / vaxisa.h / vaxfp.h.) */
#include "apsim_mem.h"	   /* sparse guest page table + SVR2 shared memory   */
#include "apsim_cpu.h"	   /* register file, traps, operand decode           */
#include "apsim_signal.h"  /* guest signal dispositions + delivery           */
#include "apsim_lwp.h"	   /* the GIL + one host thread per guest LWP        */
#include "apsim_io.h"	   /* dir reads, sockets, tty, SysV IPC, kqueue, ps  */
#include "apsim_syscall.h" /* the chmk (syscall) dispatch: do_syscall        */
#include "apsim_call.h"	   /* calls/callg/ret, CC helpers, packed decimal    */

/* the main execution loop lives in exec(); FP ops are dispatched here.
 * Returns 1 if the opcode was a recognized/handled FP instruction. */
static int fp_dispatch(int op, struct opnd *ops, int type);

#include "apsim_exec.h"
#include "apsim_fp.h"	  /* F/D/G/H floating point dispatch (softfloat)    */
#include "apsim_vector.h" /* VAX vector architecture (6000-400 / 9000)      */
#include "apsim_load.h"	  /* a.out + ELF loaders, stack + process start     */

int
main(int argc, char **argv)
{
	uint32_t entry, sp;
	char **genv, *defenv[8];
	int ai = 1, ne = 0, i;
	char *penv;

	while (ai < argc && argv[ai][0] == '-' && argv[ai][1]) {
		if (!strcmp(argv[ai], "-s"))
			TraceSys = 1;
		else if (!strcmp(argv[ai], "-t"))
			Trace = 1;
		else
			break;
		ai++;
	}
	if (ai >= argc) {
		fprintf(stderr, "usage: apsim [-s] [-t] program [args...]\n");
		return 1;
	}

	/* Install host catchers for the async signals we forward to the guest
	 * (4.1 one-shot delivery).  Replaces the old blanket SIGALRM ignore now
	 * that guest handlers actually run; an armed alarm() with no guest
	 * handler now terminates the guest cleanly (SIG_DFL), as on real Unix. */
	install_signal_handlers();

	Root = getenv("APSIM_ROOT");
	{
		char *dv = getenv("APSIM_DBG");
		Dbg = dv ? atoi(dv) : 0;
		if (dv && !Dbg)
			Dbg = 1;
	}
	{
		char *w = getenv("APSIM_WATCH");
		if (w)
			g_watch = (uint32_t)strtoul(w, 0, 0);
	}
	{
		char *u = getenv("APSIM_UID"), *g = getenv("APSIM_GID");
		if (u)
			Guid = atoi(u);
		if (g)
			Ggid = atoi(g);
	}
	{
		char *k = getenv("APSIM_KERNEL"); /* emulated-kernel era -> ABI defaults */
		if (!k || strstr(k, "auto"))
			KernAuto = 1; /* default: auto-detect per image */
		else if (strstr(k, "netbsd") || strstr(k, "nbsd")) {
			Knetbsd = 1;
			ForceNetbsd = 1;
		} /* force NetBSD ABI for an a.out (test probes) */
		else if (strstr(k, "svr2") || strstr(k, "sysv") || strstr(k, "system v") || strstr(k, "s5")) {
			Ksys3 = 1;
			Ksvr2 = 1;
		} /* System V R2 = sys3 core + SysV IPC */
		else if (strstr(k, "sys3") || strstr(k, "iii") || strstr(k, "s3"))
			Ksys3 = 1; /* System III */
		else if (strstr(k, "4.3") || strstr(k, "43"))
			Kern = 43;
		else if (strstr(k, "4.2") || strstr(k, "42"))
			Kern = 42;
		else if (strstr(k, "4.1") || strstr(k, "41"))
			Kern = 41;
		else if (strchr(k, '3'))
			Kern = 30; /* 3bsd */
		else if (strstr(k, "v7") || strstr(k, "V7"))
			Kern = 7;
	}
	{
		char *df = getenv("APSIM_DIRFMT"); /* explicit directory format overrides the era */
		if (df) {
			DirfmtExplicit = 1;
			Dir42 = (strstr(df, "4.2") || strstr(df, "4.3") || strchr(df, 'n'));
		} else
			Dir42 = (Kern >= 42);
	}				       /* era default; "auto" refines it at load */
	Gnet = getenv("APSIM_NET") != 0;       /* opt-in: enable BSD sockets */
	Gptrace = getenv("APSIM_PTRACE") != 0; /* opt-in: enable ptrace debug channel */
	LwpDbg = getenv("APSIM_LWPDBG") != 0;  /* opt-in: trace LWP/fork lifecycle */
	pt_init_tracer_state();
	lwp_main_init(); /* the running context is LWP 1 */
	Progname = argv[ai];
	initoptab();
	trace_reopen();

	entry = load_image(argv[ai]);

	/* guest environment */
	penv = getenv("APSIM_ENV");
	if (penv) {
		static char ebuf[1024];
		char *p;
		strncpy(ebuf, penv, sizeof ebuf - 1);
		for (p = strtok(ebuf, "|"); p && ne < 7; p = strtok(0, "|"))
			defenv[ne++] = p;
	} else {
		defenv[ne++] = "HOME=/";
		defenv[ne++] = "PATH=/bin:/usr/bin";
		defenv[ne++] = "TERM=dumb";
	}
	defenv[ne] = 0;
	genv = defenv;

	sp = Knetbsd ? setup_stack_nb(argc - ai, argv + ai, genv)
		     : setup_stack(argc - ai, argv + ai, genv);
	R[SP] = sp;
	R[FP] = sp;
	R[AP] = sp;
	R[PC] = entry; /* load_image already applied the a.out entry-mask skip */
	if (Knetbsd) {
		R[9] = NB_ps_strings;
		R[7] = 0;
	} /* NetBSD crt0: r9=ps_strings, r7=cleanup */
	(void)i;
	gil_take(); /* the initial thread (LWP 1) holds the GIL to run */
	exec();
	return 0;
}
