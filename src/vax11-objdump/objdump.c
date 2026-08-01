/*
 * vax11-objdump -- show what is in a VAX object or archive, in whichever
 * personality it was built by.
 *
 * usage: vax11-objdump [-a] [-f] [-h] [-t] [-r] [-d] [-x] file ...
 *          -a  archive member headers      -f  the (exec/ELF) header
 *          -h  the segments/sections        -t  the symbol table
 *          -r  relocation                  -x  all of the above
 *          -d  disassemble (a.out; runs vax11-das)
 *
 * Both a.out flavours and ELF32-VAX are dumped through the shared vaxobj.h
 * model, so the symbol type letters agree with nm; the ELF relocation, which no
 * other tool here prints, is decoded too.  The raw field-by-field view belongs
 * to vax11-objread; this is the normalised, friendly one.
 *
 * The built-in disassembly (-d) is a.out only, and by delegation: vax11-das
 * already decodes from the same shared operand model, and a second decoder that
 * drifted from it would be worse than none.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-objdump";
static int Aflag, Fflag, Hflag, Tflag, Rflag, Dflag;
static char Daspath[1200];

/* Find vax11-das.  It sits beside this binary in a build tree, which is the
 * case that matters; $VAX11_DAS overrides for anyone who has moved it, and the
 * PATH is the last resort.  Located rather than assumed, because a disassembly
 * silently missing is worse than one that fails loudly. */
static void
find_das(const char *argv0)
{
	const char *env = getenv("VAX11_DAS");
	const char *slash;

	if (env && *env) {
		snprintf(Daspath, sizeof Daspath, "%s", env);
		return;
	}

	slash = strrchr(argv0, '/');

	if (slash) {
		snprintf(Daspath, sizeof Daspath, "%.*s/vax11-das",
			 (int)(slash - argv0), argv0);

		if (!access(Daspath, X_OK))
			return;
	}

	snprintf(Daspath, sizeof Daspath, "vax11-das");
}

/* Hand the file to vax11-das in its objdump-compatible mode and pass the
 * result through.  Not a second decoder: there is exactly one, and this is the
 * reason objdump has no -d of its own to drift from it.  das's own banner
 * lines are dropped -- objdump has already printed its header.
 *
 * das is spawned with a real argument vector via fork/execlp -- no shell -- so
 * a pathname or $VAX11_DAS containing quotes or shell metacharacters is passed
 * through literally and cannot be interpreted.  (execlp keeps the historical
 * PATH search for a bare "vax11-das"; an absolute/relative path is used as-is.) */
static void
disassemble(const char *path)
{
	int fds[2];
	pid_t pid;
	int status;
	FILE *p;
	char line[1024];

	if (pipe(fds) != 0) {
		fprintf(stderr, "%s: cannot run %s\n", Prog, Daspath);
		return;
	}
	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "%s: cannot run %s\n", Prog, Daspath);
		close(fds[0]);
		close(fds[1]);
		return;
	}
	if (pid == 0) {			/* child: stdout -> pipe, exec das (no shell) */
		close(fds[0]);
		if (fds[1] != STDOUT_FILENO) {
			dup2(fds[1], STDOUT_FILENO);
			close(fds[1]);
		}
		execlp(Daspath, Daspath, "-O", path, (char *)NULL);
		_exit(127);
	}
	close(fds[1]);
	p = fdopen(fds[0], "r");
	if (!p) {
		fprintf(stderr, "%s: cannot run %s\n", Prog, Daspath);
		close(fds[0]);
		waitpid(pid, &status, 0);
		return;
	}

	printf("\nDisassembly of section .text:\n");

	while (fgets(line, sizeof line, p))
		if (line[0] != ';' && strncmp(line, ".text", 5)
		    && strncmp(line, ".data", 5))
			fputs(line, stdout);

	fclose(p);
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status)
	    || WEXITSTATUS(status) != 0)
		fprintf(stderr, "%s: %s failed on %s\n", Prog, Daspath, path);
}

/* ---- ELF dump ---------------------------------------------------------- *
 * The same normalised job the a.out path does, for ELF32-VAX: the header, the
 * sections (objdump's flag words), the symbol table (through the shared reader,
 * so the type letters agree with nm), and the relocation -- which no other tool
 * here shows.  The raw field-by-field view is vax11-objread's; this is the
 * friendly one.
 */
static const char *
elf_etype(uint32_t t)
{
	switch (t) {
	case 1:	 return "REL";
	case 2:	 return "EXEC";
	case 3:	 return "DYN";
	case 4:	 return "CORE";
	default: return "?";
	}
}

/* VAX ELF relocation types (named, because "R_VAX_JMP_SLOT setvbuf" says what
 * "0x15 sym 1" does not). */
