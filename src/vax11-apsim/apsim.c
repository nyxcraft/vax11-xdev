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

#include "apsim.h"
#include "universe.h"

/* The shared universe table (src/common/universes.tsv), projected to what apsim
 * needs: a canonical universe name -> its Kern era and personality flag. */
static const struct { const char *name; int kern; enum univ_flag flag; } UnivTab[] = {
#define X(n, id, k, f, r, d) { n, k, f },
	UNIVERSE_TABLE(X)
#undef X
};
static const struct { const char *alias, *canon; } UnivAlias[] = {
#define X(a, c) { a, c },
	UNIVERSE_ALIASES(X)
#undef X
};

/* Resolve VAX11_UNIVERSE by canonical name or a period/historical alias and set
 * Kern + the personality flag from the table.  Returns 1 on a match; 0 lets the
 * caller fall back to lenient substring matching (for version-suffixed spellings
 * like netbsd-10 that the table does not enumerate). */
static int
univ_apply(const char *name)
{
	const char *canon = name;
	size_t i;

	for (i = 0; i < sizeof UnivAlias / sizeof *UnivAlias; i++)
		if (!strcmp(name, UnivAlias[i].alias)) {
			canon = UnivAlias[i].canon;
			break;
		}
	for (i = 0; i < sizeof UnivTab / sizeof *UnivTab; i++)
		if (!strcmp(canon, UnivTab[i].name)) {
			Kern = UnivTab[i].kern;
			switch (UnivTab[i].flag) {
			case UF_SYS3:	Ksys3 = 1; break;
			case UF_SVR2:	Ksys3 = Ksvr2 = 1; break;
			case UF_V8:	Kv8 = 1; break;
			case UF_V9:	Kv8 = 1; break;
			case UF_V10:	Kv8 = 1; break;
			case UF_K44:	K44 = 1; break;
			case UF_ULTRIX:	Kultrix = 1; break;
			case UF_NET2:	Knet2 = 1; break;
			case UF_NETBSD:	Knetbsd = ForceNetbsd = 1; break;
			case UF_OPENBSD: Kopenbsd = 1; break;
			case UF_OPENBSD64: Kopenbsd = Kobsd64 = 1; break;
			case UF_NONE:	break;
			}
			return 1;
		}
	return 0;
}

