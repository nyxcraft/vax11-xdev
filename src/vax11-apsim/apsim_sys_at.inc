/*
 * apsim_sys_at.inc -- Privileged no-ops (mount/umount/acct/reboot/chroot/swapon/
 * settimeofday/adjtime/quota/mlock*) and the POSIX *at family
 * (linkat/renameat/mkdirat/faccessat/fchmodat/fchownat/fstatat/
 * utimensat/paccept/openat/readlinkat/symlinkat/unlinkat), clock_nanosleep
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 21:  /* mount(type, dir, flags, data) */
		case 22:  /* umount(path) */
		case 51:  /* acct(path) -- turn process accounting on */
		case 55:  /* reboot(howto) */
		case 61:  /* chroot(path) */
		case 85:  /* swapon(path) */
		case 122: /* settimeofday(tv, tz) */
		case 140: /* adjtime(delta, olddelta) */
		case 148: /* setquota(special, file) */
		case 149: /* quota(cmd, uid, arg, addr) */
		case 203: /* mlock(addr, len) */
		case 204: /* munlock(addr, len) */
		case 242: /* mlockall(flags) */
		case 243: /* munlockall() */
			e = EPERM;
			break;

		/* ---- the *at family (NetBSD 10 coreutils reach for these; ln was the
		* first to hit linkat).  dirfd passes through (AT_FDCWD is -100 on both
		* sides); an absolute path still takes the guest-root mapping, and a
		* host *at call ignores its dirfd for an absolute path, so both cases
		* compose.  The AT_* flag
		* bits differ: NetBSD EACCESS/NOFOLLOW/FOLLOW/REMOVEDIR =
		* 0x100/0x200/0x400/0x800 vs Linux 0x200/0x100/0x400/0x200. ----
		*/

	#define AT_G2H(f) (((f) & 0x100 ? AT_EACCESS : 0) | ((f) & 0x200 ? AT_SYMLINK_NOFOLLOW : 0) | ((f) & 0x400 ? AT_SYMLINK_FOLLOW : 0) | ((f) & 0x800 ? AT_REMOVEDIR : 0))

	/* The guest's AT_FDCWD and the host's are both -100 -- two constants that
	 * happen to agree rather than one shared one, which is why the conversion
	 * is written out instead of passing the value through.  Naming it keeps
	 * that reasoning in one place rather than restating -100 at each of the
	 * twelve call sites. */
	#define ATFD(f) ((int32_t)(f) == -100 ? AT_FDCWD : (int)(f))

		case 457: { /* linkat(fd1, name1, fd2, name2, flags) */
			int f1 = (int32_t)sysarg(argbase, 0), f2 = (int32_t)sysarg(argbase, 2);
			char *n1, *n2;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			n1 = strdup(hostpath(sysarg(argbase, 1)));
			n2 = strdup(hostpath(sysarg(argbase, 3)));

			if (!n1 || !n2) { /* OOM: never pass a NULL path to linkat */
				free(n1);
				free(n2);
				e = ENOMEM;
				break;
			}

			rv = linkat(ATFD(f1), n1, ATFD(f2), n2,
					AT_G2H(sysarg(argbase, 4)) & AT_SYMLINK_FOLLOW);

			if (rv < 0)
				e = errno;

			free(n1);
			free(n2);
			break;
		}

		case 458: { /* renameat(fromfd, from, tofd, to) */
			int f1 = (int32_t)sysarg(argbase, 0), f2 = (int32_t)sysarg(argbase, 2);
			char *n1, *n2;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			n1 = strdup(hostpath_nf(sysarg(argbase, 1)));
			n2 = strdup(hostpath_nf(sysarg(argbase, 3)));

			if (!n1 || !n2) { /* OOM: never pass a NULL path to renameat */
				free(n1);
				free(n2);
				e = ENOMEM;
				break;
			}

			rv = renameat(ATFD(f1), n1, ATFD(f2), n2);

			if (rv < 0)
				e = errno;

			free(n1);
			free(n2);
			break;
		}

		case 461: { /* mkdirat(fd, path, mode) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = mkdirat(ATFD(fd), hostpath(sysarg(argbase, 1)), sysarg(argbase, 2) & 07777);

			if (rv < 0)
				e = errno;

			break;
		}

		case 462: { /* faccessat(fd, path, mode, flag) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = faccessat(ATFD(fd), hostpath(sysarg(argbase, 1)),
					sysarg(argbase, 2), AT_G2H(sysarg(argbase, 3)));

			if (rv < 0)
				e = errno;

			break;
		}

		case 463: { /* fchmodat(fd, path, mode, flag) */
			int fd = (int32_t)sysarg(argbase, 0);
			uint32_t fl = sysarg(argbase, 3);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fl & 0x200) {
				rv = 0;
				break;
			} /* NOFOLLOW = lchmod: symlink modes are a no-op */

			rv = fchmodat(ATFD(fd), hostpath(sysarg(argbase, 1)), sysarg(argbase, 2) & 07777, 0);

			if (rv < 0)
				e = errno;

			break;
		}

		case 464: { /* fchownat(fd, path, uid, gid, flag) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = fchownat(ATFD(fd), hostpath(sysarg(argbase, 1)),
					(uid_t)sysarg(argbase, 2), (gid_t)sysarg(argbase, 3),
					AT_G2H(sysarg(argbase, 4)) & AT_SYMLINK_NOFOLLOW);

			if (rv < 0)
				e = errno;

			break;
		}

		case 466: { /* fstatat(fd, path, buf, flag) */
			int fd = (int32_t)sysarg(argbase, 0);
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fstatat(ATFD(fd), hostpath(sysarg(argbase, 1)), &st,
					AT_G2H(sysarg(argbase, 3)) & AT_SYMLINK_NOFOLLOW) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 2), &st);

			break;
		}

		case 467: { /* utimensat(fd, path, ts[2], flag) -- timespec {sec64, nsec}
				* = 12 bytes each; UTIME_NOW/OMIT values match Linux
				*/
			int fd = (int32_t)sysarg(argbase, 0);
			uint32_t tp = sysarg(argbase, 2);
			struct timespec ts[2];

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				ts[0].tv_sec = (int32_t)r32(tp + 0);
				ts[0].tv_nsec = (int32_t)r32(tp + 8);
				ts[1].tv_sec = (int32_t)r32(tp + 12);
				ts[1].tv_nsec = (int32_t)r32(tp + 20);
			}

			rv = utimensat(ATFD(fd), hostpath(sysarg(argbase, 1)), tp ? ts : 0,
					AT_G2H(sysarg(argbase, 3)) & AT_SYMLINK_NOFOLLOW);

			if (rv < 0)
				e = errno;

			break;
		}

		case 456: { /* paccept(s, name, anamelen, mask, flags) -- NetBSD's accept
			     * with SOCK_* creation flags and a signal mask applied for
			     * the duration of the wait */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;
			uint32_t mp = sysarg(argbase, 3);
			int hf = 0, fl = (int)sysarg(argbase, 4);
			uint32_t oldmask = Gsigmask;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fl & 0x10000000)
				hf |= SOCK_CLOEXEC; /* same high bits as socket(2) */

			if (fl & 0x20000000)
				hf |= SOCK_NONBLOCK;

			/* A non-null mask replaces the LWP's blocked set while the
			 * accept waits, exactly as pselect does; apsim keeps the
			 * guest set in word 0 of the sigset. */
			if (mp)
				Gsigmask = r32(mp);

			gil_block_enter();
			rv = accept4(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl, hf);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (mp)
				Gsigmask = oldmask;

			if (rv < 0)
				break;

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 468: { /* openat(fd, path, flags, mode) -- flags translated by the
			     * same open_flags_g2h() the open handler (case 5) uses */
			int fd = (int32_t)sysarg(argbase, 0);
			int lockmode, hf;
			char pbuf[2048];
			char *p;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			hf = open_flags_g2h(sysarg(argbase, 2), &lockmode);
			snprintf(pbuf, sizeof pbuf, "%s", hostpath(sysarg(argbase, 1)));
			p = pbuf;
			gil_block_enter(); /* blocks on a FIFO; see case 5 */
			rv = openat(ATFD(fd), p, hf, sysarg(argbase, 3) & 07777);
			gil_block_leave();

			if (rv >= 0 && open_apply_lock((int)rv, lockmode, hf) < 0)
				rv = -1; /* O_SHLOCK/O_EXLOCK denied: fd already closed */

			if (rv < 0)
				e = errno;
			else {
				struct stat st; /* snapshot directories for read() */

				if (fstat(rv, &st) == 0 && S_ISDIR(st.st_mode))
					dir_open((int)rv, p);
			}

			break;
		}

		case 469: { /* readlinkat(fd, path, buf, bufsiz) */
			int fd = (int32_t)sysarg(argbase, 0);
			char hb[1024];
			long n;
			uint32_t gb = sysarg(argbase, 2), gl = sysarg(argbase, 3);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (gl > sizeof hb)
				gl = sizeof hb;

			n = readlinkat(ATFD(fd), hostpath_nf(sysarg(argbase, 1)), hb, gl);

			if (n < 0) {
				e = errno;
				break;
			}

			guest_write(gb, hb, n);
			rv = n;
			break;
		}

		case 470: { /* symlinkat(target, fd, linkpath) */
			int fd = (int32_t)sysarg(argbase, 1);
			char *t, *l;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			t = strdup(gstr(sysarg(argbase, 0))); /* target is NOT root-mapped */
			l = strdup(hostpath_nf(sysarg(argbase, 2)));

			if (!t || !l) { /* OOM: never pass a NULL path to symlinkat */
				free(t);
				free(l);
				e = ENOMEM;
				break;
			}

			rv = symlinkat(t, ATFD(fd), l);

			if (rv < 0)
				e = errno;

			free(t);
			free(l);
			break;
		}

		case 471: { /* unlinkat(fd, path, flag) */
			int fd = (int32_t)sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = unlinkat(ATFD(fd), hostpath_nf(sysarg(argbase, 1)),
					AT_G2H(sysarg(argbase, 2)) & AT_REMOVEDIR);

			if (rv < 0)
				e = errno;

			break;
		}

		case 477: { /* clock_nanosleep(clock, flags, rqtp, rmtp) -- sleep(1) uses
				* this now; timespec is the 64-bit-time_t {sec64, nsec}
				*/
			int clk = (int)sysarg(argbase, 0), fl = (int)sysarg(argbase, 1), err;
			uint32_t rq = sysarg(argbase, 2), rm = sysarg(argbase, 3);
			struct timespec req, rem;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			req.tv_sec = (int32_t)r32(rq + 0);
			req.tv_nsec = (int32_t)r32(rq + 8);
			memset(&rem, 0, sizeof rem);
			gil_block_enter(); /* a sleep must not freeze sibling LWPs */
			err = clock_nanosleep(clk == 3 ? CLOCK_MONOTONIC : CLOCK_REALTIME,
						(fl & 1) ? TIMER_ABSTIME : 0, &req, &rem);
			gil_block_leave();

			if (err) {
				e = err;

				if (err == EINTR && rm && !(fl & 1)) {
					w32(rm + 0, (uint32_t)rem.tv_sec);
					w32(rm + 4, 0);
					w32(rm + 8, (uint32_t)rem.tv_nsec);
				}
			}
			else
				rv = 0;

			break;
		}

		/* stat30 struct: __stat30 is STD 387/388/389 on NetBSD 3.0-5.x (the
		 * number a real 5.x binary calls) and COMPAT_30 278/279/280 on 6.0+
		 * (kept for old binaries) -- same 100-byte layout, so both reach here. */
