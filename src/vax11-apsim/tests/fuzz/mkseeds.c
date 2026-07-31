/* Generate a small seed corpus of valid images for the loader fuzzer, so
 * libFuzzer starts from the shapes it needs to mutate (a.out OMAGIC/NMAGIC,
 * static ELF32-VAX, dynamic ELF with PT_INTERP) instead of rediscovering the
 * magics from scratch.  Each seed is self-checked with the very parser the
 * fuzzer drives -- a generator that emitted an invalid "seed" would fail here.
 *
 * Usage: mkseeds <corpus-dir>   (default "corpus").  Built with plain cc.
 */

#include "apsim_loadparse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

static void
put32(unsigned char *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

static void
put16(unsigned char *p, uint16_t v)
{
	p[0] = v;
	p[1] = v >> 8;
}

static void
writef(const char *dir, const char *name, const unsigned char *b, size_t n)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof path, "%s/%s", dir, name);
	f = fopen(path, "wb");

	if (!f) {
		perror(path);
		exit(1);
	}

	fwrite(b, 1, n, f);
	fclose(f);
}

int
main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : "corpus";
	unsigned char buf[2048];
	struct aout_image ai;
	struct elf_image ei;

	/* --- a.out OMAGIC: 32-byte header + 8 text bytes --- */
	memset(buf, 0, sizeof buf);
	put32(buf + 0, 0407); /* magic OMAGIC */
	put32(buf + 4, 8);    /* text */
	buf[32] = 0xbc;       /* chmk ... (content irrelevant to the parser) */
	buf[33] = 0x01;
	assert(parse_aout(buf, 40, &ai) == LOAD_OK);
	writef(dir, "aout_omagic", buf, 40);

	/* --- a.out NMAGIC: text=8, data=8 --- */
	memset(buf, 0, sizeof buf);
	put32(buf + 0, 0410); /* magic NMAGIC */
	put32(buf + 4, 8);    /* text */
	put32(buf + 8, 8);    /* data */
	assert(parse_aout(buf, 48, &ai) == LOAD_OK);
	writef(dir, "aout_nmagic", buf, 48);

	/* --- a.out MID-tagged (NetBSD/OpenBSD): the first longword is the
	 * BIG-ENDIAN midmag htobe32(MID_VAX<<16 | ZMAGIC), the 32-byte header
	 * maps as the head of the text segment (toff 0), image loads at 0x1000 --- */
	memset(buf, 0, sizeof buf);
	buf[0] = 0x00; buf[1] = 0x96; buf[2] = 0x01; buf[3] = 0x0b;
	put32(buf + 4, 40);   /* a_text counts the header */
	buf[32] = 0xbc; buf[33] = 0x01;
	assert(parse_aout(buf, 40, &ai) == LOAD_OK && ai.midtag && ai.txtaddr == 4096);
	writef(dir, "aout_midtag", buf, 40);

	/* --- ELF32-VAX static: ehdr(52) + one PT_LOAD phdr(32) --- */
	memset(buf, 0, sizeof buf);
	buf[0] = 0x7f; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
	buf[4] = 1; /* ELFCLASS32 */
	buf[5] = 1; /* ELFDATA2LSB */
	buf[6] = 1; /* EV_CURRENT */
	put16(buf + 16, 2);      /* e_type ET_EXEC */
	put16(buf + 18, 75);     /* e_machine EM_VAX */
	put32(buf + 20, 1);      /* e_version */
	put32(buf + 24, 0x1000); /* e_entry */
	put32(buf + 28, 52);     /* e_phoff */
	put16(buf + 40, 52);     /* e_ehsize */
	put16(buf + 42, 32);     /* e_phentsize */
	put16(buf + 44, 1);      /* e_phnum */
	put32(buf + 52 + 0, 1);       /* p_type PT_LOAD */
	put32(buf + 52 + 8, 0x1000);  /* p_vaddr */
	put32(buf + 52 + 16, 84);     /* p_filesz (whole file) */
	put32(buf + 52 + 20, 0x2000); /* p_memsz */
	put32(buf + 52 + 24, 5);      /* p_flags R+X */
	assert(parse_elf(buf, 84, 0, &ei) == LOAD_OK);
	writef(dir, "elf_static", buf, 84);

	/* --- ELF32-VAX dynamic: PT_INTERP + PT_LOAD --- */
	{
		const char *interp = "/libexec/ld.elf_so";
		uint32_t ilen = (uint32_t)strlen(interp) + 1;
		uint32_t ioff = 52 + 2 * 32; /* just past the two phdrs */
		uint32_t flen = ioff + ilen;

		memset(buf, 0, sizeof buf);
		buf[0] = 0x7f; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
		buf[4] = 1; buf[5] = 1; buf[6] = 1;
		put16(buf + 16, 2); put16(buf + 18, 75); put32(buf + 20, 1);
		put32(buf + 24, 0x1000);
		put32(buf + 28, 52);
		put16(buf + 40, 52); put16(buf + 42, 32); put16(buf + 44, 2);
		put32(buf + 52 + 0, 3);       /* phdr0 PT_INTERP */
		put32(buf + 52 + 4, ioff);    /* p_offset */
		put32(buf + 52 + 16, ilen);   /* p_filesz */
		put32(buf + 52 + 20, ilen);   /* p_memsz */
		memcpy(buf + ioff, interp, ilen);
		put32(buf + 84 + 0, 1);       /* phdr1 PT_LOAD */
		put32(buf + 84 + 8, 0x1000);  /* p_vaddr */
		put32(buf + 84 + 16, flen);   /* p_filesz (whole file) */
		put32(buf + 84 + 20, 0x2000); /* p_memsz */
		assert(parse_elf(buf, flen, 0, &ei) == LOAD_OK && ei.has_interp);
		writef(dir, "elf_interp", buf, flen);
	}

	printf("mkseeds: wrote 5 seed image(s) to %s/\n", dir);
	return 0;
}
