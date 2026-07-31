#include "apsim.h"
#include "apsim_loadparse.h"

/* apsim_io.c -- the kernel-side data translators.  Sections below, in order:
 * guest<->host path/string translation, directory snapshotting, errno mapping,
 * stat/statvfs, sockets, termios, execve argument gathering, System V IPC
 * structure conversion, kqueue, and /proc scanning.  See 08-io-filesystem.md.
 */

/* ---- guest path & string translation ------------------------------------ *
 * hostpath*() map a guest pathname to a host path under APSIM_ROOT -- a
 * convenience remapping, NOT confinement (see 11-threat-model.md).  gstr()
 * reads a guest C string verbatim.  Foundational: most syscalls here and in
 * apsim_syscall.c resolve their path arguments through these.
 */

/* Re-root absolute symlinks: a guest tree extracted from a real distribution
 * is full of links like /usr/libexec/ld.elf_so -> /libexec/ld.elf_so, whose
 * targets must resolve under APSIM_ROOT (as chroot would), not on the host.
 * The host kernel handles relative links naturally; only an absolute target
 * needs rewriting.  Iterate for chains; give up (leave the path as-is) after
 * a few hops or on any non-link.
 */

static void
reroot_links(char *b, size_t bsz)
{
	char t[1024];
	ssize_t n;
	int hops;

	if (!Root)
		return;

	if (!strncmp(b, "/dev/", 5))
		return; /* host devices stay host devices --
			 * /dev/stdin itself is an absolute
			 * symlink (/proc/self/fd/0) that
			 * must resolve on the host
			 */

	for (hops = 0; hops < 8; hops++) {
		n = readlink(b, t, sizeof t - 1);

		if (n <= 0 || t[0] != '/')
			return;

		t[n] = 0;
		snprintf(b, bsz, "%s%s", Root, t);
	}
}

/* hostpath_nf: root-map WITHOUT resolving a final absolute symlink -- for the
 * l-family and link-manipulating syscalls (lstat/readlink/unlink/rename/...),
 * which must operate on the link itself; rerooting there would, e.g., make a
 * guest unlink() of a symlink delete its target.
 */

char *
hostpath_nf(uint32_t gva)
{
	static char bufs[4][2048];
	static int bi;
	char *b = bufs[bi = (bi + 1) & 3];
	char g[1024];
	int i = 0;

	while (i < 1023) {
		char c = rb(gva++);

		g[i++] = c;

		if (!c)
			break;
	}

	g[i] = 0;

	/* device files pass through to the host (the controlling terminal,
	 * /dev/null, etc.) rather than being rewritten under the guest root --
	 * curses/rogue open /dev/tty for their raw-mode terminal I/O
	 */

	if (!strncmp(g, "/dev/", 5))
		snprintf(b, 2048, "%s", g);
	else if (Root && g[0] == '/')
		snprintf(b, 2048, "%s%s", Root, g);
	else
		snprintf(b, 2048, "%s", g);

	return b;
}

char *
hostpath(uint32_t gva)
{
	char *b = hostpath_nf(gva);

	reroot_links(b, 2048);
	return b;
}

/* map a host-side C string through the same guest-root rule (loader paths
 * like a PT_INTERP's /libexec/ld.elf_so, which never sat in guest memory)
 */

char *
hostpath_s(const char *g)
{
	static char b[2048];

	if (!strncmp(g, "/dev/", 5))
		snprintf(b, 2048, "%s", g);
	else if (Root && g[0] == '/') {
		snprintf(b, 2048, "%s%s", Root, g);
		reroot_links(b, 2048);
	}
	else
		snprintf(b, 2048, "%s", g);

	return b;
}

/* read a guest C string verbatim (no root mapping); rotating buffers */

char *
gstr(uint32_t gva)
{
	static char bufs[2][1024];
	static int gi;
	char *b = bufs[gi ^= 1];
	int i = 0;

	while (i < 1023) {
		char c = rb(gva++);

		b[i++] = c;

		if (!c)
			break;
	}

	b[i] = 0;
	return b;
}

/* ---- directory reading -------------------------------------------------- *
 * Unix reads directories with read() on the directory fd -- but Linux refuses
 * read() on a directory, so at open() we snapshot the guest-visible directory
 * into the guest's on-disk format and serve read()/lseek() from it.  Two eras:
 *   V7/4.1 (default): fixed 16-byte records {u_short d_ino; char d_name[14]};
 *     a zero d_ino marks a free slot; names <=14, null-padded.
 *   4.2+ (APSIM_DIRFMT=4.2): variable `struct direct` {u_long d_ino; u_short
 *     d_reclen; u_short d_namlen; char d_name[]} in DIRBLKSIZ (512) blocks,
 *     entries never crossing a block (last entry's d_reclen fills to the end).
 */

#define DIRBLKSIZ 512

int Dir42; /* 0 = V7/4.1 16-byte, 1 = 4.2 struct direct */
int Dir44; /* 4.2 record shape, but d_namlen split into d_type + d_namlen */

/* Emulated-kernel era (VAX11_UNIVERSE): selects the few ABI defaults that aren't
 * already disambiguated by syscall number -- currently the directory format.
 * v7/3bsd/4.1 share one ABI (indistinguishable in a static binary); the real
 * split is <=4.1 vs >=4.2.  "auto" scans the text for 4.2-only syscalls.
 */

int Kern = 41, KernAuto, DirfmtExplicit;
int K44;      /* 4.4BSD: renumbered syscalls, 96-byte stat, d_type in dirent */
int Kopenbsd; /* OpenBSD/vax (2.7-5.8): 4.4-derived kernel, but OpenBSD renumbered the
	       * low table its own way (see the Kopenbsd remap in apsim_syscall.c) and
	       * adds getentropy/__tfork/__{get,set}_tcb.  a.out MID_VAX or ELF32 EM_VAX. */
int Kobsd64;  /* OpenBSD/vax 5.5-5.8: 64-bit time_t/ino_t (wider stat + timeval). */
int Knet2;    /* BSD Net/2: 4.4's low numbering, but before stat/lseek/mmap and
	       * friends moved into 188-204 -- so 4.3's shapes at 4.3's numbers
	       * for those, and 4.2's struct stat and struct direct throughout.
	       */
int K44lite2; /* Lite2 respells shmsys 171 as shmat/shmctl/shmdt/shmget
	       * 228-231 and adds undelete 205; nothing else moved.
	       */
int Ksys3; /* System III (AT&T/USG) personality: 57=utssys,
	    * 62=fcntl, 63=ulimit instead of the BSD meanings
	    */
int Kv8;   /* Research UNIX 8th Edition: Bell's own syscall numbering (V7/32V base
	    * -- stat 18, fstat 28, sig 48 -- plus Bell features at Bell numbers:
	    * select 38, mkdir 65, rmdir 64) remapped onto apsim's 4.x canonical.
	    */
/* What uname(2) reports as the Ultrix release.  The VAX syscall numbers are the
 * same across the line, so the release is the only thing a guest can use to tell
 * 2.0 from 4.5 -- and it is exactly the sort of thing a configure script or an
 * installer reads.  4.5 is the default because it is the last VAX release and the
 * one most images in circulation are; APSIM_ULTRIX overrides it. */
const char *Urelease = "4.5";

int Kultrix; /* Ultrix-32: a 4.2BSD base plus DEC's own additions above it.  The
	      * additions are NOT the System V numbering: Ultrix carries msgctl,
	      * msgget, semop, shmsys and friends INDIVIDUALLY at 151-159, where
	      * System V R2 multiplexes them through msgsys/semsys/shmsys at
	      * 49/53/52.  Gating on this flag is what keeps the two apart -- and
	      * keeps 158/164/169 from colliding with NetBSD's numbering, which
	      * uses that range for something else entirely. */
int Ksvr2; /* System V R2: sys3 core + SysV IPC (msgsys 49,
	    * shmsys 52, semsys 53) and lock/plock 45
	    */

struct dirsnap Dirs[64];

struct dirsnap *
dir_find(int fd)
{
	int i;

	for (i = 0; i < 64; i++) {
		if (Dirs[i].buf && Dirs[i].fd == fd)
			return &Dirs[i];
	}

	return 0;
}

static unsigned char *
dir_build(const char *hp, long *plen)
{
	DIR *d = opendir(hp);
	struct dirent *de;
	unsigned char *buf = 0;
	long cap = 0, len = 0, blk = 0, last = -1;

	if (!d)
		return 0;

	while ((de = readdir(d))) {
		int nl = (int)strlen(de->d_name);
		unsigned long ino = (unsigned long)de->d_ino;

		if (!Dir42) { /* V7/4.1: fixed 16-byte record */
			if (nl > 14)
				continue; /* old FS: names <= 14 */

			if ((uint16_t)ino == 0)
				ino = 1; /* 0 would read as a free slot */

			if (len + 16 > cap) {
				cap = len + 16 * 64;
				buf = xrealloc(buf, cap);
				memset(buf + len, 0, cap - len);
			}

			buf[len + 0] = ino;
			buf[len + 1] = ino >> 8;
			memcpy(buf + len + 2, de->d_name, nl); /* null-padded within 14 */
			len += 16;
		}
		else { /* 4.2: variable struct direct in 512-byte blocks */
			int rl = 8 + ((nl + 1 + 3) & ~3);

			if ((uint32_t)ino == 0)
				ino = 1;

			if (rl > DIRBLKSIZ)
				continue;

			if (len - blk + rl > DIRBLKSIZ) { /* close the current block */
				if (last >= 0) {
					long pad = blk + DIRBLKSIZ - last;

					buf[last + 4] = pad;
					buf[last + 5] = pad >> 8;
				}

				len = blk + DIRBLKSIZ;
				blk = len;
			}

			if (len + rl > cap) {
				long nc = len + rl + DIRBLKSIZ;

				buf = xrealloc(buf, nc);
				memset(buf + cap, 0, nc - cap);
				cap = nc;
			}

			buf[len + 0] = ino;
			buf[len + 1] = ino >> 8;
			buf[len + 2] = ino >> 16;
			buf[len + 3] = ino >> 24;
			buf[len + 4] = rl;
			buf[len + 5] = rl >> 8;

			/* 4.2 spends both of these bytes on a u_short d_namlen;
			 * 4.4 split them into d_type then d_namlen, so writing
			 * the 4.2 form to a 4.4 guest hands it type=namlen and
			 * namlen=0 -- every name reads as empty.  d_type is left
			 * DT_UNKNOWN: apsim would have to stat each entry to fill
			 * it, and 4.4's own readdir(3) does not rely on it.
			 */
			if (Dir44) {
				buf[len + 6] = 0; /* d_type = DT_UNKNOWN */
				buf[len + 7] = nl;
			}
			else {
				buf[len + 6] = nl;
				buf[len + 7] = nl >> 8;
			}

			memcpy(buf + len + 8, de->d_name, nl); /* tail already zeroed */
			last = len;
			len += rl;
		}
	}

	closedir(d);

	if (Dir42 && len > blk) { /* extend the last entry to the block boundary */
		if (last >= 0) {
			long pad = blk + DIRBLKSIZ - last;

			buf[last + 4] = pad;
			buf[last + 5] = pad >> 8;
		}

		len = blk + DIRBLKSIZ;
	}

	if (len == 0) {
		long z = Dir42 ? DIRBLKSIZ : 16;

		buf = xrealloc(buf, z);
		memset(buf, 0, z);
		len = z;
	}

	*plen = len;
	return buf;
}

