/* Copyright (c) 1980 Regents of the University of California */
static char sccsid[] = "@(#)asmain.c 4.8 8/20/80";
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <signal.h>
#include <unistd.h>

#include "as.h"
#include "vaxobj.h"
#include "universe.h"
#include "vaxelfw.h"
#include "assyms.h"
#include "asexpr.h"
#include "asscan.h"

/*
 * asmain.c -- driver: argument parsing, the two passes, and the a.out writer.
 *
 * main() runs the pipeline in order: argprocess (flags, including the --std era
 * presets via setstdformat), initialize, then pass 1 (scan the source into the
 * interpass token stream and build the symbol table), pass 1.5 (jxxxfix, the
 * branch span resolver), and pass 2 (re-read the tokens and emit bytes).  The
 * back half of the file lays out the object file -- roundsegments, build_hdr,
 * fillsegments, reloc_syms, fix_a_out -- and owns most of as's global state:
 * the segment location counters, the a.out header, and the feature gates the
 * --std presets set.  delexit/panic are the exit paths.
 */

#ifdef UNIX
#define unix_lang_name "VAX/UNIX Assembler V8/20/80 4.8"
#endif

#ifdef VMS
#define vms_lang_name "VAX/VMS C Assembler V1.00"
#endif /* VMS */

/*
 *	variables to manage reading the assembly source files
 */
char *dotsname; /*the current file name; managed by the parser*/
int lineno;	/*current line number; managed by the parser*/
char **innames; /*names of the files being assembled*/
int ninfiles;	/*how many interesting files there are*/
/*
 *	Flags settable from the argv process argument list
 */
int silent = 0;	      /*don't complain about any errors*/
int savelabels = 0;   /*write the labels to the a.out file*/
int d124 = 4;	      /*default allocate 4 bytes for unknown pointers*/
int anyerrs = 0;      /*no errors yet*/
int orgwarn = 0;      /*Bad origins*/
int passno = 1;	      /* current pass*/
int jxxxJUMP = 0;     /* in jxxxes that branch too far, use jmp instead of brw */
int readonlydata = 0; /* initialzed data -> text space */
int maxalign = 2;     /* -a: cap on .align (default 2 == align to 4 bytes, as 4.1 hardcoded) */
/* --- byte-visible codegen feature gates; set by --std presets (setstdformat).
 * All-zero == native 4.0/4.1 output.  One gate per era-specific behavior. --- */
int feat_nmagic = 0;		       /* a.out magic 0410 (NMAGIC) not 0407 (OMAGIC) */
int feat_symtab_inline = 0;	       /* 16-byte inline-name nlist, no string table */
long feat_datbase_mask = FW;	       /* data-base round mask (FW / 0x3FF / 0x1FF) */
int feat_float_engine = FLTENG_ATOF41; /* atof.s (4.x) vs atofo.s (pre-4.0) */
int feat_float_chop = 0;	       /* .float chops D high longword (pre-4.0) vs cvtdf round */
int feat_float_shortlit_all = 0;       /* short-literal TYPD/TYPF immediates (pre-4.0) */
int feat_float_reloc = 0;	       /* permit relocating float/double/quad (pre-4.0) */
int feat_fwdref_float_slot = 0;	       /* forward-ref float immediate stale-slot (pre-4.0) */
int feat_float_imm_garbage = 0;	       /* non-short float immediate -> 0xffffffff (3BSD only) */
int feat_quad_integer = 0;	       /* .quad is an 8-byte integer (4.1c+) vs D_float (4.0/4.1) */
int feat_fill_dotp = 0;		       /* .fill loc-counter: 0=none(4.0/4.1 bug) 1=pass1(4.1c/4.2) 2=both(4.3) */
int feat_new_float_directives = 0;     /* recognize .ffloat/.dfloat/.gfloat/.hfloat/.octa (4.1c+) */
long magicoverride = -1;	       /* -M: explicit a.out magic (octal), or -1 for --std default */
int outcounters = 0;		       /* -C: print the 3BSD-compatible assembler statistics */
int extstats = 0;		       /* --stats: extended report (adds the instruction histogram) */
long instrcounts[NINST];	       /* -C/--stats: per-opcode use counts (indexed like itab) */
/* counters gathered for the -C / --stats report (mirror 3BSD's METRIC build) */
long nhashed = 0;      /* symbol-table hash lookups */
long nhcollisions = 0; /* hash probe collisions */
long nentered = 0;     /* symbols installed */
long jxxxiterate = 0;  /* passes through the jxxx span-resolver */
long jxxxtunnel = 0;   /* jumps resolved by tunnelling */
long lgtmpfile = 0;    /* bytes written to the interpass temp file */
int nbadjxsegs = 0;    /* segments with a jxxx spanning an over-max .align */

/*
 * main() drives the passes, which are all defined below it; forward-declare
 * them so every call site is prototyped rather than conjuring an implicit
 * declaration taking unspecified arguments.  (printcounters/printversion are
 * in as.h -- the -C and -v writers are the only two of these another file
 * needs.)
 */
