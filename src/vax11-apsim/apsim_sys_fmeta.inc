/*
 * apsim_sys_fmeta.inc -- File metadata & misc kernel state: mknod/chown/utime/ftime,
 * profil, symlink/readlink, truncate/ftruncate, mkdir/rmdir, readv,
 * getrusage, set/getitimer, fsync/fchown/fchmod/flock/utimes, killpg,
 * set/getpriority, get/setgroups, get/setrlimit, get/sethostname/hostid
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 14: /* mknod(path, mode, dev) */
			if (mknod(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1), sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 16: /* chown(name, uid, gid) */
			if (chown(hostpath(sysarg(argbase, 0)), (uid_t)sysarg(argbase, 1), (gid_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 30: { /* utime(file, time_t timep[2]) -- {actime, modtime}, or 0 = now */
			uint32_t tp = sysarg(argbase, 1);
			char *p = hostpath(sysarg(argbase, 0));

			if (tp) {
				struct timeval tv[2];

				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = 0;
				tv[1].tv_sec = (int32_t)r32(tp + 4);
				tv[1].tv_usec = 0;

				if (utimes(p, tv) < 0)
					e = errno;
			}
			else if (utimes(p, 0) < 0)
				e = errno;

			break;
		}

		case 35: { /* ftime(struct timeb *) -- {time, millitm, timezone, dstflag} */
			uint32_t tp = sysarg(argbase, 0), sec, ms = 0;
			char *ep = getenv("APSIM_EPOCH");

			if (ep)
				sec = (uint32_t)strtoul(ep, 0, 0);
			else if (getenv("APSIM_DET"))
				sec = 1000000000;
			else {
				struct timeval htv;

				gettimeofday(&htv, 0);
				sec = (uint32_t)htv.tv_sec;
				ms = (uint32_t)(htv.tv_usec / 1000);
			}

			if (tp) {
				w32(tp + 0, sec);
				w16(tp + 4, ms);
				w16(tp + 6, 0);
				w16(tp + 8, 0);
			}

			rv = 0;
			break;
		}

		case 44: /* profil(buff, bufsiz, offset, scale) -- accepted (no PC sampling) */
			rv = 0;
			break;

		case 57:	     /* symlink(target,linkpath) [BSD]  /  utssys(cbuf,mv,type) [System III] */
			if (Ksys3) { /* type 0 = uname (36-byte utsname), type 2 = ustat */
				uint32_t cb = sysarg(argbase, 0);
				int type = sysarg(argbase, 2);

				if (type == 0) {
					char u[36], hn[65];

					memset(u, 0, sizeof u);
					memcpy(u, "sys3", 4);

					if (gethostname(hn, sizeof hn) == 0) {
						hn[8] = 0;
						memcpy(u + 9, hn, strlen(hn));
					}
					else
						memcpy(u + 9, "apsim", 5);

					memcpy(u + 18, "3.0", 3);
					memcpy(u + 27, "1", 1);
					guest_write(cb, u, sizeof u);
					rv = 0;
				}
				else
					e = EINVAL;

				break;
			}

			if (symlink(gstr(sysarg(argbase, 0)), hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 58: { /* readlink(path, buf, bufsiz) -> byte count */
			char tmp[1024];
			uint32_t bs = sysarg(argbase, 2);
			int n = readlink(hostpath_nf(sysarg(argbase, 0)), tmp, sizeof tmp);

			if (n < 0) {
				e = errno;
				break;
			}

			if ((uint32_t)n > bs)
				n = bs;

			guest_write(sysarg(argbase, 1), tmp, n);
			rv = n;
			break;
		}

		/* 4.4 arrives here from 200/201 with a quad length: the low
		 * longword first, then the high one, little-endian like the
		 * machine.  Everything before it passed a single long.
		 */
		case 129: /* truncate(path, length) */
			if (truncate(hostpath(sysarg(argbase, 0)),
				     K44quad ? (off_t)((uint64_t)sysarg(argbase, 1)
						       | ((uint64_t)sysarg(argbase, 2) << 32))
					     : (off_t)(int32_t)sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 130: /* ftruncate(fd, length) */
			if (ftruncate(sysarg(argbase, 0),
				      K44quad ? (off_t)((uint64_t)sysarg(argbase, 1)
							| ((uint64_t)sysarg(argbase, 2) << 32))
					      : (off_t)(int32_t)sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 136: /* mkdir(path, mode) */
			if (mkdir(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 137: /* rmdir(path) */
			if (rmdir(hostpath(sysarg(argbase, 0))) < 0)
				e = errno;

			break;

		case 120: { /* readv(fd, iov, iovcnt) -- one host read, then scatter */
			uint32_t fd = sysarg(argbase, 0), iovp = sysarg(argbase, 1), n = sysarg(argbase, 2), i;
			size_t total = 0;
			char *buf;

			if (n > 1024)
				n = 1024;

			for (i = 0; i < n; i++) { /* GIOMAX-bounded total capacity */
				int32_t len = (int32_t)r32(iovp + i * 8 + 4);

				if (len <= 0)
					continue;

				if ((size_t)len > GIOMAX - total) {
					total = GIOMAX;
					break;
				}

				total += (size_t)len;
			}

			buf = malloc(total ? total : 1);

			if (!buf) {
				e = ENOMEM;
				break;
			}

			gil_block_enter(); /* one host read, GIL dropped once */
			rv = read((int)fd, buf, total);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0)
				iov_scatter(iovp, n, buf, rv);

			free(buf);
			break;
		}

		case 117: { /* getrusage(who, rusage) -- zero-filled 72-byte 4.2 struct */
			uint32_t rp = sysarg(argbase, 1);
			char z[72];

			memset(z, 0, sizeof z);

			if (rp)
				guest_write(rp, z, sizeof z);

			rv = 0;
			break;
		}

		case 83: { /* setitimer(which, newval, oldval) -- ITIMER_REAL via host */
			int which = sysarg(argbase, 0);
			uint32_t np = sysarg(argbase, 1), op = sysarg(argbase, 2);
			struct itimerval nv, ov;

			if (which != ITIMER_REAL) {
				rv = 0;
				break;
			} /* VIRTUAL/PROF: accept as no-op */

			memset(&nv, 0, sizeof nv);

			if (np) {
				nv.it_interval.tv_sec = (int32_t)r32(np + 0);
				nv.it_interval.tv_usec = (int32_t)r32(np + 4);
				nv.it_value.tv_sec = (int32_t)r32(np + 8);
				nv.it_value.tv_usec = (int32_t)r32(np + 12);
			}

			if (setitimer(ITIMER_REAL, &nv, &ov) < 0) {
				e = errno;
				break;
			}

			if (op) {
				w32(op + 0, ov.it_interval.tv_sec);
				w32(op + 4, ov.it_interval.tv_usec);
				w32(op + 8, ov.it_value.tv_sec);
				w32(op + 12, ov.it_value.tv_usec);
			}

			rv = 0;
			break;
		}

		case 86: { /* getitimer(which, val) */
			int which = sysarg(argbase, 0);
			uint32_t vp = sysarg(argbase, 1);
			struct itimerval ov;

			if (which != ITIMER_REAL) {
				if (vp) {
					int k;

					for (k = 0; k < 16; k += 4)
						w32(vp + k, 0);
				}

				rv = 0;
				break;
			}

			if (getitimer(ITIMER_REAL, &ov) < 0) {
				e = errno;
				break;
			}

			if (vp) {
				w32(vp + 0, ov.it_interval.tv_sec);
				w32(vp + 4, ov.it_interval.tv_usec);
				w32(vp + 8, ov.it_value.tv_sec);
				w32(vp + 12, ov.it_value.tv_usec);
			}

			rv = 0;
			break;
		}

		/* ---- more 4.2/4.3 user-mode syscalls ---- */

		case 95: /* fsync(fd) */
			gil_block_enter(); /* can block on disk/network fs */
			if (fsync((int)sysarg(argbase, 0)) < 0)
				e = errno;

			gil_block_leave();
			break;

		case 123: /* fchown(fd, uid, gid) */
			if (fchown(sysarg(argbase, 0), (uid_t)sysarg(argbase, 1), (gid_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 124: /* fchmod(fd, mode) */
			if (fchmod(sysarg(argbase, 0), sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 131: /* flock(fd, op) -- BSD LOCK_SH/EX/NB/UN match Linux */
			gil_block_enter();

			if (flock(sysarg(argbase, 0), sysarg(argbase, 1)) < 0)
				e = errno;

			gil_block_leave();
			break;

		case 138: { /* utimes(file, struct timeval[2]) -- microsecond file times */
			uint32_t tp = sysarg(argbase, 1);
			char *p = hostpath(sysarg(argbase, 0));

			if (tp) {
				struct timeval tv[2];

				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = (int32_t)r32(tp + 4);
				tv[1].tv_sec = (int32_t)r32(tp + 8);
				tv[1].tv_usec = (int32_t)r32(tp + 12);

				if (utimes(p, tv) < 0)
					e = errno;
			}
			else if (utimes(p, 0) < 0)
				e = errno;

			break;
		}

		case 146: { /* killpg(pgrp, sig) */
			int pg = (int)sysarg(argbase, 0), gsig = (int)sysarg(argbase, 1);
			int hs = (gsig >= 1 && gsig < 32) ? sig_g2h(gsig) : gsig;

			if (killpg(pg, hs ? hs : gsig) < 0)
				e = errno;

			break;
		}

		case 96: /* setpriority(which, who, prio) */
			if (setpriority(sysarg(argbase, 0), sysarg(argbase, 1), (int)(int32_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 100: /* getpriority(which, who) */
			errno = 0;
			rv = getpriority(sysarg(argbase, 0), sysarg(argbase, 1));

			if (rv == -1 && errno)
				e = errno;

			break;

		case 79: { /* getgroups(gidsetsize, gidset) -- one group (the guest gid) */
			uint32_t sz = sysarg(argbase, 0), gp = sysarg(argbase, 1);

			if (sz > 0 && gp)
				w32(gp, Ggid);

			rv = 1;
			break;
		}

		case 80: /* setgroups -- accepted (no-op in the sandbox) */
			rv = 0;
			break;

		case 144: { /* getrlimit(resource, rlp) -> unlimited */
			uint32_t rlp = sysarg(argbase, 1);

			if (rlp) {
				w32(rlp + 0, 0x7fffffff);
				w32(rlp + 4, 0x7fffffff);
			}

			rv = 0;
			break;
		}

		case 145: /* setrlimit -- accepted */
			rv = 0;
			break;

		case 87: { /* gethostname(name, namelen) */
			uint32_t np = sysarg(argbase, 0), nl = sysarg(argbase, 1);
			char h[256];
			uint32_t l;

			if (gethostname(h, sizeof h) < 0) {
				e = errno;
				break;
			}

			h[sizeof h - 1] = 0;
			l = strlen(h) + 1;

			if (l > nl)
				l = nl;

			if (np)
				guest_write(np, h, l);

			rv = 0;
			break;
		}

		case 88: /* sethostname -- accepted (no-op) */
			rv = 0;
			break;

		case 142: /* gethostid -> 0 */
			rv = 0;
			break;

		case 143: /* sethostid -- accepted */
			rv = 0;
			break;

		/* ---- NetBSD/vax (ELF) personality: numbers that diverge from BSD ---- */