void
dir_open(int fd, const char *hp)
{
	int i;

	if (dir_find(fd))
		return;

	for (i = 0; i < 64; i++)

		if (!Dirs[i].buf) {
			long len;
			unsigned char *b = dir_build(hp, &len);

			if (!b)
				return;

			Dirs[i].fd = fd;
			Dirs[i].buf = b;
			Dirs[i].len = len;
			Dirs[i].off = 0;
			return;
		}
}

void
dir_close(int fd)
{
	struct dirsnap *s = dir_find(fd);

	if (s) {
		free(s->buf);
		s->buf = 0;
		s->fd = -1;
		s->len = s->off = 0;
	}
}

int errno_h2g(int e);

void
syscall_ret(uint32_t v1, uint32_t v2, int err)
{
	if (err) {
		CC_C = 1;
		R[0] = (uint32_t)errno_h2g(err);
	}
	else {
		CC_C = 0;
		R[0] = v1;
		R[1] = v2;
	}
}

/* Host (Linux) errno -> guest (BSD) errno.  The first 34 are the shared v7
 * inheritance and pass through; above that Linux and BSD diverge completely
 * -- EAGAIN and EDEADLK are literally swapped, and the whole socket range
 * (Linux 88-115) sits at BSD 36-61 -- so a passthrough had NetBSD's perror
 * decoding Linux ECONNREFUSED(111) as "Previous owner died".  BSD numbering
 * here is common to 4.2/4.3/NetBSD (v7/sys3 guests never saw errno > 34, so
 * the mapping is harmless for them).
 */

int
errno_h2g(int e)
{
	switch (e) {
		case EAGAIN:
			return 35; /* EWOULDBLOCK/EAGAIN */
		case EDEADLK:
			return 11;
		case ENAMETOOLONG:
			return 63;
		case ENOLCK:
			return 77;
		case ENOSYS:
			return 78;
		case ENOTEMPTY:
			return 66;
		case ELOOP:
			return 62;
		case ENOMSG:
			return 83;
		case EIDRM:
			return 82;
		case EOVERFLOW:
			return 84;
		case EILSEQ:
			return 85;
		case ENOTSOCK:
			return 38;
		case EDESTADDRREQ:
			return 39;
		case EMSGSIZE:
			return 40;
		case EPROTOTYPE:
			return 41;
		case ENOPROTOOPT:
			return 42;
		case EPROTONOSUPPORT:
			return 43;
		case ESOCKTNOSUPPORT:
			return 44;
		case EOPNOTSUPP:
			return 45;
		case EPFNOSUPPORT:
			return 46;
		case EAFNOSUPPORT:
			return 47;
		case EADDRINUSE:
			return 48;
		case EADDRNOTAVAIL:
			return 49;
		case ENETDOWN:
			return 50;
		case ENETUNREACH:
			return 51;
		case ENETRESET:
			return 52;
		case ECONNABORTED:
			return 53;
		case ECONNRESET:
			return 54;
		case ENOBUFS:
			return 55;
		case EISCONN:
			return 56;
		case ENOTCONN:
			return 57;
		case ESHUTDOWN:
			return 58;
		case ETOOMANYREFS:
			return 59;
		case ETIMEDOUT:
			return 60;
		case ECONNREFUSED:
			return 61;
		case EHOSTDOWN:
			return 64;
		case EHOSTUNREACH:
			return 65;
		case EALREADY:
			return 37;
		case EINPROGRESS:
			return 36;
		case ESTALE:
			return 70;
		case EDQUOT:
			return 69;
		/* Same NAME on both systems, different NUMBER.  Passed through these
		 * would land on an unrelated NetBSD errno -- Linux EPROTO is 71, which
		 * NetBSD reads as EREMOTE, and ECANCELED is 125, which is not an errno
		 * there at all.  EPROTO and EBADMSG come straight off a socket and
		 * ECANCELED off a timer, so these are reachable, not theoretical. */
		case EUSERS:
			return 68;
		case EREMOTE:
			return 71;
		case ECANCELED:
			return 87;
		case EBADMSG:
			return 88;
		case ENODATA:
			return 89;
		case ENOSR:
			return 90;
		case ENOSTR:
			return 91;
		case ETIME:
			return 92;
		case EMULTIHOP:
			return 94;
		case ENOLINK:
			return 95;
		case EPROTO:
			return 96;
		case EOWNERDEAD:
			return 97;
		case ENOTRECOVERABLE:
			return 98;

		/* Host errnos with NO NetBSD counterpart.  Returned verbatim these
		 * would COLLIDE: Linux ERESTART is 85, which NetBSD reads as EILSEQ;
		 * EBADFD is 77, which it reads as ENOLCK.  The guest would act on a
		 * completely unrelated error.  They are not reachable from the calls
		 * apsim forwards -- these are STREAMS, shared-library and keyring
		 * numbers -- but mapping them to the nearest real meaning costs
		 * nothing and removes the trap. */
		case ECHRNG:
		case EL2NSYNC:
		case EL3HLT:
		case EL3RST:
		case ELNRNG:
		case EUNATCH:
		case ENOCSI:
		case EL2HLT:
		case EBADE:
		case EBADR:
		case EXFULL:
		case ENOANO:
		case EBADRQC:
		case EBADSLT:
		case EBFONT:
		case ENONET:
		case ENOPKG:
		case EADV:
		case ESRMNT:
		case ECOMM:
		case EDOTDOT:
		case ENOTUNIQ:
		case EREMCHG:
		case ESTRPIPE:
		case EUCLEAN:
		case ENOTNAM:
		case ENAVAIL:
		case EISNAM:
		case EREMOTEIO:
		case ENOMEDIUM:
		case EMEDIUMTYPE:
		case ERFKILL:
		case EHWPOISON:
			return 5 /* EIO */;
		case ELIBACC:
		case ELIBBAD:
		case ELIBSCN:
		case ELIBMAX:
		case ELIBEXEC:
			return 8 /* ENOEXEC */;
		case ENOKEY:
		case EKEYEXPIRED:
		case EKEYREVOKED:
		case EKEYREJECTED:
			return 13 /* EACCES */;
		case EBADFD:
			return 9 /* EBADF */;
		case ERESTART:
			return 4 /* EINTR */;

		default:
			return e; /* 1-34 shared, and everything above is mapped */
	}
}

/* fetch syscall arg i (0-based) from the calls frame: ap+4 + 4*i */

uint32_t
sysarg(uint32_t argbase, int i)
{
	return r32(argbase + 4 * i);
}

/* Allocate an n-byte buffer for a guest-driven syscall.  Returns NULL if the
 * guest-controlled size exceeds GIOMAX or the host allocation fails, so a
 * hostile or nonsensical guest length becomes a guest EINVAL/ENOMEM instead of
 * a multi-gigabyte allocation or a NULL dereference.  n==0 still yields a valid
 * 1-byte buffer.  Unlike xmalloc() -- which backs emulator-internal state and
 * die()s -- these NEVER abort: guest input must not be able to crash apsim.
 */
void *
gbuf(size_t n)
{
	if (n > GIOMAX)
		return NULL;

	return malloc(n ? n : 1);
}

/* Guest array allocation: `count` elements of `size` bytes, with the product
 * checked against GIOMAX (which also precludes size_t overflow).  NULL on a
 * too-large count or OOM.
 */
void *
gbuf_n(size_t count, size_t size)
{
	if (size != 0 && count > GIOMAX / size)
		return NULL;

	return gbuf(count * size);
}

/* ---- BSD sockets (AF_UNIX + AF_INET), opt-in via APSIM_NET ------------- *
 * The 4.2BSD socket API is the direct ancestor of Linux's: AF_UNIX=1,
 * AF_INET=2, SOCK_STREAM=1, and struct sockaddr{_in} are byte-compatible, so
 * calls pass through to host sockets.  AF_INET addresses (network-order port
 * and address) copy verbatim; AF_UNIX paths are mapped under APSIM_ROOT.
 * AF_INET means the guest gets real host network access, hence the opt-in.
 */

int Gnet; /* APSIM_NET: sockets enabled */

/* Address-family numbers.  AF_UNIX(1) and AF_INET(2) hold the same value on
 * every system apsim spans, but NetBSD's AF_INET6 is 24 where Linux uses 10 --
 * so the family has to be translated rather than copied.  The guest->host
 * direction is an explicit branch in sockaddr_g2h (it builds a different struct
 * anyway); this is the reverse, used when handing an address back. */
#define G_AF_INET6 24

static int
af_h2g(int hf)
{
	return hf == AF_INET6 ? G_AF_INET6 : hf;
}

/* guest sockaddr at gaddr -> host *ss; returns host addrlen, or -1 if the
 * address family is unsupported.  4.2BSD lays out {u16 family, ...}; the
 * 4.3-Reno/NetBSD form is {u8 len, u8 family, ...} -- reading a 16-bit
 * family under NetBSD yielded len|family<<8 and every connect() failed
 * "address family not supported".
 */

