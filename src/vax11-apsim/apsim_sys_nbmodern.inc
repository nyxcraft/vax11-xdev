/*
 * apsim_sys_nbmodern.inc -- Modern NetBSD ABI: the versioned stat (stat30 278/387, __stat50
 * 439..441), __getdents30, __wait450, __sig{procmask,suspend}14,
 * __sigaction_sigtramp, get/setcontext, pipe2, poll, geteuid/set*id,
 * NetBSD getrlimit(194), the statvfs90 trio
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 278: case 387: { /* stat(path, buf) -> stat30 */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (stat(hostpath(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb30(sysarg(argbase, 1), &st);

			break;
		}

		case 279: case 388: { /* fstat(fd, buf) -> stat30 */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb30(sysarg(argbase, 1), &st);

			break;
		}

		case 280: case 389: { /* lstat(path, buf) -> stat30 */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (lstat(hostpath_nf(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb30(sysarg(argbase, 1), &st);

			break;
		}

		case 439: { /* __stat50(path, buf) */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (stat(hostpath(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 1), &st);

			break;
		}

		case 440: { /* __fstat50(fd, buf) */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 1), &st);

			break;
		}

		case 441: { /* __lstat50(path, buf) */
			struct stat st;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (lstat(hostpath_nf(sysarg(argbase, 0)), &st) < 0)
				e = errno;
			else
				put_guest_stat_nb(sysarg(argbase, 1), &st);

			break;
		}

		case 390: { /* __getdents30(fd, buf, count) -- modern NetBSD dirent:
				* d_fileno u64 @0, d_reclen u16 @8, d_namlen u16 @10,
				* d_type u8 @12, name @13; reclen = (13+len+1+7)&~7
				*/
			int fd = (int)sysarg(argbase, 0);
			uint32_t gbuf = sysarg(argbase, 1), cnt = sysarg(argbase, 2);
			char hb[4096];
			long n, off;
			uint32_t out = 0;
			long long resume = -1;
			off_t before;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			before = lseek(fd, 0, SEEK_CUR);
			n = syscall(SYS_getdents64, fd, hb, sizeof hb);

			if (n < 0) {
				e = errno;
				break;
			}

			for (off = 0; off < n;) {
				uint64_t ino;
				int64_t doff;
				uint16_t hrl;
				unsigned char typ;
				char *nm;
				uint32_t nlen, rl, z;

				memcpy(&ino, hb + off, 8);
				memcpy(&doff, hb + off + 8, 8);
				memcpy(&hrl, hb + off + 16, 2);
				typ = hb[off + 18];
				nm = hb + off + 19;
				nlen = strlen(nm);
				rl = (13u + nlen + 1 + 7u) & ~7u;

				if (out + rl > cnt) { /* push unconsumed entries back to the kernel */
					lseek(fd, resume >= 0 ? (off_t)resume : before, SEEK_SET);

					if (out == 0)
						e = EINVAL;

					break;
				}

				w32(gbuf + out + 0, (uint32_t)ino);
				w32(gbuf + out + 4, (uint32_t)(ino >> 32));
				w16(gbuf + out + 8, (uint16_t)rl);
				w16(gbuf + out + 10, (uint16_t)nlen);
				wb(gbuf + out + 12, typ);
				guest_write(gbuf + out + 13, nm, nlen + 1);

				for (z = out + 13 + nlen + 1; z < out + rl; z++)
					wb(gbuf + z, 0);

				out += rl;
				resume = doff;
				off += hrl;
			}

			rv = out;
			break;
		}

		case 449: { /* __wait450(pid, status, options, rusage) */
			int pid, opts, st;
			uint32_t stp, rup;
			pid_t r;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			pid = (int)sysarg(argbase, 0);
			stp = sysarg(argbase, 1);
			opts = (int)sysarg(argbase, 2) & (WNOHANG | WUNTRACED);
			rup = sysarg(argbase, 3);

			if (Gptrace) {
				int rp, rc = pt_wait(pid, &st, opts, &rp);

				if (rc == -1) {
					e = EINTR;
					break;
				}

				if (rc == -2) {
					e = ECHILD;
					break;
				}

				if (rc == 1) {
					if (stp)
						w32(stp, rp ? wait_status_42(st) : 0);

					if (rup) {
						char z[80];

						memset(z, 0, sizeof z);
						guest_write(rup, z, sizeof z);
					}

					rv = rp;
					break;
				}
			}

			r = blk_waitpid(pid, &st, opts);

			if (r < 0) {
				e = errno;
				break;
			}

			if (stp)
				w32(stp, r ? wait_status_42(st) : 0);

			if (rup) {
				char z[80];

				memset(z, 0, sizeof z);
				guest_write(rup, z, sizeof z);
			} /* rusage50: 2 tv + 14 longs */

			rv = r;
			break;
		}

		case 293: { /* __sigprocmask14(how, set, oset) -- sigset_t = 4 words, we use word 0 */
			int how;
			uint32_t us, uo, old = Gsigmask;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			how = (int)sysarg(argbase, 0);
			us = sysarg(argbase, 1);
			uo = sysarg(argbase, 2);

			if (uo) {
				w32(uo, old);
				w32(uo + 4, 0);
				w32(uo + 8, 0);
				w32(uo + 12, 0);
			}

			if (us) {
				uint32_t m = r32(us);

				if (how == 1)
					Gsigmask |= m; /* SIG_BLOCK */
				else if (how == 2)
					Gsigmask &= ~m; /* SIG_UNBLOCK */
				else if (how == 3)
					Gsigmask = m; /* SIG_SETMASK */
				else {
					e = EINVAL;
					break;
				}

				Gsigmask &= ~(sigbit(9) | sigbit(17));
			} /* KILL/STOP unblockable */

			sync_tty_sigs(); /* a (un)blocked tty stop signal flips host disposition */
			SigRaised = 1;
			rv = 0;
			break;
		}

		case 294: { /* __sigsuspend14(set) -- like sigpause with the new sigset */
			uint32_t sp = sysarg(argbase, 0);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			sig_suspend(sp ? r32(sp) : 0);
			SigRaised = 1;
			e = EINTR;
			break;
		}

		case 340: { /* __sigaction_sigtramp(sig, nsa, osa, tramp, vers)
				* struct sigaction: handler@0, sigset_t mask@4 (16 bytes), flags@20.
				* A vers-3 trampoline (libc __sigtramp_siginfo_3, the only vers
				* NetBSD 10/vax libc registers) switches delivery to the NATIVE
				* siginfo/ucontext frame; otherwise the synthetic path serves.
				*/
			int s;
			uint32_t nsa, osa, tramp, vers;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			s = (int)sysarg(argbase, 0);
			nsa = sysarg(argbase, 1);
			osa = sysarg(argbase, 2);
			tramp = sysarg(argbase, 3);
			vers = sysarg(argbase, 4);

			if (s < 1 || s > 31) {
				e = EINVAL;
				break;
			}

			if (osa) {
				w32(osa + 0, Gsig[s]);
				w32(osa + 4, Gsig_mask[s]);
				w32(osa + 8, 0);
				w32(osa + 12, 0);
				w32(osa + 16, 0);
				w32(osa + 20, Gsig_flags[s]);
			}

			if (nsa) {
				Gsig[s] = r32(nsa + 0);
				Gsig_mask[s] = r32(nsa + 4);
				Gsig_reliable[s] = 1;
				Gsig_flags[s] = r32(nsa + 20);	       /* sa_flags: RESTART/RESETHAND/NODEFER */
				Gsig_onstack[s] = (Gsig_flags[s] & 1); /* SA_ONSTACK */
				NbTramp[s] = (vers == 3 && Gsig[s] > 1) ? tramp : 0;
				sync_sigign(s);
			}

			if (TraceSys)
				fprintf(stderr, " [sig %d h=0x%08x fl=0x%x tramp=0x%08x v%u]",
					s, nsa ? Gsig[s] : 0xffffffffu, nsa ? Gsig_flags[s] : 0, tramp, vers);

			rv = 0;
			break;
		}

		case 308: { /* setcontext(ucp) -- the return half of native delivery: the
				* trampoline re-enters the kernel here after the handler, and
				* the whole CPU/mask/sigstack state comes from guest memory.
				*/
			uint32_t ucp = sysarg(argbase, 0), fl;
			int k;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!ucp) {
				e = EINVAL;
				break;
			}

			fl = r32(ucp + 0);

			if (fl & 0x04) { /* _UC_CPU */
				for (k = 0; k < 12; k++)
					R[k] = r32(ucp + 36 + 4 * k);

				R[AP] = r32(ucp + 36 + 48);
				R[FP] = r32(ucp + 36 + 52);
				R[SP] = r32(ucp + 36 + 56);
				R[PC] = r32(ucp + 36 + 60);
				unpack_ps(r32(ucp + 36 + 64));
			}

			if (fl & 0x01)
				Gsigmask = r32(ucp + 8) & ~(sigbit(9) | sigbit(17)); /* _UC_SIGMASK */

			if (fl & 0x00010000)
				Gonstack = 1; /* _UC_SETSTACK */

			if (fl & 0x00020000)
				Gonstack = 0; /* _UC_CLRSTACK */

			SigRaised = 1;	      /* mask change may free a pending signal */

			if (TraceSys)
				fprintf(stderr, " -> setcontext pc=0x%08x\n", R[PC]);

			return;
		} /* context fully replaced -- no syscall_ret */

		case 307: { /* getcontext(ucp) -- resuming the stored context re-returns
				* from getcontext with r0=0 (stored, not live)
				*/
			uint32_t ucp = sysarg(argbase, 0);
			int k;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			w32(ucp + 0, 0x01 | 0x02 | 0x04); /* _UC_SIGMASK|_UC_STACK|_UC_CPU */
			w32(ucp + 4, 0);
			w32(ucp + 8, Gsigmask);
			w32(ucp + 12, 0);
			w32(ucp + 16, 0);
			w32(ucp + 20, 0);
			w32(ucp + 24, AltBase); /* uc_stack {ss_sp, ss_size, ss_flags} */
			w32(ucp + 28, AltSize);
			w32(ucp + 32, (AltBase ? 0 : 4) | (Gonstack ? 1 : 0));
			w32(ucp + 36 + 0, 0);	      /* r0: success on resume */

			for (k = 1; k < 12; k++)
				w32(ucp + 36 + 4 * k, R[k]);

			w32(ucp + 36 + 48, R[AP]);
			w32(ucp + 36 + 52, R[FP]);
			w32(ucp + 36 + 56, R[SP]);
			w32(ucp + 36 + 60, R[PC]);
			w32(ucp + 36 + 64, pack_ps());
			rv = 0;
			break;
		}

		case 453: { /* pipe2(fildes[2], flags) -- NetBSD O_NONBLOCK=4, O_CLOEXEC=0x400000 */
			int hf = 0, fds[2];
			uint32_t gp, gfl;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gp = sysarg(argbase, 0);
			gfl = sysarg(argbase, 1);

			if (gfl & 4)
				hf |= O_NONBLOCK;

			if (gfl & 0x400000)
				hf |= O_CLOEXEC;

			if (pipe2(fds, hf) < 0) {
				e = errno;
				break;
			}

			w32(gp, fds[0]);
			w32(gp + 4, fds[1]);
			rv = 0;
			break;
		}

		case 209: { /* poll(fds, nfds, timeout) -- struct pollfd and event bits match */
			uint32_t gp = sysarg(argbase, 0), nf = sysarg(argbase, 1), i;
			int tmo = (int)(int32_t)sysarg(argbase, 2);
			struct pollfd *pf;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (nf > 256) {
				e = EINVAL;
				break;
			}

			pf = gbuf_n(nf, sizeof *pf);

			if (!pf) {
				e = ENOMEM;
				break;
			}

			for (i = 0; i < nf; i++) {
				pf[i].fd = (int32_t)r32(gp + i * 8);
				pf[i].events = r16(gp + i * 8 + 4);
				pf[i].revents = 0;
			}

			gil_block_enter(); /* drop the GIL so siblings run while we block */
			rv = poll(pf, nf, tmo);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0)

				for (i = 0; i < nf; i++)
					w16(gp + i * 8 + 6, pf[i].revents);

			free(pf);
			break;
		}

		case 25: /* geteuid [NetBSD] */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = Guid;
			break;

		case 181: /* setgid  -- accept (guest identity model; see 11-threat-model) */
		case 182: /* setegid -- accept */
		case 183: /* seteuid -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 194: { /* getrlimit(res, rlp) -- NetBSD rlim_t is 64-bit: 2 x u64.
				* Resource-specific for the ones libc/libpthread actually read:
				* RLIMIT_STACK(3) must be a sane FINITE size or libpthread's
				* main-thread stack sizing rejects it ("Stacksize limit too
				* low"); RLIMIT_NOFILE(8) bounds fd scans.  Others: infinity.
				*/
			int res = (int)sysarg(argbase, 0);
			uint32_t rlp = sysarg(argbase, 1);
			uint32_t cl = 0xffffffff, ch = 0x7fffffff, ml = 0xffffffff, mh = 0x7fffffff;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (res == 3) {
				cl = 8u << 20;
				ch = 0;
				ml = 64u << 20;
				mh = 0;
			} /* stack 8M/64M */
			else if (res == 8) {
				cl = 1024;
				ch = 0;
				ml = 1024;
				mh = 0;
			} /* NOFILE */

			if (rlp) {
				w32(rlp + 0, cl);
				w32(rlp + 4, ch);
				w32(rlp + 8, ml);
				w32(rlp + 12, mh);
			}

			rv = 0;
			break;
		}
		case 195: /* setrlimit -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 485: { /* __fstatvfs190(fd, buf, flags) -- opendir() gates on this
				* (MNT_UNION / NFS detection); real host data, presented as ffs
				*/
			uint32_t bp = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (bp)
				e = put_guest_statvfs(bp, 0, (int)sysarg(argbase, 0));

			break;
		}

		case 484: { /* __statvfs190(path, buf, flags) */
			uint32_t bp = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (bp)
				e = put_guest_statvfs(bp, hostpath(sysarg(argbase, 0)), -1);

			break;
		}

		case 483: { /* __getvfsstat90(buf, bufsize, flags) -> number of mounts.
				* The guest sees exactly one mounted filesystem: its root.
				*/
			uint32_t bp = sysarg(argbase, 0), bs = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!bp) {
				rv = 1;
				break;
			} /* NULL: just the count */

			if (bs < NB_STATVFS_SZ) {
				rv = 0;
				break;
			} /* no room for any entry */

			e = put_guest_statvfs(bp, Root ? Root : "/", -1);

			if (!e)
				rv = 1;

			break;
		}