void argprocess(int argc, char *argv[]);
void build_hdr(void);
static void onintr(int sig); /* SIGINT -> delexit; see the definition below */
void delete(void);
void fillsegments(void);
void fix_a_out(void);
void i_pass1(void);
void i_pass2(void);
void initialize(void);
void open_a_out(void);
void pass1(void);
void pass1_5(void);
void pass2(void);
void reloc_syms(void);
void roundsegments(void);
void testlocals(void);
void zerolocals(void);
void zeroorigins(void);

#ifdef DEBUG
int debug = 0;
int toktrace = 0;
#endif

int useVM = /*put the temp file in virtual memory*/
#ifdef VMS
	1; /*VMS has virtual memory (duh)*/
#endif	   /* VMS */
#ifdef UNIX
0;
#endif

char *endcore; /*where to get more symbol space*/

/*
 *	Managers of the a.out file.
 */
struct exec hdr;
#define MAGIC 0407
/*
 *	Pre-4.0 as rounded the data-segment origin to a page (round(tsize,
 *	PAGRND)); 4.0+ dropped this to a fullword.  3BSD used a 1024-byte page
 *	(PAGRND 0x3FF); UNIX/32V used the raw 512-byte VAX page (0x1FF).
 */
#define STD3BSD_PAGRND 0x3FFL
#define STD32V_PAGRND 0x1FFL
u_long tsize;	/* total text size */
u_long dsize;	/* total data size */
u_long datbase; /* base of the data segment */
u_long trsize;	/* total text relocation size */
u_long drsize;	/* total data relocation size */

/*
 *	Information about the current segment is accumulated in
 *	usedot; the most important information stored is the
 *	accumulated size of each of the text and data segments
 *
 *	dotp points to the correct usedot expression for the current segment
 */
struct exp usedot[NLOC + NLOC]; /* info about all segments */
struct exp *dotp;		/* data/text location pointer */
/*
 *	The inter pass temporary file is opened and closed by stdio, but
 *	is written to using direct read/write, as the temporary file
 *	is composed of buffers exactly BUFSIZ long.
 */
FILE *tmpfil; /* interpass communication file */
/*
 *	a.out is created during the second pass.
 *	It is opened by stdio, but is filled with the parallel
 *	block I/O library
 */
char *outfile = "a.out";
int elfout; /* -melf: rewrite the finished object as ELF32-VAX */
static void to_elf(const char *path);
FILE *a_out_file;
off_t a_out_off; /* cumulative offsets for segments */
/*
 *	The logical files containing the assembled data for each of
 *	the text and data segments are
 *	managed by the parallel block I/O library.
 *	a.out is logically opened in many places at once to
 *	receive the assembled data from the various segments as
 *	it all trickles in, but is physically opened only once
 *	to minimize file overhead.
 */
BFILE *usefile[NLOC + NLOC]; /* text/data files */
BFILE *txtfil;		     /* current text/data file */
/*
 *	Relocation information is accumulated seperately for each
 *	segment.  This is required by the old loader (from BTL),
 *	but not by the new loader (Bill Joy).
 *
 *	However, the size of the relocation information can not be computed
 *	during or after the 1st pass because the ''absoluteness' of values
 *	is unknown until all locally declared symbols have been seen.
 *	Thus, the size of the relocation information is only
 *	known after the second pass is finished.
 *	This obviates the use of the block I/O
 *	library, which requires knowing the exact offsets in a.out.
 *
 *	So, we save the relocation information internally (we don't
 *	go to internal files to minimize overhead).
 *
 *	Empirically, we studied 259 files composing the system,
 *	two compilers and a compiler generator: (all of which have
 *	fairly large source files)
 *
 *	Number of files = 259
 *		Number of non zero text reloc files: 233
 *		Number of non zero data reloc files: 53
 *	Average text relocation = 889
 *	Average data relocation = 346
 *	Number of files > BUFSIZ text relocation = 71
 *	Number of files > BUFSIZ data relocation = 6
 *
 *	For compiled C code, there is usually one text segment and two
 *	data segments; we see that allocating our own buffers and
 *	doing our internal handling of relocation information will,
 *	on the average, not use more memory than taken up by the buffers
 *	allocated for doing file I/O in parallel to a number of file.
 *
 *	If we are assembling with the -V option, we
 *	use the left over token buffers from the 2nd pass,
 *	otherwise, we create our own.
 *
 *	When the 2nd pass is complete, closeoutrel flushes the token
 *	buffers out to a BFILE.
 *
 *	The internals to relbufdesc are known only in assyms.c
 *
 *	outrel constructs the relocation information.
 *	closeoutrel flushes the relocation information to relfil.
 */
struct relbufdesc *rusefile[NLOC + NLOC];
struct relbufdesc *relfil; /* un concatnated relocation info */
BFILE *relocfile;	   /* concatnated relocation info */
/*
 *	Once the relocation information has been written,
 *	we can write out the symbol table using the Block I/O
 *	mechanisms, as we once again know the offsets into
 *	the a.out file.
 *
 *	We use relfil to output the symbol table information.
 */

char *tmpdirprefix =
#ifdef UNIX
	"/tmp/";
#else /* VMS */
	"/usr/tmp/";
#endif

#define TMP_SUFFIX "asXXXXXX"
char tmpn1[TNAMESIZE];