int
sockaddr_g2h(uint32_t gaddr, struct sockaddr_storage *ss)
{
	int fam = Knetbsd ? rb(gaddr + 1) : r16(gaddr);

	memset(ss, 0, sizeof *ss);

	if (fam == AF_INET) { /* 16-byte sockaddr_in, fields verbatim */
		struct sockaddr_in *si = (struct sockaddr_in *)ss;

		si->sin_family = AF_INET;
		guest_read(gaddr + 2, &si->sin_port, 2); /* network order */
		guest_read(gaddr + 4, &si->sin_addr, 4); /* network order */
		return sizeof *si;
	}

	if (fam == G_AF_INET6 && Knetbsd) { /* 28-byte sockaddr_in6; the guest lays
					     * out len, family, port, flowinfo,
					     * addr[16], scope_id, and every field
					     * but the family copies verbatim */
		struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)ss;

		s6->sin6_family = AF_INET6;
		guest_read(gaddr + 2, &s6->sin6_port, 2); /* network order */
		guest_read(gaddr + 4, &s6->sin6_flowinfo, 4);
		guest_read(gaddr + 8, &s6->sin6_addr, 16);
		guest_read(gaddr + 24, &s6->sin6_scope_id, 4);
		return sizeof *s6;
	}

	if (fam == AF_UNIX) { /* path mapped under the guest root */
		struct sockaddr_un *su = (struct sockaddr_un *)ss;
		char *hp = hostpath(gaddr + 2);

		su->sun_family = AF_UNIX;
		strncpy(su->sun_path, hp, sizeof su->sun_path - 1);
		return (int)(2 + strlen(su->sun_path) + 1);
	}

	return -1;
}

/* host sockaddr -> guest.  Fills the guest's buffer with the address and reports
 * its TRUE length through *glenp (which the caller supplies as the buffer's
 * capacity on the way in, POSIX in/out style).
 *
 * This used to write a fixed 16 bytes and always report 16, which threw away an
 * AF_UNIX address entirely: getsockname/getpeername/accept on a bound Unix
 * socket handed the guest a well-formed sockaddr_un whose sun_path was all
 * zeroes, so a program could not learn the name it had just bound.  AF_INET was
 * unaffected -- its address really is 16 bytes -- which is why it went unnoticed.
 */

void
sockaddr_h2g(struct sockaddr *sa, uint32_t gaddr, uint32_t glenp)
{
	unsigned char b[2 + 104]; /* NetBSD sockaddr_un: sun_len, sun_family, sun_path[104] */
	size_t alen = 16;
	uint32_t cap;

	memset(b, 0, sizeof b);

	if (sa->sa_family == AF_UNIX) {
		struct sockaddr_un *su = (struct sockaddr_un *)sa;
		const char *p = su->sun_path;
		size_t rl = Root ? strlen(Root) : 0, n;

		/* undo the guest-root mapping, so the guest is told the path it
		 * bound rather than where that landed on the host */
		if (rl && !strncmp(p, Root, rl) && p[rl] == '/')
			p += rl;

		n = strnlen(p, sizeof b - 3);
		memcpy(b + 2, p, n);
		/* an unnamed socket (socketpair, or not yet bound) has no path at
		 * all and its address is just the header */
		alen = n ? 2 + n + 1 : 2;
	}
	else if (sa->sa_family == AF_INET) {
		struct sockaddr_in *si = (struct sockaddr_in *)sa;

		memcpy(b + 2, &si->sin_port, 2); /* network order, verbatim */
		memcpy(b + 4, &si->sin_addr, 4);
		alen = 16;
	}
	else if (sa->sa_family == AF_INET6) {
		struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)sa;

		memcpy(b + 2, &s6->sin6_port, 2);
		memcpy(b + 4, &s6->sin6_flowinfo, 4);
		memcpy(b + 8, &s6->sin6_addr, 16);
		memcpy(b + 24, &s6->sin6_scope_id, 4);
		alen = 28;
	}

	if (Knetbsd) {
		b[0] = (unsigned char)alen;
		b[1] = af_h2g(sa->sa_family) & 0xff;
	} /* sa_len, sa_family */
	else
		b[0] = af_h2g(sa->sa_family) & 0xff; /* u_short family, little-endian */

	if (gaddr) {
		cap = glenp ? r32(glenp) : (uint32_t)alen; /* caller's buffer size */

		if (cap > alen)
			cap = (uint32_t)alen;

		if (cap > sizeof b)
			cap = sizeof b;

		guest_write(gaddr, b, cap);
	}

	if (glenp)
		w32(glenp, (uint32_t)alen); /* the FULL length, even if truncated */
}

/* translate a guest (level, optname) to host; -1 if unmapped.  Only SOL_SOCKET
 * option numbers differ; IPPROTO_IP/TCP options align with Linux.
 */

int
sockopt_g2h(int lvl, int opt, int *hl, int *ho)
{
	if (lvl == 0xffff) { /* guest SOL_SOCKET */
		*hl = SOL_SOCKET;

		switch (opt) {
			case 0x0001:
				*ho = SO_DEBUG;
				return 0;
			case 0x0004:
				*ho = SO_REUSEADDR;
				return 0;
			case 0x0008:
				*ho = SO_KEEPALIVE;
				return 0;
			case 0x0010:
				*ho = SO_DONTROUTE;
				return 0;
			case 0x0020:
				*ho = SO_BROADCAST;
				return 0;
			case 0x0080:
				*ho = SO_LINGER;
				return 0;
			case 0x0100:
				*ho = SO_OOBINLINE;
				return 0;
			case 0x1001:
				*ho = SO_SNDBUF;
				return 0;
			case 0x1002:
				*ho = SO_RCVBUF;
				return 0;
			case 0x1007:
				*ho = SO_ERROR;
				return 0;
			case 0x1008:
				*ho = SO_TYPE;
				return 0;
			default:
				return -1;
		}
	}

	*hl = lvl;
	*ho = opt;
	return 0;
}

/* gather guest iov[iovc] into a fresh host buffer (*ptotal = byte count) */
char *
iov_gather(uint32_t iovp, uint32_t iovc, long *ptotal)
{
	size_t total = 0, off = 0;
	uint32_t i;
	char *b;

	if (iovc > 1024)
		iovc = 1024; /* bound the vector count (IOV_MAX) */

	for (i = 0; i < iovc; i++) {
		int32_t l = (int32_t)r32(iovp + i * 8 + 4); /* signed: l<=0 skipped below, so total stays non-negative and GIOMAX-bounded */

		if (l <= 0)
			continue;

		if ((size_t)l > GIOMAX - total) {
			total = GIOMAX;
			break;
		}

		total += (size_t)l;
	}

	b = malloc(total ? total : 1);

	if (!b) {
		*ptotal = 0;
		return 0;
	}

	for (i = 0; i < iovc && off < total; i++) {
		uint32_t base = r32(iovp + i * 8);
		int32_t l = (int32_t)r32(iovp + i * 8 + 4);
		size_t c;

		if (l <= 0)
			continue;

		c = (size_t)l;

		if (c > total - off)
			c = total - off;

		guest_read(base, b + off, c);
		off += c;
	}

	*ptotal = (long)off;
	return b;
}

/* scatter n bytes from b into guest iov[iovc] */

void
iov_scatter(uint32_t iovp, uint32_t iovc, char *b, long n)
{
	long off = 0;
	uint32_t i;

	if (iovc > 1024)
		iovc = 1024; /* bound the vector count (IOV_MAX), as iov_gather does */

	for (i = 0; i < iovc && off < n; i++) {
		uint32_t base = r32(iovp + i * 8), len = r32(iovp + i * 8 + 4);
		long c = len;

		if (c > n - off)
			c = n - off;

		guest_write(base, b + off, c);
		off += c;
	}
}

/* ---- terminal (gtty/stty/ioctl on 4.1 sgttyb) -------------------------- *
 * 4.1 uses old-style ioctl codes (('t'<<8)|n) and the 6-byte sgttyb:
 * char ispeed,ospeed,erase,kill; short flags.  We reflect the flags onto
 * host termios (raw/cbreak/echo) so interactive/curses guests behave.
 */

#define SG_XTABS 0x0400
#define SG_RAW 0x0020
#define SG_CRMOD 0x0010
#define SG_ECHO 0x0008
#define SG_CBREAK 0x0002

static int
guest_flags_of(int fd)
{
	struct termios t;
	int fl = SG_ECHO | SG_CRMOD;

	if (tcgetattr(fd, &t) != 0)
		return -1; /* not a tty */

	fl = 0;

	if (t.c_lflag & ECHO)
		fl |= SG_ECHO;

	if (!(t.c_lflag & ICANON))
		fl |= (t.c_lflag & ISIG) ? SG_CBREAK : SG_RAW;

	if (t.c_oflag & OPOST)
		fl |= SG_CRMOD;

	return fl;
}

static void
apply_guest_flags(int fd, int fl)
{
	struct termios t;

	if (getenv("APSIM_TTYDBG")) {
		char b[80];

		sprintf(b, "[TIOCSETP fd=%d fl=0x%x raw=%d cbreak=%d echo=%d crmod=%d]\n", fd, fl, !!(fl & SG_RAW), !!(fl & SG_CBREAK), !!(fl & SG_ECHO), !!(fl & SG_CRMOD));
		if (write(2, b, strlen(b)) < 0) {
			/* best-effort diagnostic to stderr; ignore failure */
		}
	}

	if (tcgetattr(fd, &t) != 0)
		return;

	if (fl & SG_RAW) {
		cfmakeraw(&t);
	}
	else {
		t.c_lflag |= ISIG | IEXTEN;

		if (fl & SG_CBREAK)
			t.c_lflag &= ~ICANON;
		else
			t.c_lflag |= ICANON;

		if (fl & SG_ECHO)
			t.c_lflag |= ECHO;
		else
			t.c_lflag &= ~ECHO;

		t.c_oflag = (fl & SG_CRMOD) ? (t.c_oflag | OPOST) : (t.c_oflag & ~OPOST);
	}

	tcsetattr(fd, TCSANOW, &t);
}

/* NetBSD <-> host termios.  Both the flag-bit values and the c_cc[] indices
 * differ, so translate the ones that matter for interactive/job-control use.
 * NetBSD struct termios: c_iflag@0 c_oflag@4 c_cflag@8 c_lflag@12
 * c_cc[20]@16 c_ispeed@36 c_ospeed@40 (44 bytes).
 */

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

const struct {
	int nb, host;
} nbt_cc[] = {
	{0, VEOF}, {1, VEOL}, {3, VERASE}, {4, VWERASE}, {5, VKILL}, {6, VREPRINT}, {8, VINTR}, {9, VQUIT}, {10, VSUSP}, {12, VSTART}, {13, VSTOP}, {14, VLNEXT}, {15, VDISCARD}, {16, VMIN}, {17, VTIME}};

