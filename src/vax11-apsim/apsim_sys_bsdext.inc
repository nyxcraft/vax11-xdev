/*
 * apsim_sys_bsdext.inc -- Later BSD/NetBSD leaf calls: sbrk(69)/vhangup/mincore, mkfifo,
 * fdatasync, __posix_{rename,chown,lchown,fchown}, preadv/pwritev,
 * __sigpending14, sched_yield, fsync_range, dup3, mkfifoat, futimens,
 * posix_fallocate, uuidgen, mknodat
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 69: { /* sbrk(incr) -- 4.2BSD gives this its own number beside
			    * break(17).  Returns the OLD break, which is what makes it
			    * usable as an allocator: the caller gets the base of the
			    * region it just asked for.
			    */
			int32_t incr = (int32_t)sysarg(argbase, 0);
			uint32_t old = Brk;

			if (incr < 0 && (uint32_t)(-incr) > Brk) {
				e = EINVAL;
				break;
			}

			Brk = (uint32_t)((int64_t)Brk + incr);
			rv = (long)old;
			break;
		}

		case 76: /* vhangup() -- revoke every other reference to this LWP's
			  * controlling terminal.  apsim gives the guest the host's tty
			  * directly and keeps no table of its own references to revoke,
			  * so there is nothing to do and nothing to report: login(1)
			  * calls this for hygiene and carries on either way.
			  */
			rv = 0;
			break;

		case 78: { /* mincore(addr, len, vec) -- one byte per page, low bit set
			    * if the page is resident.  apsim never pages anything out,
			    * so every page that is mapped is resident and the answer is
			    * all-ones; the useful half of the call is the ENOMEM, which
			    * is how a caller learns the range is not mapped at all.
			    */
			uint32_t a = sysarg(argbase, 0), len = sysarg(argbase, 1);
			uint32_t vec = sysarg(argbase, 2), off;

			for (off = 0; off < len; off += 512)
				if (!va_valid(a + off)) {
					e = ENOMEM;
					break;
				}

			if (e)
				break;

			for (off = 0; off < len; off += 512)
				wb(vec + off / 512, 1);

			rv = 0;
			break;
		}

		case 132: /* mkfifo(path, mode) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (mkfifo(hostpath_nf(sysarg(argbase, 0)),
					sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 240: { /* nanosleep(rqtp, rmtp) -- 32-bit timespec {time_t32 sec@0,
				* long nsec@4}.  One number, one shape across universes:
				* OpenBSD 2.7-5.8, NetBSD 1.2-5.x native, and NetBSD 6-10
				* as compat_50_nanosleep (the pre-time64 path); modern
				* NetBSD's 64-bit __nanosleep50 is the separate 430. */
			uint32_t rq = sysarg(argbase, 0), rm = sysarg(argbase, 1);
			struct timespec req, rem;
			int rc;

			if (!Knetbsd && !Kopenbsd) {
				e = ENOSYS;
				break;
			}

			req.tv_sec = (int32_t)r32(rq + 0);
			req.tv_nsec = (int32_t)r32(rq + 4);

			gil_block_enter();
			rc = nanosleep(&req, &rem);
			e = rc < 0 ? errno : 0;
			gil_block_leave();

			if (e && rm) { /* EINTR: report the remaining time */
				w32(rm + 0, (uint32_t)rem.tv_sec);
				w32(rm + 4, rem.tv_nsec);
			}

			break;
		}

		case 241: /* fdatasync(fd) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_enter(); /* a flush to a real disk blocks */
			rv = fdatasync((int)sysarg(argbase, 0));
			gil_block_leave();

			if (rv < 0)
				e = errno;

			break;

		case 270: /* __posix_rename(from, to) [NetBSD] -- rename(2) with the
			   * POSIX semantics NetBSD's own 128 predates.  The host has
			   * only the POSIX one, so both numbers land on it.
			   */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (rename(hostpath_nf(sysarg(argbase, 0)),
					hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 283: /* __posix_chown(path, uid, gid) [NetBSD] */
		case 285: /* __posix_lchown(path, uid, gid) -- does not follow links */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = (code == 283 ? chown : lchown)(hostpath_nf(sysarg(argbase, 0)),
							(uid_t)sysarg(argbase, 1),
							(gid_t)sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;

		case 284: /* __posix_fchown(fd, uid, gid) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = fchown((int)sysarg(argbase, 0), (uid_t)sysarg(argbase, 1),
					(gid_t)sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;

		case 289:      /* preadv(fd, iov, iovcnt, PAD, off_t off) [NetBSD] */
		case 290: {    /* pwritev(fd, iov, iovcnt, PAD, off_t off)
				* The PAD is real: off_t is a quadword and the ABI aligns
				* it, so the offset starts at argument 4, not 3.  Gathered
				* into one buffer the way writev(121) does rather than
				* looping per iovec, so the host sees one call.
				*/
			uint32_t fd = sysarg(argbase, 0), iovp = sysarg(argbase, 1);
			uint32_t n = sysarg(argbase, 2);
			off_t off = (off_t)sq64_arg(argbase, 4);
			long total = 0;
			char *buf;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (code == 290) {
				buf = iov_gather(iovp, n, &total);

				if (!buf) {
					e = ENOMEM;
					break;
				}

				gil_block_enter();
				rv = pwrite((int)fd, buf, (size_t)total, off);
				gil_block_leave();

				if (rv < 0)
					e = errno;

				free(buf);
				break;
			}

			/* preadv: iov_gather both sizes AND allocates the buffer, so
			 * read straight into it and scatter back.  It also copies the
			 * current iovec bytes, which pread overwrites -- harmless, and
			 * it avoids the second malloc (and the leak) of gathering only
			 * to size and then allocating again. */
			buf = iov_gather(iovp, n, &total);

			if (!buf) {
				e = ENOMEM;
				break;
			}

			gil_block_enter();
			rv = pread((int)fd, buf, (size_t)total, off);
			gil_block_leave();

			if (rv < 0)
				e = errno;
			else
				iov_scatter(iovp, n, buf, rv);

			free(buf);
			break;
		}

		case 292: { /* __sigpending14(set) [NetBSD] -- blocked and pending, the
			     * same answer Ultrix's 171 gives, into NetBSD's four-word
			     * sigset_t of which apsim uses word 0.
			     */
			uint32_t sp = sysarg(argbase, 0), m = 0;
			int i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			for (i = 1; i < 32; i++)
				if (Pending[i])
					m |= 1u << (i - 1);

			w32(sp, m & Gsigmask);
			w32(sp + 4, 0);
			w32(sp + 8, 0);
			w32(sp + 12, 0);
			rv = 0;
			break;
		}

		case 350: /* sched_yield() [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_leave(); /* yielding while holding the GIL yields nothing */
			sched_yield();
			gil_block_enter();
			rv = 0;
			break;

		case 354: /* fsync_range(fd, flags, off_t start, off_t length) [NetBSD]
			   * Flushed whole rather than by range: the host offers no
			   * portable partial-flush with these semantics, and syncing
			   * MORE than asked is safe where syncing less would not be.
			   */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_enter();
			rv = fsync((int)sysarg(argbase, 0));
			gil_block_leave();

			if (rv < 0)
				e = errno;

			break;

		case 454: /* dup3(from, to, flags) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = dup3((int)sysarg(argbase, 0), (int)sysarg(argbase, 1),
					(sysarg(argbase, 2) & 0x00400000) ? O_CLOEXEC : 0);

			if (rv < 0)
				e = errno;
			else
				dir_close(rv); /* `to' may have held a stale dir snapshot */

			break;

		case 459: /* mkfifoat(fd, path, mode) [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			/* -100 is NetBSD's AT_FDCWD; the *at family below defines
			 * ATFD for the same test, but its macro is scoped there. */
			rv = mkfifoat((int32_t)sysarg(argbase, 0) == -100
					? AT_FDCWD : (int)sysarg(argbase, 0),
					hostpath_nf(sysarg(argbase, 1)),
					sysarg(argbase, 2) & 07777);

			if (rv < 0)
				e = errno;

			break;

		case 472: { /* futimens(fd, const struct timespec times[2]) [NetBSD]
			     * timespec is {time_t64, long nsec}, so 12 bytes each and
			     * the second starts at +12.  A null pointer means "now".
			     */
			uint32_t tp = sysarg(argbase, 1);
			struct timespec ts[2];

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (tp) {
				ts[0].tv_sec = (time_t)(((uint64_t)r32(tp + 4) << 32) | r32(tp));
				ts[0].tv_nsec = (long)r32(tp + 8);
				ts[1].tv_sec = (time_t)(((uint64_t)r32(tp + 16) << 32) | r32(tp + 12));
				ts[1].tv_nsec = (long)r32(tp + 20);
			}

			rv = futimens((int)sysarg(argbase, 0), tp ? ts : NULL);

			if (rv < 0)
				e = errno;

			break;
		}

		case 479: { /* posix_fallocate(fd, off_t pos, off_t len) [NetBSD] --
			     * returns the error directly rather than through errno,
			     * which is why this one does not set `e'.
			     */
			int r;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gil_block_enter();
			r = posix_fallocate((int)sysarg(argbase, 0),
					(off_t)sq64_arg(argbase, 2),
					(off_t)sq64_arg(argbase, 4));
			gil_block_leave();
			rv = r;
			break;
		}

		case 355: { /* uuidgen(struct uuid *store, int count) [NetBSD]
			     * Version-4 (random) UUIDs, 16 bytes each, laid out
			     * time_low(4) time_mid(2) time_hi_and_version(2)
			     * clock_seq_hi_and_reserved(1) clock_seq_low(1) node(6).
			     * The two variant fields are not free bits: version 4 goes
			     * in the top nibble of time_hi_and_version and the RFC 4122
			     * variant in the top two bits of clock_seq_hi, or what
			     * comes back is random bytes rather than a UUID.
			     */
			uint32_t st = sysarg(argbase, 0);
			int n = (int)sysarg(argbase, 1), i;
			unsigned char u[16];
			FILE *rf;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (n < 0) {
				e = EINVAL;
				break;
			}

			rf = fopen("/dev/urandom", "rb");

			if (!rf) {
				e = EIO;
				break;
			}

			for (i = 0; i < n; i++) {
				if (fread(u, 1, sizeof u, rf) != sizeof u) {
					e = EIO;
					break;
				}

				u[6] = (unsigned char)((u[6] & 0x0f) | 0x40); /* version 4 */
				u[8] = (unsigned char)((u[8] & 0x3f) | 0x80); /* RFC 4122   */
				guest_write(st + (uint32_t)i * 16, (char *)u, sizeof u);
			}

			fclose(rf);

			if (!e)
				rv = 0;

			break;
		}

		case 460: /* mknodat(fd, path, mode, dev) [NetBSD] -- the host decides
			   * whether it is allowed.  A FIFO or a plain file goes through
			   * unprivileged; a device node comes back EPERM from the host,
			   * which is the same answer real hardware gives, so no gate of
			   * apsim's own is needed or wanted here.
			   */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			/* (fd, path, mode, int PAD, dev_t dev) -- the PAD is in the
			 * vendor's own <sys/syscallargs.h>, and dev is a quadword,
			 * so dev starts at argument 4 and not 3. */
			rv = mknodat((int32_t)sysarg(argbase, 0) == -100
					? AT_FDCWD : (int)sysarg(argbase, 0),
					hostpath_nf(sysarg(argbase, 1)),
					sysarg(argbase, 2),
					(dev_t)sq64_arg(argbase, 4));

			if (rv < 0)
				e = errno;

			break;

		/* ---- privileged operations: EPERM is the faithful answer ------------
		 * Every one of these is root-only on the systems that define it, and
		 * apsim runs its guest unprivileged against a host filesystem it does
		 * not own.  ENOSYS would say "this kernel has no such call", which is
		 * false; EPERM says "not for you", which is both true and what the
		 * callers are written to handle.  Naming them here also stops the
		 * dispatcher's default from hiding a call somebody might want later.
		 */