int
main(int argc, char **argv)
{
	tmpn1[0] = 0;
	endcore = (char *)sbrk(0);

	argprocess(argc, argv); /* process argument lists */
	if (anyerrs)
		exit(1);

	initialize();
	zeroorigins(); /* set origins to zero */
	zerolocals();  /* fix local label counters */

	i_pass1();    /* open temp files, etc */
	pass1();      /* first pass through .s files */
	testlocals(); /* check for undefined locals */
	if (anyerrs)
		delexit();

	pass1_5(); /* resolve jxxx */
	if (anyerrs)
		delexit();

	open_a_out();	 /* open a.out */
	roundsegments(); /* round segments to FW */
	build_hdr();	 /* build initial header, and output */

	i_pass2(); /* reopen temporary file, etc */
	pass2();   /* second pass through the virtual .s */
	if (anyerrs)
		delexit();

	fillsegments(); /* fill segments with 0 to FW */
	reloc_syms();	/* dump relocation and symbol table */

	delete ();   /* remove tmp file */
	bflush();    /* close off block I/O view of a.out */
	fix_a_out(); /* add in text and data reloc counts */

	if (anyerrs == 0 && orgwarn)
		yyerror("Caution: absolute origins.\n");

	if (outcounters)
		printcounters(stdout); /* 3BSD wrote the report to stdout */

	/*
	 *	-melf: convert the finished a.out in place.
	 *
	 *	The assembler builds its object through buffered streams and
	 *	patches the header afterwards, so emitting ELF directly would
	 *	mean a second output path -- and a second ELF encoder beside the
	 *	one vax11-objcopy already has.  Two encoders can disagree, and
	 *	the one that is wrong is whichever nobody tested that day.  So
	 *	the object is finished as a.out and handed to the SAME encoder,
	 *	which lives in src/common/vaxelfw.h.
	 */
	if (elfout && anyerrs == 0)
		to_elf(outfile);

	exit(anyerrs != 0);
} /*end of UNIX main*/

/*
 * -v: identify the assembler (the modern native `as` prints its SCCS
 * "what" strings via selfwhat(); we print an equivalent version banner).
 */
void
printversion(FILE *f)
{
	fprintf(f, "vax-bsd41-as: VAX-11 assembler (4.1BSD base, cross-toolchain)\n");
	fprintf(f, "  extensions: --std=32v|sys3|svr2|v8|v9|v10|bsd3|bsd40|bsd41|bsd41c|bsd42|bsd43|bsd43tahoe|bsd43reno|net1|net2|bsd44|bsd44lite1|bsd44lite2|ultrix, G/H_floating, vector, -a, -v\n");
}

/*
 * -C / --stats.  -C reproduces the 3BSD METRIC-build statistics report (same
 * lines and wording, so anything that parsed `as -C` still parses ours).
 * --stats adds a segment-size line and an instruction-usage histogram.
 */
struct icount {
	char *name;
	long count;
};

static int
cmpicount(const void *p, const void *q) /* a qsort comparator */
{
	long a = ((const struct icount *)p)->count;
	long b = ((const struct icount *)q)->count;

	return (a < b) ? 1 : (a > b) ? -1
				     : 0;
}

void
printcounters(FILE *f)
{
	extern struct instab *itab[];
	register int i;

	fprintf(f, "Assembly of files: ");

	if (ninfiles == 0)
		fprintf(f, "<Standard Input.>\n");
	else {
		for (i = 0; i < ninfiles; i++)
			fprintf(f, "%s ", innames[i]);
		fprintf(f, "\n");
	}

	fprintf(f, "%s Virtual Memory for the interpass temporary file.\n",
		useVM ? "Using" : "NOT using");
	fprintf(f, "%ld hashing collisions\n", nhcollisions);
	fprintf(f, "%ld hash table accesses\n", nhashed);
	fprintf(f, "%ld values entered in the hash table\n", nentered);
	fprintf(f, "%ld byte length of the temporary file\n", lgtmpfile);
	fprintf(f, "%d symbols in the symbol table\n", nsyms);
	fprintf(f, "%d labels in the symbol table\n", nlabels);
	fprintf(f, "%d forgotten symbols\n", nforgotten);
	fprintf(f, "%ld iterations through all symbols to remove jxxxes\n",
		jxxxiterate);
	fprintf(f, "%ld jumps resolved via tunnelling\n", jxxxtunnel);

	if (nbadjxsegs)
		fprintf(f, "%d Segments with jxxx over aligns.\n", nbadjxsegs);

	if (!extstats)
		return;

	/* ---- extended (--stats) ---- */
	fprintf(f, "\nsegment sizes: text=%lu data=%lu bss=%lu  (%d jxxx branches)\n",
		(unsigned long)hdr.a_text, (unsigned long)hdr.a_data,
		(unsigned long)hdr.a_bss, njxxx);
	{
		static struct icount list[NINST];
		int n = 0;
		long total = 0;

		for (i = 0; i < NINST; i++)
			if (instrcounts[i] && itab[i]) {
				list[n].name = itab[i]->s_name;
				list[n].count = instrcounts[i];
				n++;
				total += instrcounts[i];
			}

		qsort((char *)list, n, sizeof list[0], cmpicount);
		fprintf(f, "instruction usage: %ld instructions, %d distinct mnemonics\n",
			total, n);

		for (i = 0; i < n; i++) {
			long p = total ? (list[i].count * 1000 + total / 2) / total : 0;

			fprintf(f, "  %-9s %7ld  %3ld.%ld%%\n",
				list[i].name, list[i].count, p / 10, p % 10);
		}
	}
}

