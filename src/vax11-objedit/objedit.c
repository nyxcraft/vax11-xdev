/*
 * vax11-objedit -- change header fields in place, in whichever personality the
 * file is.
 *
 * usage: vax11-objedit [--entry N] [--magic N] [--stamp N]
 *                      [--machine N] [--type N] [--osabi N] file ...
 *        vax11-objedit --show file ...
 *
 * The premise, from elfedit, is that some header fields can be changed without
 * touching anything else: the byte is in a known place, nothing is computed
 * from it, and writing a new value leaves the file consistent.
 *
 * The interesting part across these formats is which fields are NOT like that.
 *
 *   a_entry, a_stamp, e_machine, e_type, e_osabi   safe.  Nothing in the file
 *           is located through them.
 *
 *   a_magic BETWEEN 0407 and 0410   safe.  Both put the text at offset 32, so
 *           the change is genuinely one field.
 *
 *   a_magic TO OR FROM 0413         NOT safe, and refused.  A 0413 object
 *           begins its text at 1024, not 32, so changing the magic moves every
 *           byte after the header.  Writing just the field leaves a file whose
 *           header says one layout and whose contents are the other -- which
 *           reads as a valid object and disassembles as rubbish.  Converting
 *           it properly means rewriting the file, which is vax11-objcopy's job.
 *
 * That distinction is the whole reason this is a separate tool from objcopy
 * rather than a flag on it: everything here is a poke, and a poke that would
 * relocate the file is not one.
 *
 * --show only reads, so it opens the file read-only and works on a file it may
 * not write.  A field asked for that does not belong to the file's format
 * (--machine on an a.out, --magic on an ELF) is reported and skipped, and makes
 * the exit status nonzero -- a requested edit that did not happen is not a
 * success -- while any applicable edits in the same run are still applied.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxobj.h"

static const char *Prog = "vax11-objedit";
static long Entry = -1, Magic = -1, Stamp = -1, Machine = -1, Etype = -1, Osabi = -1;
static int Show;

static void
ple32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static void
ple16(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
}

static int
edit(const char *path)
{
	struct stat sb;
	FILE *f;
	unsigned char *d;
	struct vo_exec e;
	long n;
	int dirty = 0, badflag = 0;

	/* --show only reads, so open read-only for it -- otherwise a read-only
	 * file (a system binary, or anything not owned) could not be inspected,
	 * which no other reader here requires. */
	if (stat(path, &sb) != 0 || !(f = fopen(path, Show ? "rb" : "r+b"))) {
		fprintf(stderr, "%s: %s: %s\n", Prog, path, strerror(errno));
		return 1;
	}

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
		fprintf(stderr, "%s: %s: read failed\n", Prog, path);
		fclose(f);
		return 1;
	}

	if (!vo_detect(d, n, &e)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, path);
		fclose(f);
		free(d);
		return 1;
	}

	if (Show) {
		printf("%s: %s\n", path, vo_fmt_name(e.fmt));

		if (e.fmt == VO_ELF32)
			printf("  e_type %u  e_machine %u  e_osabi %u  "
			       "e_entry 0x%08x\n",
			       vo_le16(d + 16), e.machine, d[7], e.entry);
		else
			printf("  a_magic 0%o  a_stamp 0x%04x  a_entry 0x%08x  "
			       "text at %ld\n",
			       e.magic, e.stamp, e.entry, e.txtoff);

		fclose(f);
		free(d);
		return 0;
	}

	if (e.fmt == VO_ELF32) {
		if (Machine >= 0)
			ple16(d + 18, (uint32_t)Machine), dirty = 1;

		if (Etype >= 0)
			ple16(d + 16, (uint32_t)Etype), dirty = 1;

		if (Osabi >= 0)
			d[7] = (unsigned char)Osabi, dirty = 1;

		if (Entry >= 0)
			ple32(d + 24, (uint32_t)Entry), dirty = 1;

		if (Magic >= 0 || Stamp >= 0) {
			fprintf(stderr, "%s: %s: --magic and --stamp are a.out "
				"fields; ELF has neither\n", Prog, path);
			badflag = 1; /* a requested edit could not be applied */
		}
	}
	else {
		if (Magic >= 0) {
			long from = (long)e.magic, to = Magic;

			if (vo_badmag((uint32_t)to)) {
				fprintf(stderr, "%s: %s: 0%lo is not a magic "
					"(want 0407, 0410 or 0413)\n", Prog,
					path, to);
				fclose(f);
				free(d);
				return 1;
			}

			/* The refusal this tool exists to make.  0413 puts the
			 * text at 1024 where the others put it at 32, so this
			 * would be a layout change wearing a field change's
			 * clothes -- and the result reads as a valid object. */
			if ((from == 0413) != (to == 0413)) {
				fprintf(stderr, "%s: %s: refusing 0%lo -> 0%lo: "
					"0413 starts its text at 1024 and the "
					"others at 32, so this moves every byte "
					"after the header.  Use vax11-objcopy, "
					"which rewrites the file.\n",
					Prog, path, from, to);
				fclose(f);
				free(d);
				return 1;
			}

			if (e.fmt == VO_AOUT_BSD)
				ple32(d, (uint32_t)to);
			else
				ple16(d, (uint32_t)to);

			dirty = 1;
		}

		if (Stamp >= 0) {
			if (e.fmt != VO_AOUT_SYS3) {
				fprintf(stderr, "%s: %s: a_stamp is a System III "
					"field; in a BSD header those two bytes "
					"are the top half of the magic\n",
					Prog, path);
				fclose(f);
				free(d);
				return 1;
			}

			ple16(d + 2, (uint32_t)Stamp);
			dirty = 1;
		}

		if (Entry >= 0)
			ple32(d + 20, (uint32_t)Entry), dirty = 1;

		if (Machine >= 0 || Etype >= 0 || Osabi >= 0) {
			fprintf(stderr, "%s: %s: --machine, --type and --osabi "
				"are ELF fields\n", Prog, path);
			badflag = 1; /* a requested edit could not be applied */
		}
	}

	if (dirty) {
		rewind(f);

		if (fwrite(d, 1, (size_t)n, f) != (size_t)n) {
			fprintf(stderr, "%s: %s: write failed\n", Prog, path);
			fclose(f);
			free(d);
			return 1;
		}
	}

	fclose(f);
	free(d);
	return badflag; /* nonzero if a cross-format field was asked for and skipped */
}

