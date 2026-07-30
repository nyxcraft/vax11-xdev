/*
 * apsim_sys_openbsd.inc -- OpenBSD-specific calls (OBSD-tagged, shaped by Kopenbsd/Kobsd64):
 * getentropy, __tfork, getdtablecount, pipe, stat/lstat/fstat,
 * gettimeofday, __set_tcb/__get_tcb, and issetugid
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case OBSD(7): { /* OpenBSD getentropy(void *buf, size_t nbyte) -> 0.
				 * libc calls this at startup for the malloc/stack-guard
				 * canaries; any bytes satisfy it.  OpenBSD caps nbyte at
				 * 256 and returns -1/EIO above that. */
			uint32_t buf = sysarg(argbase, 0);
			uint32_t n = sysarg(argbase, 1);
			unsigned char rb[256];
			uint32_t i;

			if (n > sizeof rb) {
				e = EIO;
				break;
			}
			/* a small LCG seeded from the call count: deterministic under
			 * APSIM_DET, non-zero, good enough for canaries (not crypto). */
			for (i = 0; i < n; i++) {
				static uint32_t s = 0x9e3779b9u;
				s = s * 1103515245u + 12345u;
				rb[i] = (unsigned char)(s >> 16);
			}
			guest_write(buf, rb, n);
			rv = 0;
			break;
		}

		case OBSD(8): /* __tfork -- real threads; apsim is single-LWP for
			       * OpenBSD, so refuse cleanly (pthread'd programs only) */
			e = ENOSYS;
			break;

		case OBSD(18): { /* getdtablecount -> number of open fds.  Cheap honest
				  * count via fcntl(F_GETFD) up to the soft table size. */
			int fd, cnt = 0, max = (int)sysconf(_SC_OPEN_MAX);

			if (max <= 0 || max > 4096)
				max = 256;
			for (fd = 0; fd < max; fd++)
				if (fcntl(fd, F_GETFD) != -1)
					cnt++;
			rv = cnt;
			break;
		}

		case OBSD(263): { /* OpenBSD pipe(int fdp[2]) -- fds written to *fdp,
				   * returns 0 (unlike the 4.x pipe that returns them in
				   * r0/r1). */
			uint32_t fdp = sysarg(argbase, 0);
			int fds[2];

			if (pipe(fds) < 0) {
				e = errno;
				break;
			}
			w32(fdp + 0, (uint32_t)fds[0]);
			w32(fdp + 4, (uint32_t)fds[1]);
			rv = 0;
			break;
		}

		case OBSD(38): { /* stat(path, buf) -- shaped: put_guest_stat_obsd picks
				  * the 96-byte (2.7-5.4) or 128-byte (5.5+) layout */
			struct stat st;
			char *p = hostpath(sysarg(argbase, 0));

			if (stat(p, &st) < 0)
				e = errno;
			else
				put_guest_stat_obsd(sysarg(argbase, 1), &st);
			break;
		}

		case OBSD(40): { /* lstat(path, buf) */
			struct stat st;
			char *p = hostpath_nf(sysarg(argbase, 0));

			if (lstat(p, &st) < 0)
				e = errno;
			else
				put_guest_stat_obsd(sysarg(argbase, 1), &st);
			break;
		}

		case OBSD(53): { /* fstat(fd, buf) */
			struct stat st;

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat_obsd(sysarg(argbase, 1), &st);
			break;
		}

		case OBSD(62): { /* getfsstat(buf, bufsize, flags) -> mount count.
				* OpenBSD moved the statfs family onto 62/63/64 (apsim's
				* canonical fstat/ulimit/getpagesize), so they route here
				* and write the shaped 562-byte OpenBSD struct statfs.
				* apsim presents one filesystem: the guest root. */
			uint32_t bp = sysarg(argbase, 0), bs = sysarg(argbase, 1);
			struct statvfs sv;

			if (!bp) { /* NULL buf: getfsstat is just asking the count */
				rv = 1;
				break;
			}

			if (bs < OBSD_STATFS_SIZE) { /* no room for even one entry */
				rv = 0;
				break;
			}

			if (statvfs(Root ? Root : "/", &sv)) {
				e = errno;
				break;
			}

			put_guest_statfs_obsd(bp, &sv, "/");
			rv = 1;
			break;
		}

		case OBSD(63):	 /* statfs(path, buf)  */
		case OBSD(64): { /* fstatfs(fd, buf)   */
			struct statvfs sv;
			int ok;

			if (code == OBSD(63))
				ok = statvfs(hostpath(sysarg(argbase, 0)), &sv) == 0;
			else
				ok = fstatvfs((int)sysarg(argbase, 0), &sv) == 0;

			if (!ok) {
				e = errno;
				break;
			}

			put_guest_statfs_obsd(sysarg(argbase, 1), &sv, "/");
			rv = 0;
			break;
		}

		case 193: /* OpenBSD swapctl(cmd, arg, misc) -- apsim has no swap.
			   * SWAP_NSWAP(3)/SWAP_STATS(4) honestly report zero devices
			   * (swapctl -l then prints an empty list); the configuring
			   * cmds are refused.  Gated to Kopenbsd: NetBSD's 193 is a
			   * different call (getsockopt2), left to its own ENOSYS. */
			if (!Kopenbsd) {
				e = ENOSYS;
				break;
			}

			switch ((int)sysarg(argbase, 0)) {
			case 3: /* SWAP_NSWAP -> device count */
			case 4: /* SWAP_STATS -> entries filled */
				rv = 0;
				break;

			default: /* SWAP_ON/OFF/CTL/DUMPDEV: nothing to configure */
				e = EPERM;
				break;
			}

			break;

		case OBSD(67): { /* gettimeofday(tvp, tzp) -- shaped: OpenBSD's timeval is
				  * {long sec; long usec} at 2.7-5.4, {int64 sec; long usec}
				  * at 5.5+.  Pick the layout, don't remap to a 32-bit-only id. */
			uint32_t tvp = sysarg(argbase, 0);
			struct timeval tv;

			if (tvp) {
				gettimeofday(&tv, 0);
				if (Kobsd64) {
					w32(tvp + 0, (uint32_t)tv.tv_sec); /* tv_sec, quad */
					w32(tvp + 4, 0);
					w32(tvp + 8, (uint32_t)tv.tv_usec);
				} else {
					w32(tvp + 0, (uint32_t)tv.tv_sec); /* tv_sec, long */
					w32(tvp + 4, (uint32_t)tv.tv_usec);
				}
			}
			rv = 0;
			break;
		}

		case OBSD(329): /* __set_tcb(void *tcb) -- stash the thread-control-block
				 * pointer libc installs at startup */
			OpenbsdTcb = sysarg(argbase, 0);
			rv = 0;
			break;

		case OBSD(330): /* __get_tcb(void) -> the stashed TCB pointer */
			rv = OpenbsdTcb;
			break;

		case 305: /* issetugid -> 0 (not set-id) */
			if (!Knetbsd && !Kopenbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