void
argprocess(int argc, char *argv[])
{
	register char *cp;

	ninfiles = 0;
	silent = 0;
#ifdef DEBUG
	debug = 0;
#endif
	innames = (char **)ClearCalloc(argc + 1, sizeof(innames[0]));
	dotsname = "<argv error>";
	while (argc > 1) {
		if (argv[1][0] != '-')
			innames[ninfiles++] = argv[1];
		else if (strcmp(argv[1], "--stats") == 0) {
			/* extended report: everything -C prints, plus the
			 * instruction-usage histogram and segment sizes. */
			outcounters = 1;
			extstats = 1;
		}
		else if (strncmp(argv[1], "--std=", 6) == 0) {
			/*
			 *	--std=RELEASE selects the a.out output format.
			 *	3bsd/32V => the pre-4.0 object layout (magic 0410,
			 *	1024-byte data page, 16-byte inline-name symbol
			 *	table, no string table).  4bsd is the native default.
			 */
			setstdformat(argv[1] + 6);
		}
		else if (strncmp(argv[1], "--universe=", 11) == 0) {
			/*
			 *	--universe=ERA / -u ERA.  as has only the one era
			 *	axis -- the object format -- so the universe names
			 *	exactly what --std does and is accepted as its alias
			 *	(the same spelling vax11-cc/ld/apsim take).  Note the
			 *	ENVIRONMENT VAX11_UNIVERSE is deliberately NOT read
			 *	for the format: it is the shared RUNTIME era, and the
			 *	universal vax11-libc requires as's objects to stay one
			 *	format regardless of it -- so the format is only ever
			 *	chosen explicitly, here or with --std.
			 */
			setstdformat(argv[1] + 11);
		}
		else if (strcmp(argv[1], "-u") == 0 && argc > 2) {
			setstdformat(argv[2]);
			--argc;		/* also consume the ERA argument */
			++argv;
		}
		else {
			cp = argv[1] + 1;
			/*
			 *	We can throw away single minus signs, so
			 *	that make scripts for the PDP 11 assembler work
			 *	on this assembler too
			 */
			while (*cp) {
				switch (*cp++) {
				default:
					yyerror("Unknown flag: %c", *--cp);
					cp++;
					break;
				case 'v':
					/* -v: print version and exit (as 4.1c+ selfwhat) */
					printversion(stdout);
					exit(0);
				case 'd':
					d124 = *cp++ - '0';

					if ((d124 != 1) && (d124 != 2) &&
					    (d124 != 4)) {
						yyerror("-d[124] only");
						exit(1);
					}

					break;
				case 'a':
					/* -a<n>: cap .align to 2^n (as 4.3+ maxalign) */
					maxalign = atoi(cp);
					while (isdigit((unsigned char)*cp))
						cp++;

					if ((maxalign > 16) || (maxalign < 0)) {
						yyerror("-a: 0<=align<=16");
						exit(1);
					}

					break;
				case 'o':
					if (argc < 3) {
						yyerror("-o what???");
						exit(1);
					}

					outfile = argv[2];
				bumpone:
					argc -= 2;
					argv += 2;
					goto nextarg;

				case 't':
					if (argc < 3) {
						yyerror("-t what???");
						exit(1);
					}

					tmpdirprefix = argv[2];
					goto bumpone;

				case 'm':
					/* -melf: write the object as ELF32-VAX
					 * instead of a.out.  Spelled like gas's
					 * emulation flag rather than invented. */
					/* cp already points past the `m' -- the
					 * increment is in `switch (*cp++)', and
					 * there is no second one at the loop
					 * bottom -- so advance to the NUL to end
					 * the scan.  Stopping one short leaves
					 * the final character to be read as
					 * another flag. */
					if (!strcmp(cp, "elf")
					    || !strcmp(cp, "elf32-vax")) {
						elfout = 1;
						cp += strlen(cp);
						break;
					}

					yyerror("unknown -m target `%s'", cp);
					exit(1);

				case 'V':
					useVM = 1;
					break;
				case 'W':
					silent = 1;
					break;
				case 'L':
					savelabels = 1;
					break;
				case 'J':
					jxxxJUMP = 1;
					break;
#ifdef DEBUG
				case 'D':
					debug = 1;
					break;
				case 'T':
					toktrace = 1;
					break;
#endif
				case 'R':
					readonlydata = 1;
					break;
				case 'M':
					/* -M <octal>: override the a.out magic
					 * (3BSD; here corrected -- 3BSD's own
					 * parse had a shift-precedence bug that
					 * left magic 0). */
					if (argc < 3) {
						yyerror("-M what??? (need an octal magic)");
						exit(1);
					}

					{
						register char *mp = argv[2];

						magicoverride = 0;
						while (*mp >= '0' && *mp <= '7')
							magicoverride = (magicoverride << 3) + (*mp++ - '0');
					}

					goto bumpone;
				case 'C':
					/* -C: 3BSD-compatible assembler statistics */
					outcounters = 1;
					break;
				} /*end of the switch*/
			} /*end of pulling out all arguments*/
		} /*end of a flag argument*/

		--argc;
		++argv;
	nextarg:;
	}

	/* innames[ninfiles] = 0; */
}