static void
termios_h2g(uint32_t g, const struct termios *t)
{
	uint32_t il = 0, ol = 0, ll = 0;

	unsigned i;

	if (t->c_iflag & BRKINT)
		il |= NBT_BRKINT;

	if (t->c_iflag & ISTRIP)
		il |= NBT_ISTRIP;

	if (t->c_iflag & INLCR)
		il |= NBT_INLCR;

	if (t->c_iflag & IGNCR)
		il |= NBT_IGNCR;

	if (t->c_iflag & ICRNL)
		il |= NBT_ICRNL;

	if (t->c_iflag & IXON)
		il |= NBT_IXON;

	if (t->c_iflag & IXOFF)
		il |= NBT_IXOFF;

	if (t->c_oflag & OPOST)
		ol |= NBT_OPOST;

	if (t->c_oflag & ONLCR)
		ol |= NBT_ONLCR;

	if (t->c_lflag & ISIG)
		ll |= NBT_ISIG;

	if (t->c_lflag & ICANON)
		ll |= NBT_ICANON;

	if (t->c_lflag & ECHO)
		ll |= NBT_ECHO;

	if (t->c_lflag & ECHOE)
		ll |= NBT_ECHOE;

	if (t->c_lflag & ECHOK)
		ll |= NBT_ECHOK;

	if (t->c_lflag & ECHONL)
		ll |= NBT_ECHONL;

	if (t->c_lflag & ECHOCTL)
		ll |= NBT_ECHOCTL;

	if (t->c_lflag & IEXTEN)
		ll |= NBT_IEXTEN;

	if (t->c_lflag & TOSTOP)
		ll |= NBT_TOSTOP;

	if (t->c_lflag & NOFLSH)
		ll |= NBT_NOFLSH;

	w32(g + 0, il);
	w32(g + 4, ol);
	w32(g + 8, 0x1500); /* c_cflag ~ CS8|CREAD (unused) */
	w32(g + 12, ll);

	for (i = 0; i < 20; i++)
		wb(g + 16 + i, 0);

	for (i = 0; i < sizeof nbt_cc / sizeof nbt_cc[0]; i++)
		wb(g + 16 + nbt_cc[i].nb, t->c_cc[nbt_cc[i].host]);

	w32(g + 36, 9600);
	w32(g + 40, 9600);
}

/* overlay the guest's translatable flags onto the CURRENT host termios (so the
 * cflag/speed the host chose for the pty are preserved)
 */

static void
termios_g2h(uint32_t g, struct termios *t)
{
	uint32_t il = r32(g + 0), ol = r32(g + 4), ll = r32(g + 12);

	unsigned i;
	t->c_iflag &= ~(BRKINT | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);

	if (il & NBT_BRKINT)
		t->c_iflag |= BRKINT;

	if (il & NBT_ISTRIP)
		t->c_iflag |= ISTRIP;

	if (il & NBT_INLCR)
		t->c_iflag |= INLCR;

	if (il & NBT_IGNCR)
		t->c_iflag |= IGNCR;

	if (il & NBT_ICRNL)
		t->c_iflag |= ICRNL;

	if (il & NBT_IXON)
		t->c_iflag |= IXON;

	if (il & NBT_IXOFF)
		t->c_iflag |= IXOFF;

	t->c_oflag &= ~(OPOST | ONLCR);

	if (ol & NBT_OPOST)
		t->c_oflag |= OPOST;

	if (ol & NBT_ONLCR)
		t->c_oflag |= ONLCR;

	t->c_lflag &= ~(ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHONL | ECHOCTL | IEXTEN | TOSTOP | NOFLSH);

	if (ll & NBT_ISIG)
		t->c_lflag |= ISIG;

	if (ll & NBT_ICANON)
		t->c_lflag |= ICANON;

	if (ll & NBT_ECHO)
		t->c_lflag |= ECHO;

	if (ll & NBT_ECHOE)
		t->c_lflag |= ECHOE;

	if (ll & NBT_ECHOK)
		t->c_lflag |= ECHOK;

	if (ll & NBT_ECHONL)
		t->c_lflag |= ECHONL;

	if (ll & NBT_ECHOCTL)
		t->c_lflag |= ECHOCTL;

	if (ll & NBT_IEXTEN)
		t->c_lflag |= IEXTEN;

	if (ll & NBT_TOSTOP)
		t->c_lflag |= TOSTOP;

	if (ll & NBT_NOFLSH)
		t->c_lflag |= NOFLSH;

	for (i = 0; i < sizeof nbt_cc / sizeof nbt_cc[0]; i++)
		t->c_cc[nbt_cc[i].host] = rb(g + 16 + nbt_cc[i].nb);
}

/* returns errno (0 = ok) */
int
do_tty(int fd, uint32_t request, uint32_t argp)
{
	int fl;

	switch (request & 0xffff) { /* match old-style code; ignore IOC_IN/OUT+size bits */

		case B_TIOCGETP: {
			fl = guest_flags_of(fd);

			if (fl < 0)
				return ENOTTY;

			wb(argp + 0, 13);
			wb(argp + 1, 13); /* ispeed/ospeed = B9600 */
			wb(argp + 2, 0177);
			wb(argp + 3, 025); /* erase=DEL, kill=^U */
			w16(argp + 4, fl);
			return 0;
		}

		case B_TIOCGPGRP: {
			int pg = tcgetpgrp(fd);

			if (pg < 0)
				return errno;

			w32(argp, (uint32_t)pg);
			return 0;
		}

		case B_TIOCSPGRP: {
			if (tcsetpgrp(fd, (pid_t)r32(argp)) < 0)
				return errno;

			return 0;
		}

		case B_TIOCSETP:
		case B_TIOCSETN:
			if (guest_flags_of(fd) < 0)
				return ENOTTY;

			apply_guest_flags(fd, r16(argp + 4));
			return 0;

		case B_TIOCFLUSH:
			return 0;

		case B_TIOCGWINSZ: { /* 4.3+ curses reads the window size here */
			struct winsize w;

			if (guest_flags_of(fd) < 0)
				return ENOTTY;

			memset(&w, 0, sizeof w);   /* zero => guest falls back to termcap li#/co# */
			ioctl(fd, TIOCGWINSZ, &w); /* report the real host tty size when available */
			w16(argp + 0, w.ws_row);
			w16(argp + 2, w.ws_col);
			w16(argp + 4, w.ws_xpixel);
			w16(argp + 6, w.ws_ypixel);
			return 0;
		}

		case 0x7413: { /* TIOCGETA (NetBSD termios) */
			struct termios t;

			if (tcgetattr(fd, &t) < 0)
				return errno;

			termios_h2g(argp, &t);
			return 0;
		}

		case 0x7414:
		case 0x7415:
		case 0x7416: { /* TIOCSETA / TIOCSETAW / TIOCSETAF */
			struct termios t;
			int act;

			if (tcgetattr(fd, &t) < 0)
				return errno; /* keep host cflag/speed */

			termios_g2h(argp, &t);
			act = (request & 0xffff) == 0x7415 ? TCSADRAIN : (request & 0xffff) == 0x7416 ? TCSAFLUSH
													: TCSANOW;

			if (tcsetattr(fd, act, &t) < 0)
				return errno;

			return 0;
		}

		default:
			if (guest_flags_of(fd) < 0)
				return ENOTTY;

			return 0; /* accept other tty ioctls silently */
	}
}

/* stat() ownership as the guest sees it: files owned by the invoking host
 * user belong to the guest identity (so APSIM_UID=0 makes them root's)
 */

uint32_t
map_uid(uid_t u)
{
	return u == getuid() ? (uint32_t)Guid : (uint32_t)u;
}

uint32_t
map_gid(gid_t g)
{
	return g == getgid() ? (uint32_t)Ggid : (uint32_t)g;
}

/* write a host struct stat into the guest's 32-byte 4.1 stat layout */

void
put_guest_stat(uint32_t dst, struct stat *st)
{
	w16(dst + 0, st->st_dev);
	w16(dst + 2, (uint16_t)st->st_ino);
	w16(dst + 4, st->st_mode);
	w16(dst + 6, st->st_nlink);
	w16(dst + 8, map_uid(st->st_uid));
	w16(dst + 10, map_gid(st->st_gid));
	w16(dst + 12, st->st_rdev);
	w16(dst + 14, 0);
	w32(dst + 16, (uint32_t)st->st_size);
	w32(dst + 20, (uint32_t)st->st_atime);
	w32(dst + 24, (uint32_t)st->st_mtime);
	w32(dst + 28, (uint32_t)st->st_ctime);
}

/* 4.2BSD grew struct stat: 4-byte ino, spare-padded times, and st_blksize/
 * st_blocks -- a 64-byte layout on VAX (pcc aligns long to 4).  stat/lstat/
 * fstat got new syscall numbers (38/40/62) for it; the old 18/28 stay for
 * 4.1 compat.  Fields as/ld/cc actually read: dev, ino, mode, size, times.
 */

void
put_guest_stat42(uint32_t d, struct stat *st)
{
	w16(d + 0, st->st_dev);
	w32(d + 4, (uint32_t)st->st_ino);
	w16(d + 8, st->st_mode);
	w16(d + 10, st->st_nlink);
	w16(d + 12, map_uid(st->st_uid));
	w16(d + 14, map_gid(st->st_gid));
	w16(d + 16, st->st_rdev);
	w32(d + 20, (uint32_t)st->st_size);
	w32(d + 24, (uint32_t)st->st_atime);
	w32(d + 28, 0);
	w32(d + 32, (uint32_t)st->st_mtime);
	w32(d + 36, 0);
	w32(d + 40, (uint32_t)st->st_ctime);
	w32(d + 44, 0);
	w32(d + 48, 1024);				    /* st_blksize */
	w32(d + 52, (uint32_t)((st->st_size + 511) / 512)); /* st_blocks */
	w32(d + 56, 0);
	w32(d + 60, 0); /* st_spare4[2] */
}

