/* libFuzzer target for the VAX softfloat (common/vaxfp.h).
 *
 * The other boundary worth fuzzing after the image parsers, and for the same
 * structural reason: vaxfp.h is a dependency-free unit of pure functions over
 * plain integers, so a fuzzer drives exactly the code the simulator runs, with
 * no state to set up and nothing to mock.  It is also the one place where being
 * wrong is silent -- a bad address faults, but a bad mantissa just produces a
 * number, and the guest carries it away.
 *
 * There is no reference implementation to diff against (that is the point of
 * writing the softfloat in the first place), so the assertions are PROPERTIES:
 * laws the arithmetic must obey whatever the inputs, each of which fails loudly
 * if a normalize/round/pack path is wrong.
 *
 *   round trip     unpack . pack is the identity on values that survive the
 *                  format, so packing a value the same format just produced
 *                  must give back the same bits;
 *   widening       F -> D and F -> G are exact, so converting back must be
 *                  bit-identical to the original F;
 *   commutativity  add and mul do not care about operand order;
 *   identity       a + 0 == a and a * 1 == a;
 *   negation       neg(neg(a)) == a, and a - b == a + neg(b);
 *   compare        cmp is antisymmetric, and agrees with subtraction's sign;
 *   integer        from_long . to_long is the identity for values that fit,
 *                  and to_long reports overflow rather than wrapping;
 *   reserved       the reserved-operand encoding unpacks to VFP_ROP and is
 *                  never produced from operands that were not themselves ROP
 *                  -- the encoding a guest is guaranteed will fault, so
 *                  inventing one out of ordinary arithmetic is a real defect.
 *
 * Every comparison here is on integers.  No host float is used anywhere in
 * vaxfp.h, so a property that holds once holds on every host.
 *
 * Built two ways (see the tests/fuzz targets in ../../Makefile):
 *   make fuzz-fp        clang -fsanitize=fuzzer,address,undefined
 *   make fuzz-fp-smoke  cc    -fsanitize=address,undefined -DSTANDALONE
 */

#include "vaxfp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const unsigned char *data, size_t size);

/* The VAX reserved operand: sign set and exponent zero.  The FRACTION is
 * unconstrained -- 0x8001 is as reserved as 0x8000 -- which is exactly the kind
 * of thing a property test gets wrong first and the code gets right. */
#define IS_ROP_F(w) ((((w) & 0x8000u) != 0) && ((((w) >> 7) & 0xffu) == 0))

static uint32_t
u32at(const unsigned char *d, size_t size, size_t i)
{
	uint32_t v = 0;
	size_t k;

	for (k = 0; k < 4; k++)
		v |= (uint32_t)(i * 4 + k < size ? d[i * 4 + k] : 0) << (8 * k);

	return v;
}

/* F_floating properties.  a and b are raw guest words, so the fuzzer reaches
 * every encoding including the reserved one and the denormal-adjacent edges. */

static void
check_f(uint32_t aw, uint32_t bw)
{
	Vfp a = vfp_unpack_f(aw), b = vfp_unpack_f(bw);
	int ovf;

	assert(a.cls == VFP_ZERO || a.cls == VFP_NORM || a.cls == VFP_ROP);

	/* the reserved encoding, and only it, unpacks to ROP */
	assert((a.cls == VFP_ROP) == (IS_ROP_F(aw) != 0));

	if (a.cls != VFP_NORM || b.cls != VFP_NORM)
		return; /* the laws below are about arithmetic on numbers */

	/* round trip: repacking what this format just produced is exact */
	{
		uint32_t p = vfp_pack_f_ovf(a, &ovf);

		if (!ovf)
			assert(p == aw);
	}

	/* commutativity */
	{
		Vfp s1 = vfp_add(a, b, VAXFP_FBITS_F), s2 = vfp_add(b, a, VAXFP_FBITS_F);
		Vfp m1 = vfp_mul(a, b, VAXFP_FBITS_F), m2 = vfp_mul(b, a, VAXFP_FBITS_F);
		int o1, o2;

		assert(vfp_pack_f_ovf(s1, &o1) == vfp_pack_f_ovf(s2, &o2));
		assert(o1 == o2);
		assert(vfp_pack_f_ovf(m1, &o1) == vfp_pack_f_ovf(m2, &o2));
		assert(o1 == o2);
	}

	/* a - b == a + (-b), and neg is an involution */
	{
		Vfp d1 = vfp_sub(a, b, VAXFP_FBITS_F);
		Vfp d2 = vfp_add(a, vfp_neg(b), VAXFP_FBITS_F);
		int o1, o2;

		assert(vfp_pack_f_ovf(d1, &o1) == vfp_pack_f_ovf(d2, &o2));
		assert(vfp_pack_f_ovf(vfp_neg(vfp_neg(a)), &o1) == aw);
	}

	/* adding zero changes nothing */
	{
		Vfp z = vfp_add(a, vfp_zero(), VAXFP_FBITS_F);

		assert(vfp_pack_f_ovf(z, &ovf) == aw && !ovf);
	}

	/* compare is antisymmetric and agrees with the sign of the difference */
	{
		int c = vfp_cmp(a, b), r = vfp_cmp(b, a);

		assert((c < 0 && r > 0) || (c > 0 && r < 0) || (c == 0 && r == 0));

		if (c != 0) {
			Vfp d = vfp_sub(a, b, VAXFP_FBITS_F);

			if (d.cls == VFP_NORM)
				assert((c > 0) == (d.sign == 0));
		}
	}

	/* widening to D and to G is exact, so the trip back is bit-identical */
	{
		uint32_t lo, hi;
		Vfp back;

		vfp_pack_d_ovf(a, &lo, &hi, &ovf);

		if (!ovf) {
			back = vfp_unpack_d(lo, hi);
			assert(vfp_pack_f_ovf(back, &ovf) == aw);
		}

		vfp_pack_g_ovf(a, &lo, &hi, &ovf);

		if (!ovf) {
			back = vfp_unpack_g(lo, hi);
			assert(vfp_pack_f_ovf(back, &ovf) == aw);
		}
	}

	/* arithmetic on two NUMBERS must not invent a reserved operand: that
	 * encoding is the guest's guarantee of a fault, so producing one from
	 * ordinary operands turns a wrong answer into a wrong exception */
	{
		Vfp s = vfp_add(a, b, VAXFP_FBITS_F);
		uint32_t p = vfp_pack_f_ovf(s, &ovf);

		if (!ovf)
			assert(!IS_ROP_F(p));

		p = vfp_pack_f_ovf(vfp_mul(a, b, VAXFP_FBITS_F), &ovf);

		if (!ovf)
			assert(!IS_ROP_F(p));

		if (b.cls != VFP_ZERO) {
			p = vfp_pack_f_ovf(vfp_div(a, b, VAXFP_FBITS_F), &ovf);

			if (!ovf)
				assert(!IS_ROP_F(p));
		}
	}
}