/*
 *	Select the a.out output format for --std=RELEASE.
 *	3bsd and 32V both denote the pre-4.0 layout; 4bsd is the native default.
 */
void
setstdformat(char *s)
{
	/*
	 * Set the byte-visible feature gates for the requested BSD release.
	 * The default (no --std) leaves every gate at its native 4bsd value;
	 * each preset below is the measured era->gate combination (see the
	 * as-variance study).  Adding a new supported era == adding a preset
	 * here (plus any new gate it needs) -- no scattered version tests.
	 * Release name matched case-insensitively.
	 */
	char lc[16], *p, *q;
	size_t ai;

	for (p = s, q = lc; *p && q < &lc[15]; p++, q++)
		*q = (*p >= 'A' && *p <= 'Z') ? *p + ('a' - 'A') : *p;
	*q = '\0';

	/*
	 * Canonicalize a period/historical spelling through the ONE shared alias
	 * table every other tool reads (src/common/universes.tsv), so --std here
	 * names the same eras the same way vax11-ld/cpp/apsim do: --std=4.2, v7,
	 * tahoe, ucb, reno, lite2, ult all resolve, not just the canonical
	 * spelling.  The presets below then match on the canonical name.
	 */
	{
		static const struct { const char *alias, *canon; } Alias[] = {
#define X(a, c) { a, c },
			UNIVERSE_ALIASES(X)
#undef X
		};

		for (ai = 0; ai < sizeof Alias / sizeof *Alias; ai++)
			if (strcmp(lc, Alias[ai].alias) == 0) {
				/* canonical names are <= 10 chars; lc is 16 */
				strcpy(lc, Alias[ai].canon);
				break;
			}
	}

	/*
	 * Release names use the bsd<major><minor>[letter] convention
	 * (32v, bsd3, bsd40, bsd41, bsd41c, bsd42, bsd43); the older
	 * spellings (3bsd/32V/4bsd/4.0/4.1) are kept as aliases.
	 */
	if (strcmp(lc, "32v") == 0 || strcmp(lc, "sys3") == 0 || strcmp(lc, "sysiii") == 0
	    || strcmp(lc, "svr2") == 0 || strcmp(lc, "sysv") == 0 || strcmp(lc, "s5") == 0) {
		/* UNIX/32V.  System III's and System V R2's VAX as are the same
		 * Bell yacc codebase (byte-identical instrs, same a.out/nlist/
		 * reloc), so sys3/sysiii/svr2/sysv/s5 are aliases of 32v for all
		 * non-debug output. */
		feat_nmagic = 1;
		feat_symtab_inline = 1;
		feat_datbase_mask = STD32V_PAGRND; /* 512-byte data page, not 1024 */
		savelabels = 1;			   /* 32V keeps L-labels (no -L strip) */
		feat_float_engine = FLTENG_ATOFO;
		feat_float_chop = 1;
		feat_float_shortlit_all = 1;
		feat_float_reloc = 1;
		feat_fwdref_float_slot = 1;
		/* feat_float_imm_garbage stays 0: 32V converts it correctly */
	}
	else if (strcmp(lc, "bsd3") == 0 || strcmp(lc, "3bsd") == 0) {
		feat_nmagic = 1;
		feat_symtab_inline = 1;
		feat_datbase_mask = STD3BSD_PAGRND; /* 1024-byte data page */
		feat_float_engine = FLTENG_ATOFO;
		feat_float_chop = 1;
		feat_float_shortlit_all = 1;
		feat_float_reloc = 1;
		feat_fwdref_float_slot = 1;
		feat_float_imm_garbage = 1; /* 3BSD-only float-immediate bug */
	}
	else if (strcmp(lc, "bsd40") == 0 || strcmp(lc, "bsd41") == 0 || strcmp(lc, "4.0") == 0 || strcmp(lc, "4.1") == 0 || strcmp(lc, "4bsd") == 0
	      || strcmp(lc, "v8") == 0 || strcmp(lc, "v9") == 0 || strcmp(lc, "v10") == 0) {
		/* native default -- every gate already at its 4.0/4.1 value.
		 * Research UNIX 8th Edition is Bell's 4.1BSD-lineage VAX system:
		 * flexnames (n_strx string table) + atof.s float engine, same as
		 * 4.1, so it shares the native gates. */
	}
	else if (strcmp(lc, "bsd41c") == 0) {
		/* 4.1c: base codegen is byte-identical to 4.1 (proven); the
		 * byte-visible deltas are .quad -> integer, .fill advancing the
		 * location counter (pass 1), and the new .ffloat/.dfloat/.gfloat/
		 * .hfloat/.octa directives.  (Float engine switched to natof.c
		 * but == 4.1 atof.s in-range; the stab name+offset value is not
		 * yet reproduced -- see the as-variance study.) */
		feat_quad_integer = 1;
		feat_fill_dotp = 1;
		feat_new_float_directives = 1;
	}
	else if (strcmp(lc, "bsd42") == 0) {
		/* 4.2: same codegen as 4.1c for the gates we model (the only
		 * 4.1c->4.2 byte delta is the STABFLOATING stab name+offset
		 * fix, not yet reproduced). */
		feat_quad_integer = 1;
		feat_fill_dotp = 1;
		feat_new_float_directives = 1;
	}
	else if (strcmp(lc, "bsd43") == 0 || strcmp(lc, "bsd43tahoe") == 0
	      || strcmp(lc, "bsd43reno") == 0 || strcmp(lc, "net1") == 0 || strcmp(lc, "net2") == 0
	      || strcmp(lc, "bsd44") == 0 || strcmp(lc, "bsd44lite1") == 0
	      || strcmp(lc, "bsd44lite2") == 0 || strcmp(lc, "ultrix") == 0
	      || strcmp(lc, "openbsd") == 0 || strcmp(lc, "openbsdelf") == 0
	      || strcmp(lc, "openbsd64") == 0
	      || strcmp(lc, "netbsd") == 0 || strcmp(lc, "netbsdaout") == 0
	      || strcmp(lc, "netbsd15elf") == 0) {
		/* 4.3: as 4.2, plus the .fill location-counter fix in BOTH
		 * passes (4.2 advanced only pass 1).  4.3-Tahoe, 4.3-Reno, Net/2
		 * and 4.4BSD's VAX assembler are byte-compatible with 4.3 for
		 * every gate we model (their changes were targets/pcc/kernel/gas,
		 * not the 4.3-lineage VAX as -- 4.4 kept it in old/as).  OpenBSD/vax
		 * a.out is the same 4.3-lineage BSD a.out/nlist/reloc (its own as was
		 * gas, ELF from 5.4, but the a.out byte-format matches these gates).
		 * Ultrix (DEC's 4.2/4.3BSD-derived VAX Unix) uses the same
		 * 4.3-lineage BSD a.out/nlist/reloc, so it maps here too -- this
		 * is the one universe ld already knew but as did not. */
		feat_quad_integer = 1;
		feat_fill_dotp = 2;
		feat_new_float_directives = 1;
	}
	else {
		yyerror("Unknown --std=%s (use 32v, sys3, svr2, v8, v9, v10, bsd3, bsd40, bsd41, bsd41c, bsd42, bsd43, bsd43tahoe, bsd43reno, net1, net2, bsd44, bsd44lite1, bsd44lite2, ultrix, openbsd, openbsdelf, openbsd64, netbsd, netbsdaout, netbsd15elf, or 4bsd; period/historical spellings like 4.2, v7, tahoe, ucb are accepted too)", s);
		exit(1);
	}
}