static const char *
elf_reloc(uint32_t t)
{
	switch (t) {
	case 0:	 return "R_VAX_NONE";
	case 1:	 return "R_VAX_32";
	case 2:	 return "R_VAX_16";
	case 3:	 return "R_VAX_8";
	case 4:	 return "R_VAX_PC32";
	case 5:	 return "R_VAX_PC16";
	case 6:	 return "R_VAX_PC8";
	case 7:	 return "R_VAX_GOT32";
	case 13: return "R_VAX_PLT32";
	case 19: return "R_VAX_COPY";
	case 20: return "R_VAX_GLOB_DAT";
	case 21: return "R_VAX_JMP_SLOT";
	case 22: return "R_VAX_RELATIVE";
	default: return "R_VAX_?";
	}
}

static const char *
elf_secname(const unsigned char *d, long n, const struct vo_exec *e, long idx)
{
	static char b[64];
	long ss, stroff, sh, k = 0;
	uint32_t nmo;

	b[0] = 0;

	if (e->shstrndx <= 0 || e->shstrndx >= e->shnum)
		return b;

	ss = e->shoff + e->shstrndx * e->shentsize;

	if (ss + VO_SHDRSZ > n)
		return b;

	stroff = (long)vo_le32(d + ss + 16);
	sh = e->shoff + idx * e->shentsize;

	if (sh + VO_SHDRSZ > n)
		return b;

	nmo = vo_le32(d + sh);

	while (stroff + (long)nmo + k < n && d[stroff + nmo + k]
	       && k < (long)sizeof b - 1)
		b[k] = (char)d[stroff + nmo + k], k++;

	b[k] = 0;
	return b;
}

/* Section attributes in objdump's words, from sh_type and sh_flags. */
static const char *
elf_secflags(uint32_t ty, uint32_t fl, uint32_t sz)
{
	static char b[80];

	b[0] = 0;

	if (ty != 0 && ty != VO_SHT_NOBITS && sz)
		strcat(b, "CONTENTS ");
	if (fl & VO_SHF_ALLOC)
		strcat(b, "ALLOC ");
	if ((fl & VO_SHF_ALLOC) && ty != VO_SHT_NOBITS)
		strcat(b, "LOAD ");
	if (ty == 4 || ty == 9) /* RELA / REL */
		strcat(b, "RELOC ");
	if ((fl & VO_SHF_ALLOC) && !(fl & VO_SHF_WRITE))
		strcat(b, "READONLY ");
	if (fl & VO_SHF_EXECINSTR)
		strcat(b, "CODE ");
	else if (fl & VO_SHF_WRITE)
		strcat(b, "DATA ");

	if (b[0] && b[strlen(b) - 1] == ' ')
		b[strlen(b) - 1] = 0;

	return b;
}