/* 4.4BSD struct stat.  Three changes from 4.2's that a guest can see: the
 * times became struct timespec, st_size and st_blocks became quads, and
 * st_flags/st_gen appeared -- so the layout is 96 bytes rather than 64, and
 * stat/lstat/fstat moved to 188/190/189 to carry it.  4.2's 38/40/62 stay
 * behind for old binaries, which is why both writers exist here.
 *
 * The offsets below were not read off the header; they were measured, by
 * compiling `&((struct stat *)0)->field' against 4.4's own <sys/stat.h> with
 * the cross compiler and running it under apsim:
 *
 *	dev 0  ino 4  mode 8  nlink 10  uid 12  gid 16  rdev 20
 *	atimespec 24  mtimespec 32  ctimespec 40
 *	size 48  blocks 56  blksize 64  flags 68  gen 72   sizeof 96
 *
 * uid_t/gid_t widened to 32 bits in 4.4; nlink_t stayed 16.  Only the low half
 * of each quad is filled -- apsim has no file that needs the high one, and a
 * guest reading st_size as a long gets the half it expects on a little-endian
 * VAX either way.
 */

void
put_guest_stat44(uint32_t d, struct stat *st)
{
	w32(d + 0, (uint32_t)st->st_dev);
	w32(d + 4, (uint32_t)st->st_ino);
	w16(d + 8, st->st_mode);
	w16(d + 10, st->st_nlink);
	w32(d + 12, map_uid(st->st_uid));
	w32(d + 16, map_gid(st->st_gid));
	w32(d + 20, (uint32_t)st->st_rdev);
	w32(d + 24, (uint32_t)st->st_atime); /* st_atimespec.tv_sec  */
	w32(d + 28, 0);			     /* .tv_nsec             */
	w32(d + 32, (uint32_t)st->st_mtime);
	w32(d + 36, 0);
	w32(d + 40, (uint32_t)st->st_ctime);
	w32(d + 44, 0);
	w32(d + 48, (uint32_t)st->st_size); /* st_size, quad */
	w32(d + 52, 0);
	w32(d + 56, (uint32_t)((st->st_size + 511) / 512)); /* st_blocks, quad */
	w32(d + 60, 0);
	w32(d + 64, st->st_blksize ? (uint32_t)st->st_blksize : 1024);
	w32(d + 68, 0); /* st_flags -- apsim has no chflags state to report */
	w32(d + 72, 0); /* st_gen                                          */
	w32(d + 76, 0); /* st_lspare                                       */
	w32(d + 80, 0);
	w32(d + 84, 0);
	w32(d + 88, 0);
	w32(d + 92, 0); /* st_qspare[2] */
}

/* OpenBSD 5.5-5.8 struct stat (VAX, ILP32).  OpenBSD widened time_t and ino_t
 * to 64 bits at 5.5, which reorders and grows the struct to 128 bytes.  Field
 * widths are from OpenBSD's own arch/vax _types.h (ino_t/time_t/off_t/blkcnt_t
 * = 64-bit; mode_t/nlink_t/dev_t/blksize_t = 32-bit); offsets follow VAX natural
 * alignment (int64 on an 8-byte boundary), with each struct timespec being
 * {int64 tv_sec; long tv_nsec} padded to 16 bytes:
 *
 *	mode 0  dev 4  ino 8(q)  nlink 16  uid 20  gid 24  rdev 28
 *	atim 32(sec 32q,nsec 40)  mtim 48  ctim 64
 *	size 80(q)  blocks 88(q)  blksize 96  flags 100  gen 104
 *	__st_birthtim 112   sizeof 128
 *
 * Only the low half of each 64-bit field is filled -- apsim has no file whose
 * ino/size/time needs the high word, and a little-endian VAX reads the low half
 * first either way. */
void
put_guest_stat_obsd64(uint32_t d, struct stat *st)
{
	int i;

	for (i = 0; i < 128; i += 4)
		w32(d + i, 0); /* zero the whole struct, then fill the low halves */
	w32(d + 0,  st->st_mode);
	w32(d + 4,  (uint32_t)st->st_dev);
	w32(d + 8,  (uint32_t)st->st_ino);		     /* ino_t, quad */
	w32(d + 16, st->st_nlink);
	w32(d + 20, map_uid(st->st_uid));
	w32(d + 24, map_gid(st->st_gid));
	w32(d + 28, (uint32_t)st->st_rdev);
	w32(d + 32, (uint32_t)st->st_atime);		     /* st_atim.tv_sec, quad */
	w32(d + 48, (uint32_t)st->st_mtime);
	w32(d + 64, (uint32_t)st->st_ctime);
	w32(d + 80, (uint32_t)st->st_size);		     /* off_t, quad */
	w32(d + 88, (uint32_t)((st->st_size + 511) / 512));  /* st_blocks, quad */
	w32(d + 96, st->st_blksize ? (uint32_t)st->st_blksize : 1024);
	/* st_flags/st_gen/__st_birthtim left zero */
}

/* OpenBSD 2.7-5.4 struct stat (32-bit time_t): 112 bytes.  NOT 4.4's 96-byte
 * layout -- OpenBSD widened mode_t/nlink_t to 32 bits and inserted st_lspare0
 * after st_rdev, so every field from st_nlink on sits at a different offset
 * (from OpenBSD 5.4 sys/sys/stat.h + _types.h: dev/ino/mode/nlink/uid/gid =
 * u32, time_t = i32, off_t/blkcnt = i64).  st_mode still lands at 8 by
 * coincidence -- which is why stat() "worked" while st_blksize (here 72, in
 * 4.4 64) read back zero and starved opendir()'s read buffer. */
void
put_guest_stat_obsd32(uint32_t d, struct stat *st)
{
	int i;

	for (i = 0; i < 112; i += 4)
		w32(d + i, 0);
	w32(d + 0,  (uint32_t)st->st_dev);
	w32(d + 4,  (uint32_t)st->st_ino);
	w32(d + 8,  st->st_mode);
	w32(d + 12, st->st_nlink);
	w32(d + 16, map_uid(st->st_uid));
	w32(d + 20, map_gid(st->st_gid));
	w32(d + 24, (uint32_t)st->st_rdev);
	/* st_lspare0 @28 stays zero */
	w32(d + 32, (uint32_t)st->st_atime);	 /* st_atim {sec@32, nsec@36} */
	w32(d + 40, (uint32_t)st->st_mtime);	 /* st_mtim {sec@40, nsec@44} */
	w32(d + 48, (uint32_t)st->st_ctime);	 /* st_ctim {sec@48, nsec@52} */
	w32(d + 56, (uint32_t)st->st_size);	 /* off_t, quad */
	w32(d + 64, (uint32_t)((st->st_size + 511) / 512)); /* st_blocks, quad */
	w32(d + 72, st->st_blksize ? (uint32_t)st->st_blksize : 1024);
	/* st_flags@76, st_gen@80, st_lspare1@84, __st_birthtim@88, st_qspare@96 zero */
}

/* The OpenBSD stat shaped-writer: pick the layout by era, not by a remapped
 * syscall number.  2.7-5.4 is the 112-byte 32-bit-time layout above; 5.5+
 * (Kobsd64) is the 128-byte 64-bit-time layout. */
void
put_guest_stat_obsd(uint32_t d, struct stat *st)
{
	if (Kobsd64)
		put_guest_stat_obsd64(d, st);
	else
		put_guest_stat_obsd32(d, st);
}

/* 4.4BSD struct statfs, for statfs(157)/fstatfs(158).  256 bytes with
 * MNAMELEN 90; measured the same way as struct stat above:
 *
 *	type 0 (short)  flags 2 (short)  bsize 4  iosize 8
 *	blocks 12  bfree 16  bavail 20  files 24  ffree 28  fsid 32 (8)
 *	spare 40..75    mntonname 76 (90)   mntfromname 166 (90)
 *
 * f_type is the filesystem number from <sys/mount.h>; MOUNT_UFS is 1, and
 * reporting that is both true enough for anything apsim serves and what a
 * guest's df(1) expects to be able to name.
 */

void
put_guest_statfs44(uint32_t d, const struct statvfs *sv)
{
	int i;

	w16(d + 0, 1); /* f_type = MOUNT_UFS */
	w16(d + 2, 0); /* f_flags                */
	w32(d + 4, (uint32_t)(sv->f_bsize ? sv->f_bsize : 1024));
	w32(d + 8, (uint32_t)(sv->f_frsize ? sv->f_frsize : 1024));
	w32(d + 12, (uint32_t)sv->f_blocks);
	w32(d + 16, (uint32_t)sv->f_bfree);
	w32(d + 20, (uint32_t)sv->f_bavail);
	w32(d + 24, (uint32_t)sv->f_files);
	w32(d + 28, (uint32_t)sv->f_ffree);
	w32(d + 32, 0); /* f_fsid[0] */
	w32(d + 36, 0); /* f_fsid[1] */

	for (i = 40; i < 76; i += 4)
		w32(d + i, 0); /* f_spare */

	guest_write(d + 76, "/", 2);	 /* f_mntonname   */
	guest_write(d + 166, "apsim", 6); /* f_mntfromname */
}

/* OpenBSD struct statfs (sys/mount.h): 562 bytes, quite unlike 4.4's 256.  The
 * block/inode counts are 64-bit, there is no f_type, and four name buffers plus
 * a 160-byte mount_info union follow.  Offsets at VAX 4-byte alignment:
 *	f_flags 0  f_bsize 4  f_iosize 8  f_blocks 12q  f_bfree 20q
 *	f_bavail 28q  f_files 36q  f_ffree 44q  f_favail 52q
 *	f_sync/asyncwrites/reads 60..91 (4xq)  f_fsid 92(8)  f_namemax 100
 *	f_owner 104  f_ctime 108q  f_fstypename 116(16)  f_mntonname 132(90)
 *	f_mntfromname 222(90)  f_mntfromspec 312(90)  mount_info 402(160)
 * Widths from OpenBSD 5.4 sys/mount.h + _types.h; MFSNAMELEN 16, MNAMELEN 90. */
void
put_guest_statfs_obsd(uint32_t d, const struct statvfs *sv, const char *mnton)
{
	int i;
	uint32_t bs = (uint32_t)(sv->f_frsize ? sv->f_frsize : 1024);

	for (i = 0; i < OBSD_STATFS_SIZE; i += 4)
		w32(d + i, 0);
	w32(d + 4,  bs);				/* f_bsize  */
	w32(d + 8,  bs);				/* f_iosize */
	w32(d + 12, (uint32_t)sv->f_blocks);		/* f_blocks, quad */
	w32(d + 20, (uint32_t)sv->f_bfree);		/* f_bfree,  quad */
	w32(d + 28, (uint32_t)sv->f_bavail);		/* f_bavail, quad */
	w32(d + 36, (uint32_t)sv->f_files);		/* f_files,  quad */
	w32(d + 44, (uint32_t)sv->f_ffree);		/* f_ffree,  quad */
	w32(d + 52, (uint32_t)sv->f_favail);		/* f_favail, quad */
	w32(d + 100, 255);				/* f_namemax */
	guest_write(d + 116, "ffs", 4);			/* f_fstypename */
	guest_write(d + 132, mnton && *mnton ? mnton : "/",
		    (uint32_t)strlen(mnton && *mnton ? mnton : "/") + 1);
	guest_write(d + 222, "apsim", 6);		/* f_mntfromname */
	guest_write(d + 312, "apsim", 6);		/* f_mntfromspec */
}