void
initialize(void)
{
	if (signal(SIGINT, SIG_IGN) != SIG_IGN)
		signal(SIGINT, onintr);
	/*
	 *	Install symbols in the table
	 */
	symtabinit();
	syminstall();
	/*
	 *	Build the expression parser accelerator token sets
	 */
	buildtokensets();
}

void
zeroorigins(void)
{
	register int locindex;
	/*
	 *	Mark usedot: the first NLOC slots are for named text segments,
	 *	the next for named data segments.
	 */
	for (locindex = 0; locindex < NLOC; locindex++) {
		usedot[locindex].e_xtype = XTEXT;
		usedot[NLOC + locindex].e_xtype = XDATA;
		usedot[locindex].e_xvalue = 0;
		usedot[NLOC + locindex].e_xvalue = 0;
		usedot[locindex].e_yvalue = 0;
		usedot[NLOC + locindex].e_yvalue = 0;
	}
}

void
zerolocals(void)
{
	register int i;

	for (i = 0; i <= 9; i++) {
		lgensym[i] = 1;
		genref[i] = 0;
	}
}

void
i_pass1(void)
{
	if (useVM == 0) {
		size_t plen = strlen(tmpdirprefix);
		int n;

		/*
		 *	Build the <dir>/asXXXXXX template for mkstemp.  This was
		 *	three unchecked strcat calls into a 32-byte tmpn1, so a -t
		 *	directory of about 22 characters or more ran off the end of
		 *	it, and `-t ""' indexed tmpdirprefix[-1] while probing for a
		 *	trailing slash.  Both are reachable from the command line.
		 */
		n = snprintf(tmpn1, sizeof tmpn1, "%s%s%s", tmpdirprefix,
			     (plen && tmpdirprefix[plen - 1] == '/') ? "" : "/",
			     TMP_SUFFIX);

		if (n < 0 || (size_t)n >= sizeof tmpn1) {
			tmpn1[0] = '\0'; /* nothing for delete() to unlink */
			yyerror("-t directory is too long for a temporary file name");
			delexit();
		}
#ifdef vax
		mktemp(tmpn1);
		tmpfil = fopen(tmpn1, "w");
#else
		{
			/*
			 *	"w+", not "w": pass 2 rewinds this same
			 *	descriptor rather than reopening the file by
			 *	name (see i_pass2).  Reopening left a window in
			 *	which anything with write access to the
			 *	temporary directory could swap the path for a
			 *	symlink and choose what pass 2 read back --
			 *	and the interpass token stream is what drives
			 *	code generation.  The name is unpredictable, so
			 *	the window was narrow, but keeping the
			 *	descriptor closes it outright.
			 */
			int tfd = mkstemp(tmpn1);

			tmpfil = tfd < 0 ? NULL : fdopen(tfd, "w+");
		}

#endif
		if (tmpfil == NULL) {
			yyerror("Bad pass 1 temporary file for writing %s", tmpn1);
			delexit();
		}
	}

	inittmpfile();
	initijxxx();
}