int
main(int argc, char **argv)
{
	uint32_t entry, sp;
	char **genv, *defenv[8];
	int ai = 1, ne = 0, i;
	char *penv;
	char *univ_arg = 0;	/* --universe/-u ERA: overrides VAX11_UNIVERSE */

	while (ai < argc && argv[ai][0] == '-' && argv[ai][1]) {
		if (!strcmp(argv[ai], "-s"))
			TraceSys = 1;
		else if (!strcmp(argv[ai], "-t"))
			Trace = 1;
		else if (!strncmp(argv[ai], "--universe=", 11))
			univ_arg = argv[ai] + 11;
		else if (!strcmp(argv[ai], "-u") && ai + 1 < argc)
			univ_arg = argv[++ai];
		else
			break;

		ai++;
	}

	if (ai >= argc) {
		fprintf(stderr, "usage: apsim [-s] [-t] [--universe=ERA | -u ERA] "
			"program [args...]\n");
		return 1;
	}

	/* Install host catchers for the async signals we forward to the guest
	 * (4.1 one-shot delivery).  Replaces the old blanket SIGALRM ignore now
	 * that guest handlers actually run; an armed alarm() with no guest
	 * handler now terminates the guest cleanly (SIG_DFL), as on real Unix.
	 */
	sig_pipe_init();	  /* self-pipe must exist before any handler can fire */
	install_signal_handlers();

	Root = getenv("APSIM_ROOT");
	char *dv = getenv("APSIM_DBG");

	Dbg = dv ? atoi(dv) : 0;

	if (dv && !Dbg)
		Dbg = 1;

	char *ur = getenv("APSIM_ULTRIX");

	if (ur && *ur)
		Urelease = ur;

	char *w = getenv("APSIM_WATCH");

	if (w)
		g_watch = (uint32_t)strtoul(w, 0, 0);

	char *u = getenv("APSIM_UID"), *g = getenv("APSIM_GID");

	if (u)
		Guid = atoi(u);

	if (g)
		Ggid = atoi(g);

	/* The universe -> emulated-kernel ABI.  An explicit --universe/-u wins
	 * over the environment, the same precedence vax11-ld uses. */
	char *k = univ_arg ? univ_arg : getenv("VAX11_UNIVERSE");

	if (!k || strstr(k, "auto"))
		KernAuto = 1; /* default: auto-detect per image */
	else if (univ_apply(k))
		; /* a canonical/alias name: Kern and the flag came from the table */
	else if (strstr(k, "openbsd") || strstr(k, "obsd")) {
		Kopenbsd = 1;
		if (strstr(k, "64") || strstr(k, "5.5") || strstr(k, "5.6")
		    || strstr(k, "5.7") || strstr(k, "5.8"))
			Kobsd64 = 1;
	} /* OpenBSD/vax ABI (a.out or ELF by image magic; 64-bit time_t at 5.5+) */
	else if (strstr(k, "netbsd") || strstr(k, "nbsd")) {
		Knetbsd = 1;
		ForceNetbsd = 1;
	} /* force NetBSD ABI for an a.out (test probes) */
	else if (strstr(k, "ultrix") || strstr(k, "ult")) {
		Kultrix = 1;
		Kern = 42;
	} /* Ultrix-32 is 4.2BSD-lineage; the DEC additions ride on top */
	else if (strstr(k, "svr2") || strstr(k, "sysv") || strstr(k, "system v") || strstr(k, "s5")) {
		Ksys3 = 1;
		Ksvr2 = 1;
	} /* System V R2 = sys3 core + SysV IPC */
	else if (strstr(k, "sys3") || strstr(k, "iii") || strstr(k, "s3"))
		Ksys3 = 1; /* System III */
	else if (strstr(k, "net2") || strstr(k, "net/2") || strstr(k, "reno")) {
		Knet2 = 1;
		Kern = 43;
	} /* Net/2, and 4.3-Reno with it: Net/2 IS Reno's table less execv(11)
	   * and quota(149), with 82 respelled setpgid -- and both are already
	   * canonical here, so one universe serves both.  The two releases agree
	   * on every shape as well: dev_t short, off_t long, st_flags and st_gen
	   * in 4.2's spares, u_short d_namlen.
	   *
	   * Net/1 is deliberately NOT a universe.  It is the networking release:
	   * the socket layer (uipc_*.c), the resolver and the network programs,
	   * with no sys/syscall.h, no sysent[] and no syscall stubs of its own.
	   * It runs on a 4.3BSD kernel, so its numbering is 4.3's and
	   * VAX11_UNIVERSE=bsd43 is the right answer for a Net/1 binary.
	   */
	else if (strstr(k, "4.4") || strstr(k, "44") || strstr(k, "lite")) {
		K44 = 1;
		Kern = 44;
	} /* 4.4BSD (== Lite1; Lite2 differs only in shmsys/undelete) */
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

	/* Lite2 (4.4BSD-Lite2) refines the 4.4 selection from either path. */
	if (K44 && k)
		K44lite2 = (strstr(k, "lite2") || strstr(k, "4.4.2")) != 0;

	char *df = getenv("APSIM_DIRFMT"); /* explicit directory format overrides the era */

	if (df) {
		DirfmtExplicit = 1;
		Dir42 = (strstr(df, "4.2") || strstr(df, "4.3") || strchr(df, 'n'));
	}
	else
		Dir42 = (Kern >= 42) || Kopenbsd; /* OpenBSD (Kern 0, flag-governed) uses the
					  * 4.2+ variable-length dirent, not the V7 16-byte one */

	Dir44 = K44 || Kopenbsd; /* the 4.4 dirent record: d_type splits d_namlen.
				  * OpenBSD uses it too (u32 d_fileno, d_reclen, d_type,
				  * d_namlen); without this its names read as empty. */

	/* era default; "auto" refines it at load */

	Gnet = getenv("APSIM_NET") != 0;       /* opt-in: enable BSD sockets */
	Gptrace = getenv("APSIM_PTRACE") != 0; /* opt-in: enable ptrace debug channel */
	LwpDbg = getenv("APSIM_LWPDBG") != 0;  /* opt-in: trace LWP/fork lifecycle */
	OpcovPath = getenv("APSIM_OPCOV");     /* opt-in: append opcode coverage at exit */

	if (OpcovPath)
		atexit(opcov_dump);

	if (Gptrace)
		pt_seed_nonce(); /* one secret for the whole process tree, before any fork */

	pt_init_tracer_state();
	lwp_main_init(); /* the running context is LWP 1 */
	Progname = argv[ai];
	core_init();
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
	}
	else {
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
	MemChk = 1; /* the address space is built; from here an unaccounted first
		     * touch is the guest's own wild pointer, not apsim loading */
	exec();
	return 0;
}
