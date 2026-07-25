/* libFuzzer target for the guest-image parsers (apsim_loadparse.c) -- apsim's
 * highest-value hostile-input boundary: a guest-supplied a.out / ELF32-VAX image
 * with attacker-chosen sizes and offsets, which the loader trusts enough to copy
 * into guest memory.
 *
 * It feeds arbitrary bytes to parse_aout and parse_elf and asserts the contract
 * a LOAD_OK result promises the loader:
 *   - every byte the loader will copy -- toff..toff+text+data for a.out, and
 *     each PT_LOAD's off..off+filesz -- lies within the input buffer, so the
 *     loader's guest_write(vaddr, buf+off, filesz) can never read out of bounds;
 *   - p_filesz <= p_memsz;
 *   - the PT_INTERP path is NUL-terminated.
 * ASan/UBSan catch any memory error inside the parser itself; the assertions
 * catch a parser that returns OK for an image whose offsets escape the buffer.
 *
 * Built two ways (see the tests/fuzz Makefile targets in ../../Makefile):
 *   make fuzz        clang -fsanitize=fuzzer,address,undefined  (coverage-guided)
 *   make fuzz-smoke  cc    -fsanitize=address,undefined -DSTANDALONE  (corpus replay)
 */

#include "apsim_loadparse.h"
#include <assert.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const unsigned char *data, size_t size);

int
LLVMFuzzerTestOneInput(const unsigned char *data, size_t size)
{
	struct aout_image ai;
	struct elf_image ei;

	if (parse_aout(data, size, &ai) == LOAD_OK)
		assert((uint64_t)ai.toff + ai.text + ai.data <= (uint64_t)size);

	if (parse_elf(data, size, 0, &ei) == LOAD_OK) {
		int s;

		assert(ei.nseg >= 0 && ei.nseg <= LOAD_MAX_SEG);

		for (s = 0; s < ei.nseg; s++) {
			assert(ei.seg[s].filesz <= ei.seg[s].memsz);

			/* the loader only reads when filesz > 0 (bss tail is zero-fill) */
			if (ei.seg[s].filesz)
				assert((uint64_t)ei.seg[s].off + ei.seg[s].filesz <= (uint64_t)size);
		}

		if (ei.has_interp)
			assert(memchr(ei.interp, 0, sizeof ei.interp) != 0);
	}

	/* also exercise the nonzero-base (ET_DYN interpreter) path */
	parse_elf(data, size, 0x70000000u, &ei);

	return 0;
}

#ifdef STANDALONE
/* Minimal driver so the same target replays a corpus under ASan without
 * libFuzzer: each argv is a file fed once through the target. */
#include <stdio.h>
#include <stdlib.h>

int
main(int argc, char **argv)
{
	int i, n = 0;

	for (i = 1; i < argc; i++) {
		FILE *f = fopen(argv[i], "rb");
		long sz;
		unsigned char *b;

		if (!f) {
			perror(argv[i]);
			continue;
		}

		if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0) {
			fclose(f);
			continue;
		}

		rewind(f);
		b = malloc((size_t)sz ? (size_t)sz : 1);

		if (b && fread(b, 1, (size_t)sz, f) == (size_t)sz) {
			LLVMFuzzerTestOneInput(b, (size_t)sz);
			n++;
		}

		free(b);
		fclose(f);
	}

	printf("fuzz-smoke: replayed %d corpus input(s) with no crash\n", n);
	return 0;
}
#endif