void
pass1(void)
{
	register int i;

	passno = 1;
	dotp = &usedot[0];
	txtfil = (BFILE *)0;
	relfil = (struct relbufdesc *)0;

	if (ninfiles == 0) { /*take the input from stdin directly*/
		lineno = 1;
		dotsname = "<stdin>";

		yyparse();
	}
	else { /*we have the names tanked*/
		for (i = 0; i < ninfiles; i++) {
			new_dot_s(innames[i]);

			if (freopen(innames[i], "r", stdin) == NULL) {
				yyerror("Can't open source file %s\n",
					innames[i]);
				exit(2);
			}

			/* stdio is NOT used to read the input characters */
			/* we use read directly, into our own buffers */
			yyparse();
		}
	}

	closetmpfile(); /*kick out the last buffered intermediate text*/
}

void
testlocals(void)
{
	register int i;

	for (i = 0; i <= 9; i++) {
		if (genref[i])
			yyerror("Reference to undefined local label %df", i);
		lgensym[i] = 1;
		genref[i] = 0;
	}
}

void
pass1_5(void)
{
	sortsymtab();
#ifdef DEBUG
	if (debug)
		dumpsymtab();
#endif
	jxxxfix();
#ifdef DEBUG
	if (debug)
		dumpsymtab();
#endif
}

void
open_a_out(void)
{
	/*
	 *	Open up the a.out file now, and get set to build
	 *	up offsets into it for all of the various text,data
	 *	text relocation and data relocation segments.
	 */
	a_out_file = fopen(outfile, "w");

	if (a_out_file == NULL) {
		yyerror("Cannot create %s", outfile);
		delexit();
	}

	biofd = fileno(a_out_file);
	a_out_off = 0;
}

void
roundsegments(void)
{
	register int locindex;
	register long v;
	/*
	 *	round and assign text segment origins
	 *	the exec header always goes in usefile[0]
	 */
	tsize = 0;

	for (locindex = 0; locindex < NLOC; locindex++) {
		v = round(usedot[locindex].e_xvalue, FW);
		usedot[locindex].e_xvalue = tsize;

		if ((locindex == 0) || (v != 0)) {
			usefile[locindex] = (BFILE *)Calloc(1, sizeof(BFILE));
			bopen(usefile[locindex], a_out_off);

			if (locindex == 0)
				a_out_off = sizeof(struct exec);
		}
		else {
			usefile[locindex] = (BFILE *)-1;
		}

		tsize += v;
		a_out_off += v;
	}

	/*
	 *		Round and assign data segment origins.
	 */
	datbase = round(tsize, feat_datbase_mask);

	for (locindex = 0; locindex < NLOC; locindex++) {
		v = round(usedot[NLOC + locindex].e_xvalue, FW);
		usedot[NLOC + locindex].e_xvalue = datbase + dsize;

		if (v != 0) {
			usefile[NLOC + locindex] = (BFILE *)Calloc(1, sizeof(BFILE));
			bopen(usefile[NLOC + locindex], a_out_off);
		}
		else {
			usefile[NLOC + locindex] = (BFILE *)-1;
		}

		dsize += v;
		a_out_off += v;
	}

	/*
	 *	The a.out header records each segment size in a 32-bit field, and
	 *	the VAX these objects are for has a 32-bit address space, so a
	 *	segment at or past 4 GiB cannot be represented either way.  The
	 *	sizes are accumulated in the host's 64-bit long, and assigning
	 *	one straight into hdr.a_text truncated it silently: a source
	 *	asking for 4 GiB of .space produced an object whose header
	 *	claimed 4 bytes of text while the file held 4 GiB, exit status 0
	 *	and no diagnostic.  Refuse it here, which is before pass 2 writes
	 *	any of that out.
	 */
	if (tsize > 0xffffffffUL || dsize > 0xffffffffUL) {
		yyerror("Segment too large for a 32-bit a.out (text %lu, data %lu bytes)",
			(unsigned long)tsize, (unsigned long)dsize);
		delexit();
	}

	/*
	 *	Assign final values to symbols
	 */
	hdr.a_bss = dsize;
	freezesymtab(); /* this touches hdr.a_bss */
	stabfix();
	/*
	 *	Set up the relocation information "files" to
	 *	be zero; outrel takes care of the rest
	 */
	for (locindex = 0; locindex < NLOC + NLOC; locindex++) {
		rusefile[locindex] = (struct relbufdesc *)0;
	}
}