static void
elf_dump(const unsigned char *d, long n, const struct vo_exec *e)
{
	long i;

	if (Fflag) {
		uint32_t ty = vo_le16(d + 16);

		printf("\nelf header:\n");
		printf("  type      %u  (%s)\n", ty, elf_etype(ty));
		printf("  machine   %u%s\n", e->machine,
		       e->machine == VO_EM_VAX ? "  (EM_VAX)" : "");
		printf("  entry     0x%08x\n", e->entry);
		printf("  sections  %ld   program headers %ld\n", e->shnum,
		       e->phnum);
	}

	if (Hflag && e->shoff) {
		printf("\nsections:\n");
		printf("  %-3s %-18s %-9s %-10s %-9s %s\n", "idx", "name", "size",
		       "vma", "file off", "flags");

		for (i = 0; i < e->shnum; i++) {
			long sh = e->shoff + i * e->shentsize;
			uint32_t ty, fl, addr, off, sz;

			if (sh + VO_SHDRSZ > n)
				break;

			ty = vo_le32(d + sh + 4);
			fl = vo_le32(d + sh + 8);
			addr = vo_le32(d + sh + 12);
			off = vo_le32(d + sh + 16);
			sz = vo_le32(d + sh + 20);

			printf("  %-3ld %-18s %08x  0x%08x %-9u %s\n", i,
			       elf_secname(d, n, e, i), sz, addr, off,
			       elf_secflags(ty, fl, sz));
		}
	}

	if (Tflag && e->syms) {
		long ns = vo_nsyms(e);

		printf("\nsymbols (%ld):\n", ns);

		for (i = 0; i < ns; i++) {
			struct vo_sym s;

			if (!vo_sym_at(d, n, e, i, &s) || !s.name[0])
				continue;

			printf("  %08x %c  %s\n", s.value,
			       vo_typechar_elf_sec(d, n, e, &s), s.name);
		}
	}

	if (Rflag && e->shoff) {
		for (i = 0; i < e->shnum; i++) {
			long sh = e->shoff + i * e->shentsize;
			long symoff = 0, stroff = 0, j;
			uint32_t ty, off, sz, link;

			if (sh + VO_SHDRSZ > n)
				break;

			ty = vo_le32(d + sh + 4);

			if (ty != 4) /* SHT_RELA */
				continue;

			off = vo_le32(d + sh + 16);
			sz = vo_le32(d + sh + 20);
			link = vo_le32(d + sh + 24);

			/* resolve names through the RELA section's own linked
			 * symbol table and that table's string table */
			if (link > 0 && link < (uint32_t)e->shnum) {
				long lsh = e->shoff + (long)link * e->shentsize;
				uint32_t sl = vo_le32(d + lsh + 24);

				symoff = (long)vo_le32(d + lsh + 16);

				if (sl > 0 && sl < (uint32_t)e->shnum)
					stroff = (long)vo_le32(d + e->shoff
						 + (long)sl * e->shentsize + 16);
			}

			printf("\nrelocation section %s (%u entries):\n",
			       elf_secname(d, n, e, i), sz / 12);

			for (j = 0; j + 12 <= (long)sz; j += 12) {
				uint32_t roff, rinfo, rsym, rtype;
				int32_t radd;
				const char *nm = "";

				if ((long)off + j + 12 > n)
					break;

				roff = vo_le32(d + off + j);
				rinfo = vo_le32(d + off + j + 4);
				radd = (int32_t)vo_le32(d + off + j + 8);
				rsym = rinfo >> 8;
				rtype = rinfo & 0xff;

				if (rsym && symoff && stroff) {
					long se = symoff + (long)rsym * VO_ELFSYMSZ;

					if (se + VO_ELFSYMSZ <= n) {
						uint32_t stn = vo_le32(d + se);

						if (stroff + (long)stn < n)
							nm = (const char *)d + stroff + stn;
					}
				}

				printf("  %08x  %-16s %s", roff, elf_reloc(rtype),
				       nm);

				if (radd)
					printf(" + 0x%x", (uint32_t)radd);

				putchar('\n');
			}
		}
	}
}

static void
dump_object(const unsigned char *d, long n, const char *file, const char *tag)
{
	struct vo_exec e;
	long i;

	if (!vo_detect(d, n, &e)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, tag ? tag : file);
		return;
	}

	printf("\n%s%s%s%s:     file format %s\n", file, tag ? "(" : "",
	       tag ? tag : "", tag ? ")" : "", vo_fmt_name(e.fmt));

	if (e.fmt == VO_ELF32) {
		elf_dump(d, n, &e);
		return;
	}

	if (Fflag) {
		printf("\nexec header:\n");
		printf("  magic     0%o%s\n", e.magic,
		       e.magic == 0407   ? " (OMAGIC, impure)"
		       : e.magic == 0410 ? " (NMAGIC, read-only text)"
					 : " (ZMAGIC, demand paged)");

		/* Only System III has this field; printing it unconditionally
		 * would invent one for BSD, where those two bytes are the top
		 * half of a 4-byte magic. */
		if (e.fmt == VO_AOUT_SYS3)
			printf("  stamp     0x%04x\n", e.stamp);

		printf("  entry     0x%08x\n", e.entry);
		printf("  text off  %ld%s\n", e.txtoff,
		       e.magic == 0413 ? "  (page-aligned by the format)" : "");
	}

	if (Hflag) {
		printf("\nsegments:\n");
		printf("  %-8s %10s %10s\n", "name", "size", "file off");
		printf("  %-8s %10u %10ld\n", "text", e.text, e.txtoff);
		printf("  %-8s %10u %10ld\n", "data", e.data,
		       e.txtoff + (long)e.text);
		printf("  %-8s %10u %10s\n", "bss", e.bss, "-");
		printf("  %-8s %10u %10ld\n", "symtab", e.syms, e.symoff);
		printf("  %-8s %10u %10ld\n", "text rel", e.trsize,
		       e.txtoff + (long)e.text + (long)e.data);
		printf("  %-8s %10u %10ld\n", "data rel", e.drsize,
		       e.txtoff + (long)e.text + (long)e.data + (long)e.trsize);
	}

	if (Tflag) {
		long ns = vo_nsyms(&e);

		printf("\nsymbols (%ld, %d bytes each%s):\n", ns,
		       e.fmt == VO_AOUT_BSD ? VO_NL_BSD : VO_NL_SYS3,
		       e.fmt == VO_AOUT_BSD ? ", names in a string table"
					    : ", names inline");

		for (i = 0; i < ns; i++) {
			struct vo_sym s;

			if (!vo_sym_at(d, n, &e, i, &s))
				continue;

			printf("  %08x %c  %-6s %s\n", s.value, vo_typechar(&s),
			       (s.type & VO_N_STAB) ? "debug" : "", s.name);
		}
	}

	if (Rflag) {
		long base = e.txtoff + (long)e.text + (long)e.data;
		int seg;

		for (seg = 0; seg < 2; seg++) {
			uint32_t sz = seg ? e.drsize : e.trsize;
			long off = seg ? base + (long)e.trsize : base;

			printf("\n%s relocation (%u entries):\n",
			       seg ? "data" : "text", sz / VO_RELSZ);

			for (i = 0; i + VO_RELSZ <= (long)sz; i += VO_RELSZ) {
				struct vo_reloc r;
				struct vo_sym s;

				if (off + i + VO_RELSZ > n)
					break;

				vo_reloc_at(d, off + i, &r);
				printf("  %08x  %s %d-byte%s", r.address,
				       r.pcrel ? "pcrel" : "abs  ",
				       1 << r.length, r.offset ? " off" : "");

				if (r.extern_ && vo_sym_at(d, n, &e,
							   (long)r.symbolnum, &s))
					printf("  extern %s\n", s.name);
				else if (r.extern_)
					printf("  extern #%u\n", r.symbolnum);
				else
					printf("  segment %u\n", r.symbolnum);
			}
		}
	}
}