/* NetBSD "50" struct stat (64-bit dev/ino/off/time, 64-bit-time_t timespecs).
 * VAX BIGGEST_ALIGNMENT is 32 bits, so every field packs at 4-byte alignment;
 * total size 124.  Only the time seconds' low 32 bits are filled (dates fit).
 */

void
put_guest_stat_nb(uint32_t d, struct stat *st)
{
	uint64_t dev = st->st_dev, ino = st->st_ino, rdev = st->st_rdev;
	int64_t sz = st->st_size, blk = st->st_blocks;

	w32(d + 0, (uint32_t)dev);
	w32(d + 4, (uint32_t)(dev >> 32)); /* st_dev  */
	w32(d + 8, st->st_mode);	   /* st_mode */
	w32(d + 12, (uint32_t)ino);
	w32(d + 16, (uint32_t)(ino >> 32)); /* st_ino  */
	w32(d + 20, st->st_nlink);	    /* st_nlink*/
	w32(d + 24, map_uid(st->st_uid));
	w32(d + 28, map_gid(st->st_gid));
	w32(d + 32, (uint32_t)rdev);
	w32(d + 36, (uint32_t)(rdev >> 32)); /* st_rdev */
	w32(d + 40, (uint32_t)st->st_atime);
	w32(d + 44, 0);
	w32(d + 48, 0); /* atim {sec64,nsec} */
	w32(d + 52, (uint32_t)st->st_mtime);
	w32(d + 56, 0);
	w32(d + 60, 0); /* mtim */
	w32(d + 64, (uint32_t)st->st_ctime);
	w32(d + 68, 0);
	w32(d + 72, 0); /* ctim */
	w32(d + 76, 0);
	w32(d + 80, 0);
	w32(d + 84, 0); /* birthtim */
	w32(d + 88, (uint32_t)sz);
	w32(d + 92, (uint32_t)(sz >> 32)); /* st_size */
	w32(d + 96, (uint32_t)blk);
	w32(d + 100, (uint32_t)(blk >> 32));		      /* st_blocks */
	w32(d + 104, st->st_blksize ? st->st_blksize : 1024); /* st_blksize */
	w32(d + 108, 0);
	w32(d + 112, 0);
	w32(d + 116, 0);
	w32(d + 120, 0); /* flags,gen,spare[2] */
}

/* NetBSD COMPAT_30 struct stat (stat30) -- the 32-bit-time layout a NetBSD ~1.6-5.x
 * (pre-6.0) binary gets from the compat_30 stat/fstat/lstat at 278/279/280.  Unlike
 * COMPAT_12/4.4 (put_guest_stat44), 3.0 had already widened ino_t to 64 bits and put
 * st_mode ahead of st_ino, but time_t was still 32-bit -- so timespec is 8 bytes
 * {int32 tv_sec; long tv_nsec} and there is a birthtimespec.  Layout (VAX, ILP32):
 *   dev 0  mode 4  ino 8(q)  nlink 16  uid 20  gid 24  rdev 28
 *   atim 32(sec 32,nsec 36)  mtim 40  ctim 48  birthtim 56
 *   size 64(q)  blocks 72(q)  blksize 80  flags 84  gen 88  spare[2] 92   sizeof 100
 * Only low halves of the 64-bit fields are filled (little-endian VAX reads the half
 * a program wants); the whole struct is zeroed first so birthtim/flags/gen/spare are 0. */
void
put_guest_stat_nb30(uint32_t d, struct stat *st)
{
	uint64_t ino = st->st_ino;
	int64_t sz = st->st_size, blk = st->st_blocks;
	int i;

	for (i = 0; i < 100; i += 4)
		w32(d + i, 0);
	w32(d + 0,  (uint32_t)st->st_dev);
	w32(d + 4,  st->st_mode);
	w32(d + 8,  (uint32_t)ino);
	w32(d + 12, (uint32_t)(ino >> 32));	/* st_ino, quad */
	w32(d + 16, st->st_nlink);
	w32(d + 20, map_uid(st->st_uid));
	w32(d + 24, map_gid(st->st_gid));
	w32(d + 28, (uint32_t)st->st_rdev);
	w32(d + 32, (uint32_t)st->st_atime);	/* atim.tv_sec (32-bit) */
	w32(d + 40, (uint32_t)st->st_mtime);	/* mtim.tv_sec */
	w32(d + 48, (uint32_t)st->st_ctime);	/* ctim.tv_sec */
	/* birthtim @56 left zero */
	w32(d + 64, (uint32_t)sz);
	w32(d + 68, (uint32_t)(sz >> 32));	/* st_size, quad */
	w32(d + 72, (uint32_t)blk);
	w32(d + 76, (uint32_t)(blk >> 32));	/* st_blocks, quad */
	w32(d + 80, st->st_blksize ? (uint32_t)st->st_blksize : 1024);
	/* st_flags@84, st_gen@88, st_spare[2]@92 left zero */
}

/* NetBSD struct statvfs, the modern layout the "...90" syscalls (483-486)
 * serve; older binaries get the smaller pre-9.99 struct at the compat_90_*
 * numbers.  VAX packing: flag@0 bsize@4 frsize@8 iosize@12
 * (u32); blocks/bfree/bavail/bresvd@16 and files/ffree/favail/fresvd@48 (u64);
 * r/w stats@80; fsidx@112 fsid@120 namemax@124 owner@128; f_spare = u64[4]
 * @132; fstypename@164[32] mntonname@196[1024] mntfromname@1220[1024]
 * mntfromlabel@2244[1024] = 3268 bytes.  Filled from the host filesystem
 * holding `hpath` (or fd), presented as a single ffs root.
 */

static void
w64(uint32_t va, uint64_t v)
{
	w32(va, (uint32_t)v);
	w32(va + 4, (uint32_t)(v >> 32));
}

int
put_guest_statvfs(uint32_t g, const char *hpath, int fd)
{
	struct statvfs sv;
	uint32_t i;

	if (fd >= 0 ? fstatvfs(fd, &sv) : statvfs(hpath ? hpath : "/", &sv))
		return errno;

	for (i = 0; i < NB_STATVFS_SZ; i += 4)
		w32(g + i, 0);

	w32(g + 4, sv.f_bsize ? (uint32_t)sv.f_bsize : 512);   /* f_bsize  */
	w32(g + 8, sv.f_frsize ? (uint32_t)sv.f_frsize : 512); /* f_frsize */
	w32(g + 12, sv.f_bsize ? (uint32_t)sv.f_bsize : 8192); /* f_iosize */
	w64(g + 16, sv.f_blocks);
	w64(g + 24, sv.f_bfree);
	w64(g + 32, sv.f_bavail); /* f_bresvd stays 0 */
	w64(g + 48, sv.f_files);
	w64(g + 56, sv.f_ffree);
	w64(g + 64, sv.f_favail);
	w32(g + 124, sv.f_namemax ? (uint32_t)sv.f_namemax : 255); /* f_namemax */
	w32(g + 128, Guid);					   /* f_owner */
	guest_write(g + 164, "ffs", 4);				   /* f_fstypename */
	guest_write(g + 196, "/", 2);				   /* f_mntonname */
	guest_write(g + 1220, "/dev/ra0a", 10);			   /* f_mntfromname */
	return 0;
}

/* Ultrix `struct fs_data' (<sys/mount.h>), what getmnt(2) hands back.  The
 * header pins the size itself -- "13 * 4 + 2 * 1028 + 113 * 4 = 2560 bytes -
 * KEEP IT THAT WAY - rr" -- and that arithmetic is what fixes the offsets: the
 * thirteenth longword is dev_t and exroot sharing a word, because dev_t is a
 * short on the VAX.  Sizes are in 1K blocks, not the filesystem's own.
 *
 * Same presentation as put_guest_statvfs above: one filesystem, the host one
 * backing the guest's root.  apsim has no mount table to walk -- the guest sees
 * a single namespace through hostpath() -- so reporting one entry is not a
 * simplification of something richer, it is the whole truth about what is
 * mounted from the guest's side.
 */
int
put_ultrix_fs_data(uint32_t g, const char *hpath, int fd)
{
	struct statvfs sv;
	struct stat st;
	uint64_t frs, k;
	uint32_t i;
	int havedev;

	if (fd >= 0 ? fstatvfs(fd, &sv) : statvfs(hpath ? hpath : "/", &sv))
		return errno;

	/* fd_dev has to be the SAME number the guest's stat(2) reports, because
	 * that is how df(1) resolves a path argument: it stats the path and looks
	 * for the mount entry whose device matches.  put_guest_stat42 hands the
	 * guest the host st_dev truncated to 16 bits, so truncate identically
	 * here -- agreeing with the host is not the requirement, agreeing with
	 * the other syscall is.  Left 0 if the stat fails: a device that matches
	 * nothing is better than one that matches the wrong filesystem.
	 */
	havedev = (fd >= 0 ? fstat(fd, &st) : stat(hpath ? hpath : "/", &st)) == 0;

	for (i = 0; i < UL_FS_DATA_SZ; i += 4)
		w32(g + i, 0);

	frs = sv.f_frsize ? sv.f_frsize : (sv.f_bsize ? sv.f_bsize : 512);
	k = frs / 1024 ? frs / 1024 : 1; /* blocks -> 1K units, never zero */

	w32(g + 0, 0x0008);				       /* flags: M_LOCAL */
	w32(g + 4, sv.f_bsize ? (uint32_t)sv.f_bsize : 8192);  /* mtsize */
	w32(g + 8, sv.f_bsize ? (uint32_t)sv.f_bsize : 8192);  /* otsize */
	w32(g + 12, sv.f_bsize ? (uint32_t)sv.f_bsize : 8192); /* bsize */
	w32(g + 16, 0x01);				       /* fstype: GT_ULTRIX */
	w32(g + 20, (uint32_t)sv.f_files);		       /* gtot  */
	w32(g + 24, (uint32_t)sv.f_ffree);		       /* gfree */
	w32(g + 28, (uint32_t)(sv.f_blocks * k));	       /* btot   */
	w32(g + 32, (uint32_t)(sv.f_bfree * k));	       /* bfree  */
	w32(g + 36, (uint32_t)(sv.f_bavail * k));	       /* bfreen */
	/* pgthresh, uid and exroot stay 0 */

	if (havedev)
		w16(g + 48, (uint16_t)st.st_dev); /* dev; see put_guest_stat42 */

	guest_write(g + 52, "/dev/ra0a", 10);   /* devname */
	guest_write(g + 52 + 1028, "/", 2);	/* path -- the mount point */
	return 0;
}

