/*
 * apsim_sys_ultrix.inc -- Ultrix-32 extensions: uname, getdirentries, lockf, ustat,
 * sigpending, the NFS calls, utc_*, aud*, start/stopcpu, set/getsysinfo,
 * exportfs, get/setdomainname, getmnt
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 158: { /* uname(buf) [Ultrix] -- the System V utsname, which
				* Ultrix gives its own number instead of routing
				* through utssys(57).
				*
				* The five fields are SYS_NMLN = 32 bytes each, not
				* the 9 that System III and early System V used, so
				* the struct is 160 bytes.  Both 2.0 and 4.5 agree on
				* 32 (2.0 gets it from <limits.h>, 4.5 from its own
				* __SYS_NMLN).  Getting this wrong is quiet rather
				* than loud: sysname sits at offset 0 under EITHER
				* width, so a `uname' that prints the system name
				* looks perfectly correct while every later field is
				* read from the wrong place -- and the untouched tail
				* of the guest's struct is whatever was there before.
				*/
			char u[5 * 32], hn[65];
			size_t n;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			memset(u, 0, sizeof u);
			memcpy(u, "ULTRIX", 6); /* sysname */

			if (gethostname(hn, sizeof hn) != 0)
				strcpy(hn, "apsim");

			hn[31] = 0;
			memcpy(u + 32, hn, strlen(hn)); /* nodename */

			n = strlen(Urelease); /* release; see APSIM_ULTRIX */

			if (n > 31)
				n = 31;

			memcpy(u + 64, Urelease, n);
			memcpy(u + 96, "0", 1);	    /* version */
			memcpy(u + 128, "VAX", 3);  /* machine -- what else */
			guest_write(sysarg(argbase, 0), u, sizeof u);
			rv = 0;
			break;
		}

		case 164: { /* getdirentries(fd, buf, nbytes, basep) [Ultrix]
				*
				* 4.2BSD read a directory with read(2); Ultrix added
				* this call, and its getwd() uses it -- which is why
				* pwd(1) was the first thing to fail.  apsim already
				* snapshots a directory into the guest's own record
				* format when it is opened (apsim_io.c dir_build), and
				* read() serves from that snapshot, so this is the same
				* buffer handed out through a different door.
				*
				* basep receives the offset the read STARTED at, which
				* is what a caller rewinds to; the snapshot offset is
				* that position.
				*/
			uint32_t fd = sysarg(argbase, 0), buf = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2), basep = sysarg(argbase, 3);
			struct dirsnap *ds;
			long avail;

			if (!Kvm && !Kultrix) {
				e = ENOSYS;
				break;
			}

			ds = dir_find((int)fd);

			if (!ds) { /* not a directory, or never opened as one */
				e = ENOTDIR;
				break;
			}

			if (basep)
				w32(basep, (uint32_t)ds->off);

			avail = ds->len - ds->off;

			if (avail <= 0)
				n = 0;
			else if ((uint64_t)n > (uint64_t)avail)
				n = (uint32_t)avail;

			guest_write(buf, ds->buf + ds->off, n);
			ds->off += n;
			rv = n;
			break;
		}

		case 161: { /* lockf(fd, function, size) [Ultrix 1.2+]
				*
				* System V record locking, on the segment starting at the
				* CURRENT file offset -- not at 0, which is the mistake
				* this comment exists to prevent: l_whence is SEEK_CUR.
				* size 0 means "to the end of the file", which fcntl
				* spells l_len = 0 too, so it passes straight through.
				*/
			int fd = (int)sysarg(argbase, 0), fn = (int)sysarg(argbase, 1);
			int32_t sz = (int32_t)sysarg(argbase, 2);
			struct flock fl;
			int cmd, r;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			memset(&fl, 0, sizeof fl);
			fl.l_whence = SEEK_CUR;
			fl.l_start = 0;
			fl.l_len = sz;

			switch (fn) {
			case 0:	 /* F_ULOCK */
				fl.l_type = F_UNLCK;
				cmd = F_SETLK;
				break;

			case 1:	 /* F_LOCK -- blocks until it can take the lock */
				fl.l_type = F_WRLCK;
				cmd = F_SETLKW;
				break;

			case 2:	 /* F_TLOCK -- take it or fail */
				fl.l_type = F_WRLCK;
				cmd = F_SETLK;
				break;

			case 3:	 /* F_TEST -- is anyone else holding it? */
				fl.l_type = F_WRLCK;
				cmd = F_GETLK;
				break;

			default:
				e = EINVAL;
				goto lockf_done;
			}

			if (cmd == F_SETLKW) {
				gil_block_enter(); /* waits on another process's lock */
				r = fcntl(fd, cmd, &fl);
				gil_block_leave();
			}
			else
				r = fcntl(fd, cmd, &fl);

			if (r < 0) {
				e = errno;
				break;
			}

			if (fn == 3) { /* F_TEST reports through the struct, not the rv */
				if (fl.l_type != F_UNLCK) {
					e = EACCES;
					break;
				}
			}

			rv = 0;
lockf_done:
			break;
		}

		case 162: { /* ustat(dev, buf) [Ultrix 1.2+] -- free space by device
				*
				* Ultrix's struct ustat is NOT the classic System V one:
				* f_fname is 512 bytes here, not 6, so the struct is 526
				* and f_fpack sits at 520.  Taken from the distribution's
				* own <sys/ustat.h> rather than from what the name implies.
				*
				* dev is ignored for the same reason getmnt reports one
				* filesystem: apsim presents a single namespace, so there
				* is only one answer to give.  f_fname and f_fpack are the
				* superblock's own labels, which apsim has none of, and
				* are left NUL rather than filled with something invented.
				*/
			uint32_t bp = sysarg(argbase, 1);
			struct statvfs sv;
			char u[526];

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			if (statvfs(Root ? Root : "/", &sv)) {
				e = errno;
				break;
			}

			memset(u, 0, sizeof u);
			guest_write(bp, u, sizeof u); /* NUL the whole 526 bytes first */
			w32(bp + 0, (uint32_t)sv.f_bfree); /* f_tfree, in fs blocks */
			w32(bp + 4, (uint32_t)sv.f_ffree); /* f_tinode */
			rv = 0;
			break;
		}

		case 171: { /* sigpending(set) [Ultrix 3.0+]
				*
				* "the set of signals that are blocked from delivery and
				* pending", per the distribution's own sigpending(2).  Both
				* halves matter: apsim tracks arrivals in Pending[] and the
				* per-LWP block mask in Gsigmask, and reporting the first
				* without the second would name signals that are on their
				* way in rather than held back.
				*
				* sigset_t is `int' on Ultrix -- a 32-bit mask, bit (sig-1),
				* the same shape sigblock(109) already uses.
				*/
			uint32_t sp = sysarg(argbase, 0);
			uint32_t m = 0;
			int i;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			for (i = 1; i < 32; i++)
				if (Pending[i])
					m |= 1u << (i - 1);

			w32(sp, m & Gsigmask);
			rv = 0;
			break;
		}

		case 165: /* nfs_biod()  [Ultrix 2.0+] */
		case 166: /* nfs_getfh(fd, fhp) */
		case 167: /* nfs_svc(sock) -- become an NFS server thread */
			/* The NFS server group, refused for the reason exportfs below
			 * is: apsim is one process serving one guest, with nothing for
			 * a remote client to reach.  nfs_svc in particular never
			 * returns on a real system -- it becomes a kernel server
			 * thread -- so answering it would hang the guest in a loop
			 * waiting for requests that cannot arrive.
			 */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 233: /* utc_gettime(tsp, tvp) [Ultrix 4.5, "same as OSF/1"] */
		case 234: /* utc_adjtime(...) */
			/* Left unimplemented deliberately rather than by omission.
			 * These arrived with 4.5 and the distribution documents them
			 * nowhere: no man page, no header beyond the syscall.h line
			 * naming them.  Guessing an argument layout for a call that
			 * hands back a timestamp is how a guest ends up with a
			 * plausible wrong clock, which is worse than no clock -- and
			 * nothing in the 4.5 corpus asks for either.
			 */
			e = ENOSYS;
			break;

		case 252: /* audcntl(cmd, ...) [Ultrix 4.5] */
		case 253: /* audgen(event, tokenp, argp) */
			/* The security auditing subsystem, which chfn and chsh want
			 * before they will edit a password file.  apsim keeps no audit
			 * trail, and a guest told its audit record was written when
			 * none was is worse off than one told auditing is unavailable.
			 */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 254: /* startcpu(cpu) [Ultrix 4.5] */
		case 255: /* stopcpu(cpu) */
			/* Multiprocessor control.  apsim has no CPUs to start or stop
			 * -- the guest's LWPs are host threads -- so this is refused
			 * rather than faked.  The only callers are the commands of the
			 * same name, whose entire job is this call.
			 */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 257: /* setsysinfo(op, buffer, nbytes, arg, flag) [Ultrix 3.0+]
			   *
			   * The counterpart to getsysinfo(256).  Accepted and
			   * discarded, which is the right shape here where it was the
			   * wrong one for exportfs: everything it sets is read back
			   * through getsysinfo, and getsysinfo answers from apsim's
			   * own fixed view rather than from stored state, so a guest
			   * never sees a value it set come back changed.  What it
			   * would set -- machine-check handling, UAC fixup policy --
			   * has no meaning without an MMU or a real CPU underneath.
			   */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			rv = 0;
			break;

		case 168: /* exportfs(name, rootuid, exflags) [Ultrix 2.2 and later]
			   *
			   * Makes a local filesystem mountable by a remote NFS
			   * client.  Refused, and deliberately: apsim is one
			   * process serving one guest, with no NFS server and no
			   * mount table, so there is nothing for a client to
			   * reach.  This is the one place where accepting and
			   * discarding -- what setdomainname below does -- would
			   * be the wrong shape.  That works because a guest reads
			   * its domain back through getdomainname and gets a
			   * consistent answer; an export has no read-back, its
			   * only effect is on machines that cannot exist here, so
			   * success would be a claim rather than a simplification.
			   * mountd(8) would then answer MOUNT requests for a
			   * filesystem nothing can serve.
			   *
			   * EPERM, not ENOSYS: Ultrix has this call.  Refusing on
			   * privilege is both true for an unprivileged guest and
			   * the answer mountd is written to cope with -- it is
			   * what a non-root invocation gets on real hardware.
			   *
			   * Gated like the rest: NetBSD spends 168 on
			   * __futex_get_robust_list.
			   */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			e = EPERM;
			break;

		case 169: /* getdomainname(name, namelen) [Ultrix] */
		case 170: { /* setdomainname(name, namelen) [Ultrix] -- accepted and
				* discarded: the host's domain is not the guest's to
				* set, and a guest that sets one only ever reads it
				* back through 169, which answers from the same place.
				*/
			uint32_t np = sysarg(argbase, 0);
			int dnl = (int)sysarg(argbase, 1);
			const char *dom = getenv("APSIM_DOMAIN");
			size_t dl;

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			if (code == 170) { /* accept, do not apply */
				rv = 0;
				break;
			}

			if (!dom)
				dom = "";

			dl = strlen(dom) + 1;

			if (dnl < 0 || (size_t)dnl < dl) {
				e = EINVAL;
				break;
			}

			guest_write(np, dom, dl);
			rv = 0;
			break;
		}

		case 163: { /* getmnt(start, buf, nbytes, mode, path) [Ultrix]
				*
				* What df(1) uses -- 4.2BSD had no statfs, so DEC
				* added this instead, and it was the one call left
				* unimplemented across a sweep of all 327 command
				* binaries in the 3.0 userland.
				*
				* mode picks the question, not just the freshness:
				* *_ONE names a path, *_FD names a descriptor, and
				* *_MANY walks the mount table from *start, which the
				* caller seeds with 0 and the kernel advances.  The
				* NOSTAT_ forms promise not to block, which costs
				* apsim nothing -- statvfs is a local call either way.
				*
				* mode 0 is the call as it stood BEFORE 3.0 added the
				* argument -- 2.0 has no STAT_/NOSTAT_ constants at
				* all, and its df passes 0 there and means "walk the
				* table".  Reading that as an invalid mode is what made
				* 2.0's df report "cannot get mount info" while 3.0's
				* worked, so 0 is the walk.
				*
				* The return value is a COUNT of fs_data structures,
				* and 0 is how *_MANY says the walk is finished.
				*/
			uint32_t sp = sysarg(argbase, 0), buf = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2), mode = sysarg(argbase, 3);
			uint32_t pa = sysarg(argbase, 4);
			int many = (mode <= 2);		      /* NOSTAT/STAT_MANY, and
						               * 0 == the pre-3.0 call */
			int byfd = (mode == 5 || mode == 6);  /* NOSTAT/STAT_FD   */
			int one = (mode == 3 || mode == 4);   /* NOSTAT/STAT_ONE  */

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			if ((!many && !byfd && !one) || n < UL_FS_DATA_SZ) {
				e = EINVAL;
				break;
			}

			if (many) {
				/* apsim presents one filesystem, so the walk is
				 * one entry long: report it when *start is 0 and
				 * say "done" on the call after. */
				if (sp && r32(sp)) {
					rv = 0;
					break;
				}

				e = put_ultrix_fs_data(buf, Root ? Root : "/", -1);

				if (e)
					break;

				if (sp)
					w32(sp, 1);
			}
			else {
				e = byfd ? put_ultrix_fs_data(buf, 0, (int)pa)
					 : put_ultrix_fs_data(buf, hostpath(pa), -1);

				if (e)
					break;
			}

			rv = 1;
			break;
		}

		case 256: { /* getsysinfo(op, buffer, nbytes, start, arg) [Ultrix]
				*
				* DEC's own introspection call, in the "Ultrix
				* Private" range above 250.  It arrived with 3.0 --
				* 2.0's syscall.h stops at 170 and has no sysinfo of
				* any kind -- and by 4.x the startup code asks it for
				* GSI_PROG_ENV before main() runs, which is why every
				* 4.5 binary, pwd and ls included, stopped here
				* rather than somewhere more meaningful.  Answering
				* it for a 2.0 guest costs nothing: a 2.0 binary
				* never makes the call.
				*
				* The contract is a COUNT, not a status: 1 means the
				* buffer was filled, 0 means "no such information on
				* this system", -1 is a real error.  0 is therefore a
				* truthful answer for everything apsim has nothing to
				* say about, and a caller that treats it as fatal would
				* do so on real hardware lacking the feature too.
				*/
			uint32_t op = sysarg(argbase, 0), buf = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2);

			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			switch (op) {
			case 1: /* GSI_PROG_ENV -- the process's compatibility mode.
				 * A_BSD (0) from <sys/exec.h>: "all pre-V2.4 a.outs
				 * and BSD", which is exactly what apsim loads.  It
				 * is not A_POSIX (2); claiming that would change how
				 * libc handles signals and pathname limits. */
				if (n < 4) {
					e = EINVAL;
					break;
				}

				w32(buf, 0);
				rv = 1;
				break;

			default:
				rv = 0; /* not available -- the documented answer */
				break;
			}

			break;
		}

		/* ---- calls the personalities define that apsim had left silent -------
		 * Split three ways, and the split is the point.  Some are real work the
		 * host can do; some are privileged operations an unprivileged guest
		 * would be refused on real hardware, where EPERM is the faithful answer
		 * and not a shrug; the rest stay ENOSYS because nothing here can stand
		 * in for them, and those are listed in docs/syscalls/ rather than given
		 * an empty case that only looks like an implementation.
		 */

