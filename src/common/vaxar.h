/*
 * vaxar.h -- the archive formats a VAX toolchain has to read, in one place.
 *
 * `ar' changed shape three times under UNIX and DEC shipped two of the results,
 * so a cross-toolchain that wants to open a 1979 library and a 1990 one needs
 * all of them.  Every constant below was read out of a distribution's own
 * <ar.h> or off the front of a real archive; where the two disagreed the bytes
 * won.  See src/vax11-ar/README.md for which release each belongs to and how
 * the boundary was established.
 *
 *   AR_OLD       32V, System III, 3BSD.  A binary struct written straight to
 *                the file (System III's own libs are the PDP-11 variant of it,
 *                declined by name; V7 too).
 *   AR_PORTABLE  4.0BSD..4.3BSD (incl. Tahoe/Net-1/Reno/Quasijarus), Research
 *                UNIX 8-10, and every Ultrix.  The `!<arch>' form; long names
 *                truncated; symtab `__.SYMDEF' (built by ranlib, not ar).
 *   AR_BSDEXT    Net/2, 4.4BSD (Lite1/Lite2), NetBSD/vax a.out.  Portable, plus
 *                `#1/' for names over 16; symtab `__.SYMDEF' (the sorted variant
 *                `__.SYMDEF SORTED' is NetBSD/OpenBSD, post-4.4-Lite -- Lite2
 *                itself still wrote plain `__.SYMDEF').
 *   AR_SYSV1     System V R1.  The transitional `<ar>' magic.
 *   AR_SYSV      System V R2, NetBSD/vax ELF, and all OpenBSD/vax (GNU binutils).
 *                Portable, plus `/' names, a `//' string table, and a `/' symbol
 *                member whose counts/offsets are BIG-endian.  (SVR2 itself omits
 *                the `//' table and truncates to 16; the reader treats `//' as
 *                optional.)
 *
 * The awkward one is AR_OLD, because it is a C struct rather than a format:
 * what is on the disk is whatever the compiler laid out, so the padding is
 * part of the ABI.  On the VAX, `long ar_date' has to start on a longword
 * boundary and char[14] does not end on one, hence two bytes of padding after
 * the name and two more after the uid/gid pair:
 *
 *      0  char ar_name[14]
 *     14  (2 pad)
 *     16  long ar_date
 *     20  char ar_uid
 *     21  char ar_gid
 *     22  (2 pad)
 *     24  int  ar_mode
 *     28  long ar_size          -- 32 bytes total
 *
 * Confirmed against 3BSD's own lib/liba.a: magic 65 ff 00 00, then "rand.o"
 * padded to 14, a 1979 date, mode 0100755, size 162, and the member's 0410
 * a.out magic exactly 36 bytes in.  The same struct on a PDP-11 is 26 bytes
 * with 16-bit ints and a two-byte magic -- System III's shipped libraries are
 * that, not this -- which is why AR_OLD here is named for the VAX and not for
 * the era.
 */
#ifndef VAXAR_H
#define VAXAR_H

#include <stdint.h>

enum ar_fmt {
	AR_UNKNOWN = 0,
	AR_OLD,	     /* 32V, SysIII, 3BSD: binary header, magic 0177545 as an int */
	AR_PORTABLE, /* 4.0..4.3BSD, Research 8-10, all Ultrix: "!<arch>\n" */
	AR_BSDEXT,   /* Net/2, 4.4BSD, NetBSD a.out: portable + "#1/" long names */
	AR_SYSV1,    /* System V R1: "<ar>" -- AT&T's own pax calls it s5r1 */
	AR_SYSV	     /* SVR2, NetBSD ELF, OpenBSD: portable + "/" + "//" (big-endian) */
};

#define AR_OLD_MAGIC   0177545 /* the V7+ old magic, a 4-byte int on the VAX */
#define AR_OLD_MAGIC_V6 0177555 /* the 6th-Edition (pre-V7) magic; V7's arcv(1)
				 * converted 0177555 archives to 0177545.  It
				 * predates the VAX, so on a VAX toolchain it is
				 * only ever a foreign archive to be declined. */