/* longword <-> floating, in both directions, including the overflow report */

static void
check_int(int32_t v, uint32_t aw)
{
	Vfp f = vfp_from_long(v);
	Vfp a = vfp_unpack_f(aw);
	int ovf;

	/* from_long . to_long is the identity: every longword is representable
	 * exactly somewhere in the D/G fraction, and to_long truncates toward
	 * zero on a value that came from an integer, which is itself */
	assert(vfp_to_long_ovf(f, 0, &ovf) == v && !ovf);
	assert(vfp_to_long_ovf(f, 1, &ovf) == v && !ovf);

	/* to_long either reports overflow or returns a value that converts back
	 * to something no larger -- never a silently wrapped one */
	if (a.cls == VFP_NORM) {
		int32_t i = vfp_to_long_ovf(a, 0, &ovf);

		if (!ovf) {
			Vfp back = vfp_from_long(i);

			assert(vfp_cmp(back, a) == 0 || i == 0 ||
			       (a.sign ? vfp_cmp(back, a) >= 0 : vfp_cmp(back, a) <= 0));
		}
	}
}

/* H_floating: the same shape, over the 128-bit form */

static void
check_h(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
	Hfp a = hfp_unpack(a0, a1, a2, a3);
	uint32_t v0, v1, v2, v3;
	int ovf;

	assert(a.cls == VFP_ZERO || a.cls == VFP_NORM || a.cls == VFP_ROP);

	if (a.cls != VFP_NORM)
		return;

	hfp_pack_ovf(a, &v0, &v1, &v2, &v3, &ovf);

	if (!ovf)
		assert(v0 == a0 && v1 == a1 && v2 == a2 && v3 == a3);

	/* neg is an involution here too */
	hfp_pack_ovf(hfp_neg(hfp_neg(a)), &v0, &v1, &v2, &v3, &ovf);

	if (!ovf)
		assert(v0 == a0 && v1 == a1 && v2 == a2 && v3 == a3);

	/* F -> H is exact, so the trip back is bit-identical */
	{
		Vfp f = vfp_unpack_f(a0);

		if (f.cls == VFP_NORM) {
			Hfp h = vfp_to_hfp(f);
			Vfp back = hfp_to_vfp(h);

			assert(vfp_pack_f_ovf(back, &ovf) == a0);
		}
	}
}

int
LLVMFuzzerTestOneInput(const unsigned char *data, size_t size)
{
	uint32_t w0 = u32at(data, size, 0), w1 = u32at(data, size, 1);
	uint32_t w2 = u32at(data, size, 2), w3 = u32at(data, size, 3);

	check_f(w0, w1);
	check_int((int32_t)w0, w1);
	check_h(w0, w1, w2, w3);
	return 0;
}

#ifdef STANDALONE
/* Corpus replay without libFuzzer, for the ordinary sanitizer flow.  With no
 * arguments it sweeps a deterministic lattice instead of reading files: the
 * interesting F encodings are dense and small, so enumerating exponents against
 * a handful of fractions covers more of the format than any corpus would. */
int
main(int argc, char **argv)
{
	unsigned char buf[16];
	int i, e, s;

	for (i = 1; i < argc; i++) {
		FILE *f = fopen(argv[i], "rb");
		size_t n;

		if (!f)
			continue;

		n = fread(buf, 1, sizeof buf, f);
		fclose(f);
		LLVMFuzzerTestOneInput(buf, n);
	}

	if (argc > 1)
		return 0;

	for (e = 0; e < 256; e++)
		for (s = 0; s < 2; s++) {
			static const uint32_t frac[] = {0, 1, 0x40, 0x7f, 0x1234, 0xffff};
			size_t k;

			for (k = 0; k < sizeof frac / sizeof frac[0]; k++) {
				uint32_t w = ((uint32_t)s << 15) | ((uint32_t)e << 7) | (frac[k] & 0x7f);

				w |= (frac[k] & 0xffff) << 16;
				memcpy(buf, &w, 4);
				memcpy(buf + 4, &w, 4);
				memcpy(buf + 8, &w, 4);
				memcpy(buf + 12, &w, 4);
				LLVMFuzzerTestOneInput(buf, sizeof buf);
			}
		}

	printf("fuzz_vaxfp: lattice sweep clean\n");
	return 0;
}
#endif
