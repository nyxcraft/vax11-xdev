/*
 * apsim_sys_core.inc -- Core process & file descriptors: exit/read/write/open/close,
 * lseek, dup/dup2/fcntl, stat/fstat, select/gettimeofday, the id calls,
 * chdir/access/chmod/link/rename, umask/sync, setuid..setregid, writev, nice
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 1: /* exit */
			exit(sysarg(argbase, 0) & 0xff);

		case 4: { /* write(fd,buf,n) */
			uint32_t fd = sysarg(argbase, 0), buf = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *tmp;

			tmp = guest_buf(&n); /* clamp: a short write is legal */

			if (!tmp) {
				e = ENOMEM;
				break;
			}

			guest_read(buf, tmp, n);
			gil_block_enter(); /* a write to a full pipe/socket blocks;
						* drop the GIL so siblings run meanwhile
						*/
			rv = write(fd, tmp, n);

			if (rv < 0)
				e = errno;

			gil_block_leave();
			free(tmp);
			break;
		}

		case 3: { /* read(fd,buf,n) */
			uint32_t fd = sysarg(argbase, 0), buf = sysarg(argbase, 1), n = sysarg(argbase, 2);
			char *tmp;
			struct dirsnap *ds = dir_find(fd);

			if (ds) { /* directory: serve struct-direct blocks from the snapshot */
				long avail = ds->len - ds->off;

				/* clamp n (uint32) to the bytes left.  avail<=0 means EOF; the
				 * old `(long)n < 0' test was always false on LP64 (a uint32
				 * always fits a signed long) and would let a negative avail
				 * become a huge unsigned count if the offset invariant broke.
				 */
				if (avail <= 0)
					n = 0;
				else if ((uint64_t)n > (uint64_t)avail)
					n = (uint32_t)avail;

				guest_write(buf, ds->buf + ds->off, n);
				ds->off += n;
				rv = n;
				break;
			}

			if (n > 16 * 1024 * 1024)
				n = 16 * 1024 * 1024;

			tmp = malloc(n ? n : 1);

			if (!tmp) {
				e = ENOMEM;
				break;
			}

			if (LwpDbg && n <= 4) { /* guest backtrace via the VAX frame chain (fp -> saved
						* pc@+16, saved fp@+12): small reads are the interesting
						* ones (event pipes, single-byte drains).  Symbolize the
						* PCs against `nm` of the guest binary -- this is what
						* located gdb's serial_event_clear hang.
						*/
				uint32_t f = R[FP];
				int d;
				LDBG("read enter fd=%u n=%u bt:", fd, n);

				for (d = 0; d < 18 && f > 0x100 && f < 0x80000000u; d++) {
					fprintf(stderr, " %08x", r32(f + 16));
					f = r32(f + 12);
				}

				fprintf(stderr, "\n");
			}
			gil_block_enter(); /* a read on a pipe/socket/tty blocks;
						* drop the GIL so a sibling can fill it
						*/
			rv = read(fd, tmp, n);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (LwpDbg && n <= 4)
				LDBG("read exit  fd=%u -> %ld\n", fd, rv);

			if (Dbg)
				fprintf(stderr, "[read fd=%u n=%u -> %ld]\n", fd, n, rv);

			if (rv >= 0)
				guest_write(buf, tmp, rv);

			free(tmp);
			break;
		}

		case 5: { /* open(path,flags[,mode]) -- v7/4.1 use flags 0/1/2 with a
			* separate creat(2); 4.2+ fold O_CREAT/O_TRUNC/... into
			* open.  open_flags_g2h translates the whole word for the
			* running personality (shared with openat, case 468).
			*/
			/* open BLOCKS: on a FIFO with no peer yet, and on a tty or
			 * other device that waits for carrier.  So it releases the
			 * GIL like every other blocking call -- open_apply_lock
			 * just below has always done so for its flock, which is
			 * the same argument one step later.  Without it, one LWP
			 * opening a FIFO freezes every sibling, and if the peer it
			 * is waiting for is one of those siblings the guest
			 * deadlocks where real hardware would not.
			 *
			 * The path is copied to the stack first.  hostpath returns
			 * one of four rotating static buffers, and the moment the
			 * GIL is dropped a sibling can call hostpath enough times
			 * to reuse ours -- while the host kernel is still reading
			 * it.  A stack copy is per-thread by construction.
			 */
			char pbuf[2048];
			int lockmode, hf = open_flags_g2h(sysarg(argbase, 1), &lockmode);
			char *p = pbuf;

			snprintf(pbuf, sizeof pbuf, "%s", hostpath(sysarg(argbase, 0)));
			gil_block_enter();
			rv = open(p, hf, sysarg(argbase, 2) & 07777);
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

			if (TraceSys || Dbg)
				fprintf(stderr, "{open %s = %ld}\n", p, rv);

			break;
		}

		case 6: /* close */
			dir_close((int)sysarg(argbase, 0));
			struct kq *q = kq_find((int)sysarg(argbase, 0));

			if (q)
				q->fd = 0;

			rv = close(sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 8: { /* creat(path,mode) */
			char *p = hostpath(sysarg(argbase, 0));

			/* 07777, not 0777, so setuid/setgid/sticky survive -- matching
			 * open/openat/mkdir, which all pass the full permission word. */
			rv = open(p, O_WRONLY | O_CREAT | O_TRUNC, sysarg(argbase, 1) & 07777);

			if (rv < 0)
				e = errno;

			break;
		}

		case 19: { /* lseek(fd,off,whence) */
			struct dirsnap *ds = dir_find((int)sysarg(argbase, 0));

			if (ds) { /* directory snapshot: seekdir/telldir/rewinddir use byte offsets */
				int32_t o = (int32_t)sysarg(argbase, 1);
				int wh = sysarg(argbase, 2);

				long no = wh == 0 ? o : wh == 1 ? ds->off + o
								: ds->len + o;

				if (no < 0)
					no = 0;

				if (no > ds->len)
					no = ds->len;

				ds->off = no;
				rv = no;
				break;
			}

			rv = lseek(sysarg(argbase, 0), (int32_t)sysarg(argbase, 1), sysarg(argbase, 2));

			if (rv < 0)
				e = errno;

			break;
		}

		case 20: /* getpid */
			rv = getenv("APSIM_DET") ? 4242 : getpid();
			break;

		case 64: /* getpagesize -> NBPG*CLSIZE = 1024 on VAX */
			rv = 1024;
			break;

		case 70: /* sstk(incr) -- "increment stack size", which no BSD ever
			  * actually implemented, but which they disagree about how
			  * to not implement.  4.3, Tahoe and Ultrix leave the kernel
			  * function an EMPTY BODY, so it falls off the end and the
			  * call succeeds; Reno rewrote it to return EOPNOTSUPP and
			  * Net/2 and 4.4 kept that.  Both do nothing, but a caller
			  * that tests the return value can tell them apart.
			  */
			if (Knet2 || K44)
				e = EOPNOTSUPP;
			else
				rv = 0;

			break;

		case 94: /* setdopt(...) -- the other half of the descriptor-options
			  * interface 4.3 reserved and never wrote; empty body, so it
			  * succeeds.  getdopt is 91, which NetBSD reuses for
			  * getrandom -- see that case.
			  */
			rv = 0;
			break;

		case 89: /* getdtablesize */
			rv = 20;
			break;

		case 93:
		case 417: { /* select(nfds, rfds, wfds, efds, timeout) -- guest fd ==
				* host fd.  rogue's nap() uses select(0,0,0,0,&tv) purely to
				* sleep, so the common path is timeout-only; the fd masks
				* are handled generally too (32-bit guest fd_set words).
				* 417 is NetBSD __select50 (timeval = {sec64, usec}); vi's
				* input engine lives on it for escape-sequence timeouts.
				*/
			uint32_t nfds = sysarg(argbase, 0);
			uint32_t rp = sysarg(argbase, 1), wp = sysarg(argbase, 2), ep = sysarg(argbase, 3);
			uint32_t tp = sysarg(argbase, 4);
			fd_set rset, wset, eset, *rpp = 0, *wpp = 0, *epp = 0;
			struct timeval tv, *tvp = 0;
			uint32_t nw;
			int i, b, fd;

			/* V8's original select(nfd, rfds, wfds, milli): only read/write
			 * masks, and the 4th arg is an integer millisecond timeout, not a
			 * struct timeval * -- and there is no exceptfds.  (V8 introduced
			 * select; the 5-arg timeval form is a later 4.2BSD refinement.) */
			if (Kv8) {
				uint32_t ms = ep; /* arg 3 = milliseconds */

				ep = 0;
				tv.tv_sec = ms / 1000;
				tv.tv_usec = (ms % 1000) * 1000;
				tvp = &tv;
			}

			if (code == 417 && !Knetbsd) {
				e = EINVAL;
				break;
			}

			if (nfds > 256)
				nfds = 256;

			FD_ZERO(&rset);
			FD_ZERO(&wset);
			FD_ZERO(&eset);

			if (rp) {
				for (i = 0; i < (int)nfds; i++)

					if (r32(rp + (i / 32) * 4) & (1u << (i % 32)))
						FD_SET(i, &rset);

				rpp = &rset;
			}

			if (wp) {
				for (i = 0; i < (int)nfds; i++)

					if (r32(wp + (i / 32) * 4) & (1u << (i % 32)))
						FD_SET(i, &wset);

				wpp = &wset;
			}

			if (ep) {
				for (i = 0; i < (int)nfds; i++)

					if (r32(ep + (i / 32) * 4) & (1u << (i % 32)))
						FD_SET(i, &eset);

				epp = &eset;
			}

			if (tp && !Kv8) { /* Kv8 set tvp from the ms arg above */
				/* timeval tv_usec sits after a 64-bit tv_sec (offset 8) for
				 * the 64-bit-time selects -- NetBSD __select50 (417) and
				 * OpenBSD 5.5+ (Kobsd64, remapped here from 71) -- else after
				 * a 32-bit tv_sec (offset 4). */
				tv.tv_sec = (int32_t)r32(tp + 0);
				tv.tv_usec = (int32_t)r32(tp + (code == 417 || Kobsd64 ? 8 : 4));
				tvp = &tv;
			}

			gil_block_enter(); /* drop the GIL so siblings run while we block;
						* EINTR is handled by the generic ERESTART filter below
						*/
			rv = select((int)nfds, rpp, wpp, epp, tvp);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv < 0)
				break;

			nw = (nfds + 31) / 32; /* write the ready masks back (cleared on timeout) */

			if (rp)

				for (i = 0; i < (int)nw; i++) {
					uint32_t w = 0;

					for (b = 0; b < 32; b++) {
						fd = i * 32 + b;

						if (fd < (int)nfds && FD_ISSET(fd, &rset))
							w |= (1u << b);
					}

					w32(rp + i * 4, w);
				}

			if (wp)

				for (i = 0; i < (int)nw; i++) {
					uint32_t w = 0;

					for (b = 0; b < 32; b++) {
						fd = i * 32 + b;

						if (fd < (int)nfds && FD_ISSET(fd, &wset))
							w |= (1u << b);
					}

					w32(wp + i * 4, w);
				}

			if (ep)

				for (i = 0; i < (int)nw; i++) {
					uint32_t w = 0;

					for (b = 0; b < 32; b++) {
						fd = i * 32 + b;

						if (fd < (int)nfds && FD_ISSET(fd, &eset))
							w |= (1u << b);
					}

					w32(ep + i * 4, w);
				}

			break;
		}

		case 116: { /* gettimeofday(tvp, tzp) */
			uint32_t tvp = sysarg(argbase, 0), tzp = sysarg(argbase, 1);
			struct timeval htv;
			uint32_t sec, usec;

			char *ep = getenv("APSIM_EPOCH");

			if (ep) {
				sec = (uint32_t)strtoul(ep, 0, 0);
				usec = 0;
			} /* base 0: accept hex/octal/decimal */
			else {
				gettimeofday(&htv, 0);
				sec = (uint32_t)htv.tv_sec;
				usec = (uint32_t)htv.tv_usec;
			}

			if (tvp) { /* w32 writes guest little-endian regardless of host byte order */
				w32(tvp, sec);
				w32(tvp + 4, usec);
			}

			if (tzp) {
				w32(tzp, 0);
				w32(tzp + 4, 0);
			}

			rv = 0;
			break;
		}

		case 24: /* getuid -> r0=real, r1=effective (settable via APSIM_UID) */
			rv = Guid;
			rv2 = Guid;
			break;

		case 47: /* getgid */
			rv = Ggid;
			rv2 = Ggid;
			break;

		case 13: { /* time [V7..4.3] / fchdir [NetBSD] -- a genuine number collision:
				* fts(3) descends via fchdir and treats nonzero as failure, so
				* answering with time() here silently broke every fts consumer.
				*/
			char *ep;

			if (Knetbsd) {
				if (fchdir(sysarg(argbase, 0)) < 0)
					e = errno;

				break;
			}

			ep = getenv("APSIM_EPOCH");
			rv = ep ? (long)strtoul(ep, 0, 0) : (getenv("APSIM_DET") ? 1000000000 : time(0));
			break;
		} /* base 0: accept hex/octal/decimal */

		case 17: { /* sbrk/break(addr) -- set program break */
			uint32_t na = sysarg(argbase, 0);

			Brk = na;
			rv = 0;
			break;
		}

		case 31: /* stty(fd, argp) == ioctl TIOCSETP */
			e = do_tty(sysarg(argbase, 0), B_TIOCSETP, sysarg(argbase, 1));
			break;

		case 32: /* gtty(fd, argp) == ioctl TIOCGETP */
			e = do_tty(sysarg(argbase, 0), B_TIOCGETP, sysarg(argbase, 1));
			break;

		case 54: /* ioctl(fd, request, argp) */
			e = do_tty(sysarg(argbase, 0), sysarg(argbase, 1), sysarg(argbase, 2));
			break;

		case 18: { /* stat(path, buf) */
			struct stat st;
			char *p = hostpath(sysarg(argbase, 0));

			if (stat(p, &st) < 0)
				e = errno;
			else
				put_guest_stat(sysarg(argbase, 1), &st);

			break;
		}

		case 28: { /* fstat(fd, buf) */
			struct stat st;

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat(sysarg(argbase, 1), &st);

			break;
		}

		case 10: /* unlink(path) */
			if (unlink(hostpath_nf(sysarg(argbase, 0))) < 0)
				e = errno;

			break;

		case 12: /* chdir(path) */
			if (chdir(hostpath(sysarg(argbase, 0))) < 0)
				e = errno;

			break;

		case 33: /* access(path, mode) */
			if (access(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 15: /* chmod(path, mode) */
			if (chmod(hostpath(sysarg(argbase, 0)), sysarg(argbase, 1) & 07777) < 0)
				e = errno;

			break;

		case 9: /* link(name1, name2) */
			if (link(hostpath(sysarg(argbase, 0)), hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 128: /* rename(from, to) */
			if (rename(hostpath_nf(sysarg(argbase, 0)), hostpath_nf(sysarg(argbase, 1))) < 0)
				e = errno;

			break;

		case 41: { /* dup(oldfd) or dup2 when the 0100 bit is set on oldfd */
			uint32_t of = sysarg(argbase, 0);

			if (of & 0100)
				rv = dup2(of & ~0100, sysarg(argbase, 1)); /* dup2(old,new) */
			else
				rv = dup(of);

			if (rv < 0)
				e = errno;
			else
				dir_close(rv); /* the new fd may have held a stale dir snapshot */

			break;
		}

		case 90: /* dup2(oldd, newd) -- 4.2/4.3 real dup2 (sh pipe fd wiring) */
			rv = dup2(sysarg(argbase, 0), sysarg(argbase, 1));

			if (rv < 0)
				e = errno;
			else
				dir_close(rv); /* newd may have held a stale dir snapshot */

			break;

		case 92: { /* fcntl(fd, cmd, arg) -- cmds 0..4 (F_DUPFD/GETFD/SETFD/
				* GETFL/SETFL) share numbers with the host; FD_CLOEXEC==1
				* both.  Used by sh/cc for close-on-exec + fd duplication.
				*/
			int fd = sysarg(argbase, 0), cmd = sysarg(argbase, 1), arg = sysarg(argbase, 2);

			if (Knetbsd) { /* NetBSD's higher fcntl cmds diverge from the host's --
					* notably F_DUPFD_CLOEXEC=12 (Linux F_SETLEASE!), which
					* ksh uses to stash /dev/tty at a high fd; passing it raw
					* gave a non-tty fd and broke tcsetpgrp/job control.
					*/

				switch (cmd) {
					case 0:
						rv = fcntl(fd, F_DUPFD, arg);
						break; /* F_DUPFD */
					case 1:
						rv = fcntl(fd, F_GETFD);
						break;
					case 2:
						rv = fcntl(fd, F_SETFD, arg);
						break;
					case 3:
						rv = fcntl(fd, F_GETFL);

						if (rv >= 0)
							rv = fl_h2g(rv);

						break;
					case 4:
						rv = fcntl(fd, F_SETFL, fl_g2h(arg));
						break;
					case 5:
						rv = fcntl(fd, F_GETOWN);
						break;
					case 6:
						rv = fcntl(fd, F_SETOWN, arg);
						break;
					case 10: { /* F_CLOSEM: close every fd >= fd */
						int i, mx = (int)sysconf(_SC_OPEN_MAX);

						if (mx < 0 || mx > 4096)
							mx = 4096;

						for (i = fd; i < mx; i++)

							if (!pt_is_internal(i))
								close(i); /* keep our channels */

						rv = 0;
						break;
					}

					case 11: { /* F_MAXFD: highest open fd */
						int i;

						rv = -1;

						for (i = 0; i < 256; i++)

							if (fcntl(i, F_GETFD) >= 0)
								rv = i;

						break;
					}
					case 12:
						rv = fcntl(fd, F_DUPFD_CLOEXEC, arg);
						break; /* F_DUPFD_CLOEXEC */
					default:
						rv = fcntl(fd, cmd, arg);
						break;
				}

				if (rv < 0)
					e = errno;
				else if (cmd == 0 || cmd == 12) /* F_DUPFD[_CLOEXEC]: new fd */
					dir_close(rv);	/* drop any stale dir snapshot */

				break;
			}

			if (cmd == 3) {
				rv = fcntl(fd, F_GETFL);

				if (rv >= 0)
					rv = fl_h2g(rv);
			} /* 4.2 F_GETFL */
			else if (cmd == 4)
				rv = fcntl(fd, F_SETFL, fl_g2h(arg)); /* 4.2 F_SETFL (FNDELAY=04) */
			else
				rv = fcntl(fd, cmd, arg);

			if (rv < 0)
				e = errno;
			else if (cmd == 0) /* F_DUPFD: new fd may hold a stale dir snapshot */
				dir_close(rv);

			break;
		}

		case 60: /* umask(mask) */
			rv = umask(sysarg(argbase, 0) & 0777);
			break;

		case 36: /* sync */
			break;

		case 23: /* setuid */
		case 46: /* setgid */
			rv = 0;
			break; /* accepted (no-op in the sandbox) */

		case 126:      /* setreuid */
		case 127:      /* setregid */
			rv = 0;
			break; /* accepted (no-op in the sandbox) */

		case 121: {    /* writev(fd, iov, iovcnt) -- 4.2 perror() uses this */
			uint32_t fd = sysarg(argbase, 0), iovp = sysarg(argbase, 1), n = sysarg(argbase, 2);
			long total = 0;
			char *buf = iov_gather(iovp, n, &total); /* one GIOMAX-bounded buffer */

			if (!buf) {
				e = ENOMEM;
				break;
			}

			gil_block_enter(); /* one host write, GIL dropped once */
			rv = write((int)fd, buf, (size_t)total);

			if (rv < 0)
				e = errno;

			gil_block_leave();
			free(buf);
			break;
		}

		case 34: /* nice */
			rv = 0;
			break;