#define AR_OLD_HDRSZ   32      /* the padded struct above */
#define AR_OLD_NAMELEN 14

#define AR_MAGIC     "!<arch>\n"
#define AR_SMAGIC    8
#define AR_FMAG	     "`\n"
#define AR_HDRSZ     60 /* 16 + 12 + 6 + 6 + 8 + 10 + 2 */
#define AR_NAMELEN   16
#define AR_SYSV1MAG  "<ar>"
#define AR_SYSV1MAGZ 4

#define AR_EFMT1 "#1/" /* 4.4BSD long-name prefix */

/* System V R1, the "<ar>" form.  Defined exactly in AT&T's own 5.0 archive
 * header (SVR2's src/cmd/sgs/unix_conv/common/5.0.ar.h, with the converter
 * arcv.c beside it): a fixed archive header once at the front, then a member
 * header per member, and every 4-byte field goes through sgetl()/sputl() --
 * AT&T's machine-independent accessors, which is to say BIG-endian, not the
 * VAX's own order.  That is one detail to get right: this is the one format
 * here whose integers are not in the byte order of the machine that wrote them.
 * The other is ar_syms: that header confirms it is the ENTRY COUNT ("number of
 * ar_sym entries"), NOT a byte size -- each entry a fixed 12 bytes. */
#define AR_S1_HDRSZ  28 /* magic[4] name[16] date[4] syms[4] */
#define AR_S1_MEMSZ  36 /* name[16] date[4] uid[4] gid[4] mode[4] size[4] */
#define AR_S1_SYMSZ  12 /* sym_name[8] sym_ptr[4] */
#define AR_S1_NAMLEN 16

/* System V R2's symbol directory is a member literally named "/", and its
 * counts and offsets are big-endian too -- the portable format changed how the
 * HEADERS are written without changing that. */
#define AR_SYSV_SYM  "/"
#define AR_SYSV_STR  "//"
#define AR_BSD_SYM   "__.SYMDEF"

/* The ASCII header, at its fixed offsets.  Fields are blank-padded and NOT
 * NUL-terminated -- reading one with strtol() straight out of the buffer works
 * only because a blank stops it, and writing one with sprintf() would plant a
 * NUL where the next field starts. */
#define ARH_NAME 0
#define ARH_DATE 16
#define ARH_UID	 28
#define ARH_GID	 34
#define ARH_MODE 40
#define ARH_SIZE 48
#define ARH_FMAG 58

/* One member, normalised across the formats so a caller need not care which it
 * came from.  `name' is NUL-terminated with the format's own decoration
 * removed: trailing blanks for portable, the trailing "/" System V adds, the
 * "#1/len" prefix 4.4BSD uses. */
struct ar_member {
	char	 name[256];
	long	 date;
	int	 uid, gid, mode;
	long	 size;	 /* the member's own bytes, excluding any padding */
	long	 offset; /* where those bytes start in the file */
	long	 next;	 /* where the next header starts */
	int	 is_symtab;
	int	 is_strtab;
};

/* A member is padded to an even offset in every one of these formats.  The pad
 * byte is not counted in ar_size, which is why the next header is at
 * offset + ((size + 1) & ~1) and not at offset + size. */
#define AR_PAD(n) (((n) + 1L) & ~1L)

/* Inline because src/common carries headers, not objects, and every tool that
 * reads an archive wants to name the format it found. */
static inline const char *
ar_fmt_name(enum ar_fmt f)
{
	switch (f) {
	case AR_OLD:	  return "old-vax";
	case AR_PORTABLE: return "bsd-portable";
	case AR_BSDEXT:	  return "bsd-extended";
	case AR_SYSV1:	  return "sysv1";
	case AR_SYSV:	  return "sysv-portable";
	default:	  return "unknown";
	}
}

#endif /* VAXAR_H */