int
main(int argc, char **argv)
{
	int i = 1, rc = 0;

	for (; i < argc && argv[i][0] == '-'; i++) {
		const char *a = argv[i];

		if (!strcmp(a, "--show"))
			Show = 1;
		else if (!strcmp(a, "--entry") && i + 1 < argc)
			Entry = strtol(argv[++i], NULL, 0);
		else if (!strcmp(a, "--magic") && i + 1 < argc)
			Magic = strtol(argv[++i], NULL, 0);
		else if (!strcmp(a, "--stamp") && i + 1 < argc)
			Stamp = strtol(argv[++i], NULL, 0);
		else if (!strcmp(a, "--machine") && i + 1 < argc)
			Machine = strtol(argv[++i], NULL, 0);
		else if (!strcmp(a, "--type") && i + 1 < argc)
			Etype = strtol(argv[++i], NULL, 0);
		else if (!strcmp(a, "--osabi") && i + 1 < argc)
			Osabi = strtol(argv[++i], NULL, 0);
		else {
			fprintf(stderr, "usage: %s [--entry N] [--magic N] "
				"[--stamp N] [--machine N] [--type N] "
				"[--osabi N] file ...\n       %s --show file ...\n",
				Prog, Prog);
			return 2;
		}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [--show] [--entry N] ... file ...\n",
			Prog);
		return 2;
	}

	for (; i < argc; i++)
		rc |= edit(argv[i]);

	return rc;
}
