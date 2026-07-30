/*
 * apsim_sys_compat.inc -- The 4.4/Net2 compat cluster (NBSYS_COMPAT + the B44-tagged
 * sig/fs/nfs handlers) and the NetBSD syscall tail: __getlogin/__setlogin,
 * getrandom, 64-bit truncate/ftruncate/lseek, lchmod/lchown, __*utimes50,
 * pread/pwrite, {f,l}pathconf, __getrusage50, __sigaltstack14, rasctl,
 * __socket30, __getcwd
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case NBSYS_COMPAT:
			/* A NetBSD compat_* stub whose number the BSD/SysV switch uses for
			 * something unrelated (see the Knetbsd remap above).  ENOSYS is the
			 * honest answer and keeps the wrong handler from running. */
			fprintf(stderr, "apsim: NetBSD compat syscall %u unimplemented -> ENOSYS (pc=0x%08x)\n",
				ocode, R[PC]);
			e = ENOSYS;
			break;

		/* ---- 4.4BSD calls whose numbers the earlier lineage reuses ---- *
		 * Reached only through the K44 remap above, so nothing here can be
		 * hit by a 4.3 or SysV binary that happens to call the same number.
		 * Argument counts are syscalls.master's.
		 */

		case B44(46): { /* sigaction(sig, act, oact) -- 3 args.
				 * struct sigaction is {handler, sigset_t mask, int
				 * flags}: the same three words in the same order as
				 * 4.3's struct sigvec, and SA_ONSTACK/SA_RESTART are
				 * bit 0 and bit 1 exactly as SV_ONSTACK/SV_INTERRUPT
				 * were.  So this is 108's body, and a signal
				 * installed through it is reliable -- which is the
				 * whole point of sigaction over signal(3).
				 */
			int sig = sysarg(argbase, 0);
			uint32_t act = sysarg(argbase, 1), oact = sysarg(argbase, 2);

			if (sig < 1 || sig >= 32) {
				e = EINVAL;
				break;
			}

			if (oact) {
				w32(oact + 0, Gsig[sig]);
				w32(oact + 4, Gsig_mask[sig]);
				w32(oact + 8, (Gsig_onstack[sig] ? 0x0001 : 0)
						      | (Gsig_flags[sig] == 2 ? 0x0002 : 0));
			}

			if (act) {
				uint32_t fl = r32(act + 8);

				Gsig[sig] = r32(act + 0);
				Gsig_mask[sig] = r32(act + 4);
				Gsig_reliable[sig] = 1;
				Gsig_onstack[sig] = (fl & 0x0001); /* SA_ONSTACK */
				Gsig_flags[sig] = (fl & 0x0002) ? 2 : 0; /* SA_RESTART --
									  * note the sense
									  * is inverted from
									  * sigvec's
									  * SV_INTERRUPT */
				sync_sigign(sig);
			}

			rv = 0;
			break;
		}

		case B44(48): { /* sigprocmask(how, mask) -> old mask.  Both arguments
				 * are by value; libc does the pointer work.
				 */
			uint32_t old = Gsigmask, m = sysarg(argbase, 1);

			switch ((int)sysarg(argbase, 0)) {
				case 1: Gsigmask |= m; break;  /* SIG_BLOCK   */
				case 2: Gsigmask &= ~m; break; /* SIG_UNBLOCK */
				case 3: Gsigmask = m; break;   /* SIG_SETMASK */
				default: e = EINVAL; break;
			}

			if (!e) {
				rv = old;
				SigRaised = 1; /* unblocking may make one deliverable */
				sync_tty_sigs();
			}

			break;
		}

		case B44(52): { /* sigpending() -> mask, no arguments */
			uint32_t m = 0;
			int i;

			for (i = 1; i < 32; i++) {
				if (Pending[i])
					m |= sigbit(i);
			}

			rv = m & Gsigmask; /* "pending" means raised AND blocked */
			break;
		}

		case B44(111): /* sigsuspend(mask) -- by value; always returns EINTR */
			sig_suspend(sysarg(argbase, 0));
			e = EINTR;
			break;

		case B44(53): { /* sigaltstack(nss, oss): struct sigaltstack is
				 * {ss_sp, ss_size, ss_flags} where 4.3's sigstack
				 * was {ss_sp, ss_onstack}.  apsim tracks only
				 * whether a handler runs on the alternate stack,
				 * per signal, so the stack itself is accepted and
				 * remembered but never switched to -- the same
				 * treatment case 112 gives sigstack.
				 */
			uint32_t nss = sysarg(argbase, 0), oss = sysarg(argbase, 1);

			if (oss) {
				w32(oss + 0, AltSp);
				w32(oss + 4, AltSize);
				w32(oss + 8, Gonstack ? 0x0001 : 0); /* SS_ONSTACK */
			}

			if (nss) {
				AltBase = r32(nss + 0);
				AltSize = r32(nss + 4);
				AltSp = AltBase + AltSize; /* 4.4 names the base and a
							    * size where sigstack named
							    * the pointer */
			}

			rv = 0;
			break;
		}

		case B44(13): /* fchdir(fd) */
			if (fchdir((int)sysarg(argbase, 0)) < 0)
				e = errno;

			break;

		case B44(34): /* chflags(path, flags) */
		case B44(35): /* fchflags(fd, flags) -- no host equivalent worth
			       * forwarding; the guest's flags are accepted and
			       * dropped, and stat reports st_flags == 0, which is
			       * self-consistent.  Failing instead would stop
			       * install(1) and mtree(8) dead on a normal file.
			       */
			rv = 0;
			break;

		case B44(7): { /* wait4(pid, status, options, rusage) -- 4.4 gave
				* wait4 a number of its own, where 4.1's 7 was
				* wait() and told wait3 apart by condition codes.
				*/
			int st = 0;
			pid_t wp = (pid_t)(int32_t)sysarg(argbase, 0);
			uint32_t sp = sysarg(argbase, 1), ru = sysarg(argbase, 3);
			pid_t got = blk_waitpid(wp, &st, (int)sysarg(argbase, 2)
							 & (WNOHANG | WUNTRACED));

			if (got < 0) {
				e = errno;
				break;
			}

			if (sp && got)
				w32(sp, (uint32_t)wait_status_42(st));

			if (ru) {
				char z[72];

				memset(z, 0, sizeof z);
				guest_write(ru, z, sizeof z);
			} /* rusage: zeroed, as case 84 does */

			rv = got;
			break;
		}

		case B44(157):	/* statfs(path, buf)  */
		case B44(158): { /* fstatfs(fd, buf)   */
			struct statvfs sv;
			int ok;

			if (code == B44(157))
				ok = statvfs(hostpath(sysarg(argbase, 0)), &sv) == 0;
			else
				ok = fstatvfs((int)sysarg(argbase, 0), &sv) == 0;

			if (!ok) {
				e = errno;
				break;
			}

			put_guest_statfs44(sysarg(argbase, 1), &sv);
			break;
		}

		case B44(56): /* revoke(path) -- force all opens of a terminal shut.
			       * apsim has no shared terminal state to revoke, so
			       * there is nothing to do and nothing to report; the
			       * caller (login, init) proceeds correctly on 0.
			       */
			rv = 0;
			break;

		case B44(65): /* msync(addr, len) -- apsim's mmap serves private
			       * pages that were never file-backed, so they are
			       * already coherent with everything that can observe
			       * them.
			       */
			rv = 0;
			break;

		case B44(63):  /* getkerninfo -- 4.3-Reno's sysctl precursor  */
		case B44(160): /* async_daemon -- the NFS block-I/O daemon    */
		case B44(45):  /* ktrace   -- kernel trace facility */
		case B44(148): /* quotactl -- disk quotas          */
		case B44(155): /* nfssvc   -- NFS server           */
		case B44(161): /* getfh    -- NFS file handle      */
		case B44(171): /* shmsys under Lite2, which does not define it */
			e = ENOSYS;
			break;

		case NBSYS(49): { /* __getlogin(namebuf, namelen) -- NetBSD 49 */
			uint32_t lbuf = sysarg(argbase, 0), llen = sysarg(argbase, 1);
			const char *ln = guest_login();
			char login[GLOGIN_MAX];
			size_t k = strlen(ln);

			if (k > sizeof login - 1)
				k = sizeof login - 1;

			memset(login, 0, sizeof login);
			memcpy(login, ln, k);

			if (llen > sizeof login)
				llen = sizeof login; /* the kernel clamps to s_login's size */

			if (lbuf && llen)
				guest_write(lbuf, login, llen); /* NUL-padded, as copyout of s_login */

			rv = 0;
			break;
		}

		case 50: { /* __setlogin(namebuf) -- NetBSD 50 (unused by the a.out lineage) */
			const char *s;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			s = gstr(sysarg(argbase, 0));

			if (strlen(s) >= GLOGIN_MAX) { /* NetBSD maps ENAMETOOLONG to EINVAL */
				e = EINVAL;
				break;
			}

			memset(Glogin, 0, sizeof Glogin);
			memcpy(Glogin, s, strlen(s));
			Glogin_set = 1;
			rv = 0;
			break;
		}

		case 91: { /* getrandom(buf, buflen, flags) -- NetBSD 91.  The GRND_* bits
			    * (NONBLOCK 1, RANDOM 2, INSECURE 4) match the host's, so the
			    * flag word passes through unchanged. */
			uint32_t gb = sysarg(argbase, 0), n = sysarg(argbase, 1), fl = sysarg(argbase, 2);
			unsigned char *t;
			ssize_t got;

			if (!Knetbsd) {
				/* 91 is getdopt everywhere else -- a descriptor-
				 * options interface 4.3 reserved and never wrote.
				 * Its kernel function is an empty body, so the
				 * real system returns success and changes nothing.
				 */
				rv = 0;
				break;
			}

			if (!n) {
				rv = 0;
				break;
			}

			t = gbuf_n(n, 1); /* bounded: the length is guest-controlled */

			if (!t) {
				e = EINVAL;
				break;
			}

			got = getrandom(t, n, fl);

			if (got < 0)
				e = errno;
			else {
				if (got > 0)
					guest_write(gb, t, (size_t)got);

				rv = got;
			}

			free(t);
			break;
		}

		case 200: { /* truncate(path, PAD, off_t length) -- NetBSD 64-bit length */
			int64_t len;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			len = sq64_arg(argbase, 2);

			if (truncate(hostpath(sysarg(argbase, 0)), (off_t)len) < 0)
				e = errno;

			break;
		}

		case 201: { /* ftruncate(fd, PAD, off_t length) -- NetBSD 64-bit length */
			int64_t len;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			len = sq64_arg(argbase, 2);

			if (ftruncate((int)sysarg(argbase, 0), (off_t)len) < 0)
				e = errno;

			break;
		}

		case 199: { /* lseek(fd, pad, off_t offset, whence) -- 64-bit off_t;
				* returns the new offset in r0(lo)/r1(hi).  4.4 is
				* where this shape and this number began; NetBSD
				* inherited both.
				*/
			int fd, wh;
			int64_t off;
			off_t r;

			if (!Kvm) {
				e = EINVAL;
				break;
			}

			fd = (int)sysarg(argbase, 0);
			off = (int64_t)(((uint64_t)sysarg(argbase, 3) << 32) | sysarg(argbase, 2));
			wh = (int)sysarg(argbase, 4);
			r = lseek(fd, (off_t)off, wh);

			if (r < 0) {
				e = errno;
				break;
			}

			rv = (uint32_t)r;
			rv2 = (uint32_t)((uint64_t)r >> 32);
			break;
		}

		case 274: /* lchmod(path, mode) -- Linux has no lchmod; chmod unless symlink */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			struct stat lst;
			char *p = hostpath_nf(sysarg(argbase, 0));

			if (lstat(p, &lst) == 0 && S_ISLNK(lst.st_mode)) {
				rv = 0;
				break;
			} /* modes on symlinks: no-op */

			if (chmod(p, sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 275: /* lchown(path, uid, gid) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (lchown(hostpath_nf(sysarg(argbase, 0)), (uid_t)sysarg(argbase, 1), (gid_t)sysarg(argbase, 2)) < 0)
				e = errno;

			break;

		case 423:   /* __futimes50(fd, tv[2]) -- timeval50 {time_t64, usec32} = 12 bytes */
		case 424: { /* __lutimes50(path, tv[2]) */
			uint32_t tp = sysarg(argbase, 1);
			struct timeval tv[2], *tvp = 0;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = (int32_t)r32(tp + 8);
				tv[1].tv_sec = (int32_t)r32(tp + 12);
				tv[1].tv_usec = (int32_t)r32(tp + 20);
				tvp = tv;
			}

			if (code == 423) {
				if (futimes((int)sysarg(argbase, 0), tvp) < 0)
					e = errno;
			}
			else {
				if (lutimes(hostpath_nf(sysarg(argbase, 0)), tvp) < 0)
					e = errno;
			}

			break;
		}

		case 420: { /* __utimes50(path, tv[2]) */
			uint32_t tp = sysarg(argbase, 1);
			struct timeval tv[2], *tvp = 0;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				tv[0].tv_sec = (int32_t)r32(tp + 0);
				tv[0].tv_usec = (int32_t)r32(tp + 8);
				tv[1].tv_sec = (int32_t)r32(tp + 12);
				tv[1].tv_usec = (int32_t)r32(tp + 20);
				tvp = tv;
			}

			if (utimes(hostpath(sysarg(argbase, 0)), tvp) < 0)
				e = errno;

			break;
		}

		case 173: { /* pread(fd, buf, nbyte, pad, off_t off) -- db(3) reads pwd.db this way */
			uint32_t gb = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *t;
			long got;
			off_t off;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			off = (off_t)(((uint64_t)sysarg(argbase, 5) << 32) | sysarg(argbase, 4));

			if (n > 0x100000) {
				e = EINVAL;
				break;
			}

			t = gbuf(n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			gil_block_enter(); /* pread can block */
			got = pread((int)sysarg(argbase, 0), t, n, off);

			if (got < 0)
				e = errno;

			gil_block_leave();

			if (got >= 0) {
				guest_write(gb, t, got);
				rv = got;
			}

			free(t);
			break;
		}

		case 174: { /* pwrite(fd, buf, nbyte, pad, off_t off) */
			uint32_t gb = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *t;
			long got;
			off_t off;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			off = (off_t)(((uint64_t)sysarg(argbase, 5) << 32) | sysarg(argbase, 4));

			if (n > 0x100000) {
				e = EINVAL;
				break;
			}

			t = gbuf(n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			guest_read(gb, t, n);
			gil_block_enter(); /* pwrite can block */
			got = pwrite((int)sysarg(argbase, 0), t, n, off);

			if (got < 0)
				e = errno;

			gil_block_leave();

			if (got >= 0)
				rv = got;

			free(t);
			break;
		}

		case 191:   /* pathconf(path, name) */
		case 192:   /* fpathconf(fd, name) */
		case 499: { /* lpathconf(path, name) -- ls -l probes _PC_ACL_EXTENDED */
			int name = (int)sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			switch (name) {
				case 1:
					rv = 32767;
					break; /* _PC_LINK_MAX */
				case 2:
					rv = 255;
					break; /* _PC_MAX_CANON */
				case 3:
					rv = 255;
					break; /* _PC_MAX_INPUT */
				case 4:
					rv = 255;
					break; /* _PC_NAME_MAX */
				case 5:
					rv = 1024;
					break; /* _PC_PATH_MAX */
				case 6:
					rv = 512;
					break; /* _PC_PIPE_BUF */
				case 7:
					rv = 1;
					break; /* _PC_CHOWN_RESTRICTED */
				case 8:
					rv = 1;
					break; /* _PC_NO_TRUNC */
				case 9:
					rv = 0xff;
					break; /* _PC_VDISABLE */
				case 11:
					rv = 32;
					break; /* _PC_FILESIZEBITS */
				case 12:
					rv = 1024;
					break; /* _PC_SYMLINK_MAX */
				default:
					rv = 0;
					break; /* ACL_EXTENDED etc: no */
			}

			break;
		}

		case 445: { /* __getrusage50(who, rusage) -- zero-filled: 2 x timeval50
				* {time_t64, suseconds32} + 14 longs = 80 bytes
				*/
			uint32_t rp = sysarg(argbase, 1);
			char z[80];

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			memset(z, 0, sizeof z);

			if (rp)
				guest_write(rp, z, sizeof z);

			rv = 0;
			break;
		}

		case 281: { /* __sigaltstack14(ss, oss) -- stack_t {ss_sp, ss_size,
				* ss_flags} at +0/+4/+8 (sys/sigtypes.h).
				*
				* The query half used to report the DERIVED top as
				* ss_sp and a fabricated 0x4000 as ss_size, so the
				* ordinary save-and-restore idiom
				*	sigaltstack(&new, &old); ...; sigaltstack(&old, 0);
				* did not restore anything -- it set the stack to
				* (base+size)+0x4000, drifting further every round.
				* And ss_flags never reported SS_ONSTACK, so a
				* handler could not find out it was running on the
				* alternate stack, which is the one question the
				* query form exists to answer.
				*/
			uint32_t ss = sysarg(argbase, 0), oss = sysarg(argbase, 1);
			uint32_t obase = AltBase, osize = AltSize;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (ss) {
				uint32_t sp = r32(ss + 0), sz = r32(ss + 4), fl = r32(ss + 8);

				/* Changing the stack out from under a handler that
				 * is standing on it would pull the rug out; the
				 * architecture of the call is to refuse. */
				if (Gonstack) {
					e = EPERM;
					break;
				}

				if (fl & ~4u) { /* only SS_DISABLE may be set */
					e = EINVAL;
					break;
				}

				if (fl & 4) { /* SS_DISABLE */
					AltSp = AltBase = AltSize = 0;
				}
				else {
					if (sz < 8192) { /* MINSIGSTKSZ */
						e = ENOMEM;
						break;
					}

					AltBase = sp;
					AltSize = sz;
					AltSp = sp + sz; /* the stack grows down */
				}
			}

			/* oss is filled from the state as it was BEFORE this call,
			 * so a single call that both sets and queries reports the
			 * stack being replaced rather than the replacement. */
			if (oss) {
				w32(oss + 0, obase);
				w32(oss + 4, osize);
				w32(oss + 8, (obase ? 0 : 4) | (Gonstack ? 1 : 0));
			} /* SS_DISABLE 4, SS_ONSTACK 1 */

			rv = 0;
			break;
		}

		case 343: /* rasctl(addr, len, op) -- restartable atomic sequences.
			* libc registers RAS windows to build atomic ops on CPUs
			* without them; with one LWP per guest process, registration
			* as a no-op preserves the semantics.
			*/

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 394: { /* __socket30(domain, type, protocol) */
			int hdom, htype;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!Gnet) {
				e = EAFNOSUPPORT;
				break;
			}

			if (sock_g2h(sysarg(argbase, 0), sysarg(argbase, 1), &hdom, &htype, &e) < 0)
				break;

			rv = socket(hdom, htype, sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;
		}

		case 296: { /* __getcwd(buf, len) -- NetBSD 296, OpenBSD 304 (same shape) */
			char hc[1024];
			uint32_t gb, gl, l;

			if (!Knetbsd && !Kopenbsd) {
				e = EINVAL;
				break;
			}

			gb = sysarg(argbase, 0);
			gl = sysarg(argbase, 1);

			if (!getcwd(hc, sizeof hc)) {
				e = errno;
				break;
			}

			if (Root && strncmp(hc, Root, strlen(Root)) == 0) { /* present the guest view */
				char *rp = hc + strlen(Root);

				memmove(hc, *rp ? rp : "/", strlen(*rp ? rp : "/") + 1);
			}

			l = strlen(hc) + 1;

			if (l > gl) {
				e = ERANGE;
				break;
			}

			guest_write(gb, hc, l);
			rv = 0;
			break;
		}
		