uint32_t load_aout(const char *path);
uint32_t load_image(const char *path);
uint32_t setup_stack(int argc, char **argv, char **envp);
uint32_t setup_stack_nb(int argc, char **argv, char **envp);

/* Knetbsd, NB_ps_strings, NB_mmap_next are defined by the loader (apsim_load.c)
 * and declared extern in apsim.h; used here read-only for the NetBSD ABI.
 */

/* execve: gather argv/envp out of the OLD guest image, tear it down, load
 * the new binary, and rebuild the stack -- then the exec() loop resumes at
 * the new entry.  Runs in the same host process (usually a forked child),
 * so this simply reinitializes the emulated state.  Returns 0 on success
 * (no syscall return -- new image), or an errno.
 */

int
do_execve(uint32_t pathva, uint32_t argvva, uint32_t envpva)
{
	char *path = strdup(hostpath(pathva));
	char *argv[256], *envp[256];
	int argc = 0, envc = 0, i;
	uint32_t p;
	FILE *tf;
	uint32_t entry, sp;

	if (!path)
		return ENOMEM;

	/* verify it exists and is a VAX a.out or ELF before destroying the old image */
	tf = fopen(path, "rb");

	if (!tf) {
		free(path);
		return errno;
	}

	unsigned char m[4];
	uint32_t mag;
	int is_elf;

	if (fread(m, 1, 4, tf) != 4) {
		fclose(tf);
		free(path);
		return ENOEXEC;
	}

	mag = m[0] | m[1] << 8 | m[2] << 16 | (uint32_t)m[3] << 24;
	fclose(tf);
	is_elf = (m[0] == 0x7f && m[1] == 'E' && m[2] == 'L' && m[3] == 'F');

	/* a.out is a classic magic OR a NetBSD/OpenBSD MID-tagged first word. */
	if (!is_elf && mag != 0407 && mag != 0410 && mag != 0413
	    && !aout_midmag(mag, NULL)) {
		free(path);
		return ENOEXEC;
	}

	/* copy argv strings to host memory (still reading the old image) */
	for (p = argvva; argc < 255; p += 4) {
		uint32_t s = r32(p);

		if (!s)
			break;

		char b[1024];
		int n = 0;

		while (n < 1023) {
			char c = rb(s + n);

			b[n++] = c;

			if (!c)
				break;
		}

		b[n] = 0;
		argv[argc] = strdup(b);

		if (!argv[argc]) { /* still before teardown -- safe to bail cleanly */
			while (argc > 0)
				free(argv[--argc]);

			free(path);
			return ENOMEM;
		}

		argc++;
	}

	argv[argc] = 0;

	for (p = envpva; envpva && envc < 255; p += 4) {
		uint32_t s = r32(p);

		if (!s)
			break;

		char b[1024];
		int n = 0;

		while (n < 1023) {
			char c = rb(s + n);

			b[n++] = c;

			if (!c)
				break;
		}

		b[n] = 0;
		envp[envc] = strdup(b);

		if (!envp[envc]) {
			while (envc > 0)
				free(envp[--envc]);

			while (argc > 0)
				free(argv[--argc]);

			free(path);
			return ENOMEM;
		}

		envc++;
	}

	envp[envc] = 0;

	/* exec signal semantics: caught handlers reset to SIG_DFL (their addresses
	 * belong to the old image); ignored stay ignored; the mask is preserved.
	 */

	for (i = 1; i < 32; i++) {
		if (Gsig[i] > 1)
			Gsig[i] = 0;

		Gsig_reliable[i] = 0;
		Gsig_mask[i] = 0;
		Gsig_onstack[i] = 0;
		Gsig_flags[i] = 0;
		NbTramp[i] = 0;
		sync_sigign(i);
	}

	Gonstack = 0;
	AltSp = AltBase = AltSize = 0;
	SigDepth = 0;
	Susp_pending = 0;

	/* tear down and load the new image */

	mem_reset();
	entry = load_image(path);
	sp = Knetbsd ? setup_stack_nb(argc, argv, envc ? envp : 0)
		     : setup_stack(argc, argv, envc ? envp : 0);

	for (i = 0; i < 16; i++)
		R[i] = 0;

	R[SP] = sp;
	R[FP] = sp;
	R[AP] = sp;
	R[PC] = entry;

	if (Knetbsd) {
		R[9] = NB_ps_strings;
		R[7] = 0;
	}

	CC_N = CC_Z = CC_V = CC_C = 0;
	free(path);

	for (i = 0; i < argc; i++)
		free(argv[i]);

	for (i = 0; i < envc; i++)
		free(envp[i]);

	if (Traced) {
		Pending[5] = 1;
		SigRaised = 1;
		GSI[5].code = 3;
	} /* SIGTRAP exec-stop

	   * (si_code TRAP_EXEC) before the first
	   * instruction of the new image; the code
	   * matters -- nbsd gdb re-tags the stopped
	   * thread's ptid only for code > SI_USER
	   */
	return 0;
}

/* ---- System V IPC (VAX11_UNIVERSE=svr2): msgsys 49, semsys 53, shmsys 52 --- *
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
 * Guest ipc_perm: uid@0 gid@2 cuid@4 cgid@6 mode@8 seq@10 (ushort) key@12(long) = 16B
 */

static void
ipcperm_h2g(uint32_t g, const struct ipc_perm *p)
{
	w16(g + 0, p->uid);
	w16(g + 2, p->gid);
	w16(g + 4, p->cuid);
	w16(g + 6, p->cgid);
	w16(g + 8, p->mode);
	w16(g + 10, p->__seq);
	w32(g + 12, (uint32_t)p->__key);
}

void
ipcperm_g2h(uint32_t g, struct ipc_perm *p)
{ /* only user-settable fields */
	p->uid = r16(g + 0);
	p->gid = r16(g + 2);
	p->mode = r16(g + 8);
}

/* clamp a host counter to the 16-bit SVR2 field it must fit in */

static uint16_t
clamp16(unsigned long v)
{
	return v > 0xffff ? 0xffff : (uint16_t)v;
}

/* guest msqid_ds: perm@0 cbytes@24 qnum@26 qbytes@28 lspid@30 lrpid@32
 * (2-byte pad) stime@36 rtime@40 ctime@44 = 48B.  cbytes/qnum/qbytes are
 * 16-bit on SVR2, so host values (Linux MSGMNB is 65536) are clamped.
 */

void
msqid_h2g(uint32_t g, const struct msqid_ds *m)
{
	ipcperm_h2g(g + 0, &m->msg_perm);
	w16(g + 24, clamp16(m->__msg_cbytes));
	w16(g + 26, clamp16(m->msg_qnum));
	w16(g + 28, clamp16(m->msg_qbytes));
	w16(g + 30, (uint16_t)m->msg_lspid);
	w16(g + 32, (uint16_t)m->msg_lrpid);
	w32(g + 36, (uint32_t)m->msg_stime);
	w32(g + 40, (uint32_t)m->msg_rtime);
	w32(g + 44, (uint32_t)m->msg_ctime);
}

void
msqid_g2h(uint32_t g, struct msqid_ds *m)
{ 
	/* IPC_SET: perm + qbytes */
	ipcperm_g2h(g + 0, &m->msg_perm);
	m->msg_qbytes = r16(g + 28);
}

/* guest semid_ds: perm@0 (ptr@16) nsems@20 (2-byte pad) otime@24 ctime@28 = 32B */

void
semid_h2g(uint32_t g, const struct semid_ds *s)
{
	ipcperm_h2g(g + 0, &s->sem_perm);
	w16(g + 20, (uint16_t)s->sem_nsems);
	w32(g + 24, (uint32_t)s->sem_otime);
	w32(g + 28, (uint32_t)s->sem_ctime);
}

/* Guest SVR2 shmid_ds: perm@0(16) segsz@16 reg_rw@20 reg_ro@24 lpid@28
 * cpid@30 nattch@32 cnattch@34 atime@36 dtime@40 ctime@44 = 48 bytes
 * (the region pointers are kernel-internal; presented as 0)
 */

void
shmid_h2g(uint32_t g, const struct shmid_ds *s)
{
	ipcperm_h2g(g + 0, &s->shm_perm);
	w32(g + 16, (uint32_t)s->shm_segsz);
	w32(g + 20, 0);
	w32(g + 24, 0);
	w16(g + 28, (uint16_t)s->shm_lpid);
	w16(g + 30, (uint16_t)s->shm_cpid);
	w16(g + 32, (uint16_t)s->shm_nattch);
	w16(g + 34, 0);
	w32(g + 36, (uint32_t)s->shm_atime);
	w32(g + 40, (uint32_t)s->shm_dtime);
	w32(g + 44, (uint32_t)s->shm_ctime);
}

/* SVR2 semctl command number -> host command number (the GET/SET cmds differ) */