int
main(int argc, char **argv)
{
	int i = 1;

	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		const char *o = argv[i] + 1;

		for (; *o; o++)
			switch (*o) {
			case 'a': Aflag = 1; break;
			case 'f': Fflag = 1; break;
			case 'h': Hflag = 1; break;
			case 't': Tflag = 1; break;
			case 'r': Rflag = 1; break;
			case 'd': Dflag = 1; break;
			case 'x': Aflag = Fflag = Hflag = Tflag = Rflag = 1; break;
			default:
				fprintf(stderr,
					"usage: %s [-adfhtrx] file ...\n", Prog);
				return 2;
			}
	}

	find_das(argv[0]);

	if (i >= argc || !(Aflag | Fflag | Hflag | Tflag | Rflag | Dflag)) {
		if (i < argc)
			Fflag = Hflag = 1; /* a bare invocation shows the shape */
		else {
			fprintf(stderr, "usage: %s [-adfhtrx] file ...\n", Prog);
			return 2;
		}
	}

	for (; i < argc; i++) {
		struct stat sb;
		FILE *f = fopen(argv[i], "rb");
		unsigned char *d;
		long n;

		if (!f || stat(argv[i], &sb) != 0) {
			fprintf(stderr, "%s: %s: %s\n", Prog, argv[i],
				strerror(errno));
			continue;
		}

		n = (long)sb.st_size;
		d = malloc((size_t)(n ? n : 1));

		if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
			fprintf(stderr, "%s: %s: read failed\n", Prog, argv[i]);
			fclose(f);
			continue;
		}

		fclose(f);

		if (n >= 8 && !memcmp(d, AR_MAGIC, AR_SMAGIC)) {
			long p = AR_SMAGIC;

			printf("In archive %s:\n", argv[i]);

			while (p + AR_HDRSZ <= n
			       && !memcmp(d + p + ARH_FMAG, AR_FMAG, 2)) {
				char nm[32], sz[11];
				long size;
				int k;

				memcpy(nm, d + p + ARH_NAME, AR_NAMELEN);
				nm[AR_NAMELEN] = 0;

				for (k = AR_NAMELEN - 1; k >= 0 && nm[k] == ' '; k--)
					nm[k] = 0;

				k = (int)strlen(nm);

				if (k > 1 && nm[k - 1] == '/')
					nm[k - 1] = 0;

				memcpy(sz, d + p + ARH_SIZE, 10);
				sz[10] = 0;
				size = strtol(sz, NULL, 10);

				if (size < 0 || p + AR_HDRSZ + size > n)
					break;

				if (Aflag)
					printf("  %-18s %8ld bytes at %ld\n", nm,
					       size, p + AR_HDRSZ);

				if (strcmp(nm, AR_BSD_SYM) && strcmp(nm, "/")
				    && strcmp(nm, "//"))
					dump_object(d + p + AR_HDRSZ, size,
						    argv[i], nm);

				p += AR_HDRSZ + AR_PAD(size);
			}
		}
		else {
			dump_object(d, n, argv[i], NULL);

			if (Dflag) {
				if (n >= 4 && d[0] == 0x7f && d[1] == 'E'
				    && d[2] == 'L' && d[3] == 'F')
					fprintf(stderr, "%s: %s: -d disassembles "
						"a.out; ELF is not supported "
						"(vax11-das is a.out only)\n",
						Prog, argv[i]);
				else
					disassemble(argv[i]);
			}
		}

		free(d);
	}

	return 0;
}