void
build_hdr(void)
{
	/*
	 *	Except for the text and data relocation sizes,
	 *	calculate the final values for the header
	 *
	 *	Write out the initial copy; we to come
	 *	back later and patch up a_trsize and a_drsize,
	 *	and overwrite this first version of the header.
	 */
	hdr.a_magic = (magicoverride >= 0) ? (int)magicoverride
		      : feat_nmagic	   ? NMAGIC
					   : MAGIC;
	hdr.a_text = tsize;
	hdr.a_data = dsize;
	hdr.a_bss -= dsize;
	hdr.a_syms = sizesymtab(); /* Does not include string pool length */
	hdr.a_entry = 0;
	hdr.a_trsize = 0;
	hdr.a_drsize = 0;

	bwrite((char *)&hdr, sizeof(hdr), usefile[0]);
}

void
i_pass2(void)
{
	if (useVM == 0) {
		/*
		 *	Rewind the descriptor pass 1 wrote through instead of
		 *	reopening tmpn1 by name; see the mkstemp call in i_pass1.
		 *	The token stream is read with plain read(2) on this fd
		 *	(readTEST in asscan.c), so seeking it is all that a
		 *	reopen ever achieved.
		 */
		if (fflush(tmpfil) != 0 || lseek(fileno(tmpfil), (off_t)0, SEEK_SET) < 0) {
			yyerror("Bad pass 2 temporary file for reading %s", tmpn1);
			delexit();
		}
	}
}

void
pass2(void)
{
#ifdef DEBUG
	if (debug)
		printf("\n\n\n\t\tPASS 2\n\n\n\n");
#endif /* DEBUG */
	passno = 2;
	lineno = 1;
	dotp = &usedot[0];
	txtfil = usefile[0]; /* already opened (always!) */
	relfil = 0;	     /* outrel takes care of the rest */
	initoutrel();

	inittmpfile();

	yyparse();

	closetmpfile();
}

void
fillsegments(void)
{
	int locindex;
	/*
	 *	Round text and data segments to FW by appending zeros
	 */
	for (locindex = 0; locindex < NLOC + NLOC; locindex++) {
		if (usefile[locindex]) {
			txtfil = usefile[locindex];
			dotp = &usedot[locindex];
			while (usedot[locindex].e_xvalue & FW)
				outb(0);
		}
	}
}

void
reloc_syms(void)
{
	u_long closerelfil();
	/*
	 *	Move the relocation information to a.out
	 *	a_out_off is the offset so far:
	 *	exec + text segments + data segments
	 */
	relocfile = (BFILE *)Calloc(1, sizeof(BFILE));
	bopen(relocfile, a_out_off);
	a_out_off += closeoutrel(relocfile);

	hdr.a_trsize = trsize;
	hdr.a_drsize = drsize;

	if (readonlydata) {
		hdr.a_text += hdr.a_data;
		hdr.a_data = 0;
		hdr.a_trsize += hdr.a_drsize;
		hdr.a_drsize = 0;
	}

	/*
	 *	Output the symbol table
	 *	and if FLEXNAMES is set, the string pool
	 */
	symwrite(relocfile);
}

void
fix_a_out(void)
{
	if (lseek(fileno(a_out_file), 0L, 0) < 0)
		yyerror("Reposition for header rewrite fails");

	if (write(fileno(a_out_file), (char *)&hdr, sizeof(struct exec)) < 0)
		yyerror("Rewrite of header fails");
}

/* SIGINT handler.  delexit() takes no argument and is called directly from
 * a dozen places, so the handler is a wrapper rather than delexit itself --
 * calling a void(void) through a void(int) pointer is undefined. */
static void
onintr(int sig)
{
	(void)sig;
	delexit();
}

/*
 *	Read the a.out just written, convert it, and put the ELF back in its
 *	place.  Failure leaves the a.out alone and says so: half a conversion
 *	is worse than none, and the a.out is a perfectly good object.
 */
static void
to_elf(const char *path)
{
	struct stat sb;
	FILE *f = fopen(path, "rb");
	unsigned char *d;
	struct vo_exec e;
	long n;

	if (!f || stat(path, &sb) != 0) {
		yyerror("-melf: cannot reread %s", path);
		return;
	}

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
		yyerror("-melf: short read on %s", path);
		fclose(f);
		free(d);
		return;
	}

	fclose(f);

	if (!vo_detect(d, n, &e) || e.fmt == VO_ELF32
	    || vax_write_elf(d, n, &e, path, &sb) != 0)
		yyerror("-melf: cannot convert %s", path);

	free(d);
}

void
delexit(void)
{
	delete ();

	if (passno == 2) {
		unlink(outfile);
	}

	exit(1);
}

void delete(void)
{
	if (useVM == 0 || tmpn1[0])
		unlink(tmpn1);
}

void
sawabort(void)
{
	while (fillinbuffer() != (char *)0)
		continue;
	delete ();
	exit(1); /*although the previous pass will also exit non zero*/
}

/*
 * Formerly a K&R VARARGS1 that passed four never-declared (so implicitly int)
 * parameters straight through to yyerror.  Variadic now, like yyerror itself;
 * the message is rendered here so the forwarding call needs no va_list entry
 * point.
 */
_Noreturn void
panic(char *fmt, ...)
{
	char msg[512];

	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);

	yyerror("Assembler panic: bad internal data structure.");
	yyerror("%s", msg);
	delete ();
	abort();
}