int
semcmd_g2h(int c)
{
	switch (c) {
		case 0:
			return IPC_RMID;
		case 1:
			return IPC_SET;
		case 2:
			return IPC_STAT;
		case 3:
			return GETNCNT;
		case 4:
			return GETPID;
		case 5:
			return GETVAL;
		case 6:
			return GETALL;
		case 7:
			return GETZCNT;
		case 8:
			return SETVAL;
		case 9:
			return SETALL;
		default:
			return -1;
	}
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
 * data@16(i64) udata@24 = 28 bytes.
 */

struct kq Kq[KQ_MAX];

struct kq *
kq_find(int fd)
{
	int i;

	if (fd <= 0)
		return 0; /* 0 marks a free slot, never a kqueue */

	for (i = 0; i < KQ_MAX; i++)

		if (Kq[i].fd == fd)
			return &Kq[i];

	return 0;
}

int64_t
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- KERN_PROC2 (ps): the guest process table from host /proc ---------- *
 * With the real-fork model every guest process IS a host process, so the
 * guest's process table is exactly the set of live host processes running
 * this same apsim binary.  Enumerate /proc, keep entries whose /proc/N/exe
 * matches our own, and translate each /proc/N/stat line into a NetBSD
 * struct kinfo_proc2 (680 bytes; layout verified identical under 4- and
 * 8-byte alignment rules, so the offsets below are safe on any host).  The
 * guest program NAME comes from /proc/N/comm, which load_image publishes
 * via prctl(PR_SET_NAME) at every image load.
 */

int
hostproc_scan(struct hostproc *hp, int max)
{
	static char selfexe[1024];
	static int selflen = -1;
	char p[300], exe[1024];
	DIR *d;
	struct dirent *de;
	int n = 0;

	if (selflen < 0)
		selflen = (int)readlink("/proc/self/exe", selfexe, sizeof selfexe - 1);

	if (selflen <= 0)
		return 0;

	if (!(d = opendir("/proc")))
		return 0;

	while (n < max && (de = readdir(d))) {
		FILE *f;
		int l;
		char *cp, *q;
		struct hostproc *h = &hp[n];

		if (de->d_name[0] < '0' || de->d_name[0] > '9')
			continue;

		snprintf(p, sizeof p, "/proc/%s/exe", de->d_name);
		l = (int)readlink(p, exe, sizeof exe - 1);

		if (l != selflen || memcmp(exe, selfexe, l))
			continue;

		snprintf(p, sizeof p, "/proc/%s/stat", de->d_name);

		if (!(f = fopen(p, "r")))
			continue;

		char line[512];

		if (!fgets(line, sizeof line, f)) {
			fclose(f);
			continue;
		}

		fclose(f);
		cp = strrchr(line, ')');

		if (!cp)
			continue;

		h->pid = atoi(line);
		q = strchr(line, '(');
		h->comm[0] = 0;

		if (q && cp > q) {
			int cl = (int)(cp - q - 1);

			if (cl > 31)
				cl = 31;

			memcpy(h->comm, q + 1, cl);
			h->comm[cl] = 0;
		}

		if (sscanf(cp + 2, "%c %d %d %d %d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %llu",
			   &h->st, &h->ppid, &h->pgrp, &h->sess, &h->tty, &h->utime, &h->stime, &h->starttime) != 8)
			continue;

		n++;
	}

	closedir(d);
	return n;
}

void
kp2_fill(uint32_t g, const struct hostproc *h, uint32_t elemsz)
{
	uint32_t i;
	long hz = sysconf(_SC_CLK_TCK);

	unsigned cpu;
	static char zeros[KP2_SZ];
	uint32_t n = elemsz < KP2_SZ ? elemsz : KP2_SZ;
	(void)n;

	for (i = 0; i < elemsz; i += sizeof zeros)
		guest_write(g + i, zeros, elemsz - i < sizeof zeros ? elemsz - i : sizeof zeros);

#define KP2W(off, v)                         \
	do {                                 \
		if ((off) + 4 <= elemsz)     \
			w32(g + (off), (v)); \
	}                                    \
	while (0)

	KP2W(104, h->tty ? 0x01 : 0);		     /* p_eflag: EPROC_CTTY */
	KP2W(112, (h->tty ? 0x00000002 : 0) | 0x80); /* p_flag: P_CONTROLT|P_SINTR
						      * (sleeps show S, not D)
						      */
	KP2W(116, h->pid);
	KP2W(120, h->ppid);
	KP2W(124, h->sess);
	KP2W(128, h->pgrp);
	KP2W(132, h->tty ? h->pgrp : 0); /* p_tpgid (approx) */
	KP2W(136, Guid);
	KP2W(140, Guid);
	KP2W(144, Ggid);
	KP2W(148, Ggid);
	KP2W(152, Ggid);

	if (216 + 2 <= elemsz)
		w16(g + 216, 1);			    /* one group */

	KP2W(220, h->tty ? (uint32_t)h->tty : 0xffffffffu); /* p_tdev; NODEV if none */
	cpu = hz > 0 ? (unsigned)((h->utime + h->stime) / hz) : 0;
	KP2W(228, cpu);
	KP2W(232, 0); /* p_rtime = cpu seconds */

	if (360 < elemsz) {
		unsigned char st;

		switch (h->st) { /* LSRUN..: R->onproc S/D/I->sleep T->stop Z->zomb */
			case 'R':
				st = 7;
				break;
			case 'T':
			case 't':
				st = 4;
				break;
			case 'Z':
				st = 5;
				break;
			default:
				st = 3;
				break;
		}

		wb(g + 360, st);
	}

	if (363 < elemsz)
		wb(g + 363, 20); /* p_nice = NZERO (else ps flags '<') */

	if (368 < elemsz) {
		uint32_t cl = (uint32_t)strlen(h->comm);

		if (cl > 23)
			cl = 23;

		guest_write(g + 368, h->comm, cl);
	}

	KP2W(432, 64);
	KP2W(436, 16);
	KP2W(440, 32);
	KP2W(444, 8); /* vm pages (fiction) */

	if (456 + 4 <= elemsz) {
		long bt = (long)time(0); /* start = now - uptime + starttime */
		FILE *uf = fopen("/proc/uptime", "r");
		double up = 0;

		if (uf) {
			if (fscanf(uf, "%lf", &up) != 1)
				up = 0;

			fclose(uf);
		}

		bt -= (long)up;
		KP2W(448, 1); /* p_uvalid */
		KP2W(456, (uint32_t)(bt + (hz > 0 ? (long)(h->starttime / hz) : 0)));
		KP2W(464, hz > 0 ? (uint32_t)(h->utime / hz) : 0);
		KP2W(472, hz > 0 ? (uint32_t)(h->stime / hz) : 0);
	}

	if (648 < elemsz)
		guest_write(g + 648, "netbsd", 7); /* p_ename */

	KP2W(608, h->tty ? 2 : 0);		   /* p_realflag ~ P_CONTROLT */
	KP2W(616, 1);
	KP2W(624, 1);			 /* p_nlwps / p_nrlwps */
	KP2W(632, h->st == 'Z' ? 5 : 2); /* p_realstat: SZOMB / SACTIVE */
	KP2W(640, Guid);
	KP2W(644, Ggid); /* p_svuid / p_svgid */
#undef KP2W
}

/* OpenBSD KERN_PROC (1.66) hands back struct kinfo_proc, 608 bytes -- an older,
 * smaller layout than NetBSD's kinfo_proc2 above, with different offsets (from
 * OpenBSD 5.4 sys/sysctl.h; VAX 4-byte packing).  Same host source (hostproc),
 * just a second marshaller.  ps reads p_uvalid to decide whether the u* time
 * fields count, so it must be set or the TIME column stays blank. */
void
kp_fill_obsd(uint32_t g, const struct hostproc *h, uint32_t elemsz)
{
	uint32_t i;
	long hz = sysconf(_SC_CLK_TCK);
	static char zeros[KP_OBSD_SZ];

	for (i = 0; i < elemsz; i += sizeof zeros)
		guest_write(g + i, zeros, elemsz - i < sizeof zeros ? elemsz - i : sizeof zeros);

#define KPW(off, v)                          \
	do {                                 \
		if ((off) + 4 <= elemsz)     \
			w32(g + (off), (v)); \
	}                                    \
	while (0)

	KPW(96,  h->tty ? 0x01 : 0);		    /* p_eflag: EPROC_CTTY  */
	KPW(104, (h->tty ? 0x00000002 : 0) | 0x80); /* p_flag: P_CONTROLT|P_SINTR */
	KPW(108, h->pid);
	KPW(112, h->ppid);
	KPW(116, h->sess);			    /* p_sid   */
	KPW(120, h->pgrp);			    /* p__pgid */
	KPW(124, h->tty ? h->pgrp : 0);		    /* p_tpgid */
	KPW(128, Guid);				    /* p_uid   */
	KPW(132, Guid);				    /* p_ruid  */
	KPW(136, Ggid);				    /* p_gid   */
	KPW(140, Ggid);				    /* p_rgid  */
	KPW(144, Ggid);				    /* p_groups[0] */

	if (208 + 2 <= elemsz)
		w16(g + 208, 1);		    /* p_ngroups */

	KPW(212, h->tty ? (uint32_t)h->tty : 0xffffffffu); /* p_tdev; NODEV if none */
	KPW(220, hz > 0 ? (uint32_t)((h->utime + h->stime) / hz) : 0); /* p_rtime_sec */

	if (304 < elemsz) {
		unsigned char st;

		switch (h->st) { /* SIDL..: R->onproc S/D/I->sleep T->stop Z->dead */
			case 'R':
				st = 7;
				break;

			case 'T':
			case 't':
				st = 4;
				break;

			case 'Z':
				st = 5;
				break;

			default:
				st = 3;
				break;
		}

		wb(g + 304, st); /* p_stat */
	}

	if (307 < elemsz)
		wb(g + 307, 20); /* p_nice = NZERO (else ps flags '<') */

	if (312 < elemsz) {
		uint32_t cl = (uint32_t)strlen(h->comm);

		if (cl > 23)
			cl = 23; /* KI_MAXCOMLEN-1 */

		guest_write(g + 312, h->comm, cl);
	}

	if (400 + 4 <= elemsz) { /* p_uvalid + the u* timevals */
		long bt = (long)time(0);
		FILE *uf = fopen("/proc/uptime", "r");
		double up = 0;

		if (uf) {
			if (fscanf(uf, "%lf", &up) != 1)
				up = 0;

			fclose(uf);
		}

		bt -= (long)up;
		w32(g + 400, 1); /* p_uvalid (int64; low word nonzero) */
		KPW(408, (uint32_t)(bt + (hz > 0 ? (long)(h->starttime / hz) : 0))); /* p_ustart_sec */
		KPW(416, hz > 0 ? (uint32_t)(h->utime / hz) : 0);		 /* p_uutime_sec */
		KPW(420, hz > 0 ? (uint32_t)((h->utime % hz) * (1000000 / hz)) : 0);
		KPW(424, hz > 0 ? (uint32_t)(h->stime / hz) : 0);		 /* p_ustime_sec */
		KPW(428, hz > 0 ? (uint32_t)((h->stime % hz) * (1000000 / hz)) : 0);
	}

	KPW(560, Guid); /* p_svuid */
	KPW(564, Ggid); /* p_svgid */

	if (568 < elemsz)
		guest_write(g + 568, "native", 7); /* p_emul */
#undef KPW
}
