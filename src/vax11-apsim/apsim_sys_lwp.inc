/*
 * apsim_sys_lwp.inc -- NetBSD LWP/threads and 64-bit (_50) time: the _lwp_* suite
 * (self/park/unpark/create/exit/wait/kill/ctl/...), _sched_*,
 * __gettimeofday50/__nanosleep50/__setitimer50/__clock_gettime50
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 311: /* _lwp_self -> current lwp id */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = Cur ? Cur->lid : 1;
			break;

		case 316: /* _lwp_getprivate -> stored TCB pointer */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = NB_lwp_private;
			break;

		case 317: /* _lwp_setprivate(ptr) -- store TLS/TCB pointer */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			NB_lwp_private = sysarg(argbase, 0);
			rv = 0;
			break;

		/* ---- libpthread LWP park/unpark.  _lwp_park blocks the calling LWP
		* until another LWP unparks it or the timeout elapses; an unpark that
		* arrives first is kept as a token, so the next park returns at once.
		* A park may itself unpark a target LWP in the same call (the `unpark'
		* arg).  ___lwp_park60(clockid, flags, ts, unpark, hint, unparkhint):
		* ts at arg2 = {sec64, nsec}.
		*/

		case 478:
		case 320:
		case 434: { /* _lwp_park: block until unparked/timeout.
				* ___lwp_park60(clockid, flags, ts, unpark, hint, unparkhint);
				* compat forms put ts@arg0, unpark-lid@arg1.  A park can also
				* unpark another LWP in the same call (the `unpark` arg).
				*/
			uint32_t tsp, uarg;
			int64_t ms = -1;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			if (code == 478) {
				tsp = sysarg(argbase, 2);
				uarg = sysarg(argbase, 3);

				if (tsp)
					ms = (int64_t)(int32_t)r32(tsp) * 1000 + (int32_t)r32(tsp + 8) / 1000000;
			}
			else {
				tsp = sysarg(argbase, 0);
				uarg = sysarg(argbase, 1);

				if (tsp)
					ms = (int64_t)(int32_t)r32(tsp) * 1000 + (int32_t)r32(tsp + (code == 434 ? 8 : 4)) / 1000000;
			}

			if (uarg)
				lwp_unpark_lid((int)uarg);

			if (Cur->unpark) {
				Cur->unpark = 0;
				rv = 0;
				break;
			} /* a token was waiting */

			Cur->state = LWP_PARK;
			Cur->waitlid = -1;
			Cur->deadline = (ms >= 0) ? lwp_now_ms() + ms : -1;
			int w = lwp_park_wait();

			if (w)
				e = w;
			else
				rv = 0;

		   /* blocks this thread; EINTR
			* flows through the ERESTART filter (re-park or deliver)
			*/
			break;
		}

		case 321: { /* _lwp_unpark(lwp, hint) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();
			lwp_unpark_lid((int)sysarg(argbase, 0));
			rv = 0;
			break;
		}

		case 322: { /* _lwp_unpark_all(targets, ntargets, hint) -> count */
			uint32_t lp = sysarg(argbase, 0), n = sysarg(argbase, 1), i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			if (lp)

				for (i = 0; i < n && i < 1024; i++)
					lwp_unpark_lid((int)r32(lp + i * 4));

			rv = n;
			break;
		}

		case 313:
		case 314: /* _lwp_suspend / _lwp_continue -- accept as a no-op (not modelled) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 310: /* _lwp_exit -- terminate the current LWP (this host thread ends) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			if (Nlwp <= 1)
				exit(0); /* last LWP: the process exits */

			Nlwp--;
			Cur->state = Cur->detached ? LWP_FREE : LWP_ZOMB;
			LDBG("exit lid=%d Nlwp=%d\n", Cur->lid, Nlwp);
			lwp_wake_waiters(Cur->lid);
			gil_drop(); /* release the GIL, then leave the thread */
			pthread_exit(0);
			/* NOTREACHED */

		case 312: { /* _lwp_wait(lid, &departed) -- reap/await a departed LWP */
			int wlid = (int)sysarg(argbase, 0);
			uint32_t dep = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();

			for (;;) { /* claim a departed LWP, or block until one departs and retry */
				struct glwp *z = 0;
				int i, w;

				for (i = 0; i < NLWP; i++) /* claim atomically under the GIL */

					if (Lwp[i].state == LWP_ZOMB && (wlid == 0 || Lwp[i].lid == wlid)) {
						z = &Lwp[i];
						break;
					}

				if (z) {
					if (dep)
						w32(dep, (uint32_t)z->lid);

					z->state = LWP_FREE; /* reaped exactly once */
					rv = 0;
					break;
				}

				if (wlid && !lwp_by_lid(wlid)) { /* target gone (never existed / already reaped) */
					e = ESRCH;
					break;
				}

				Cur->state = LWP_PARK; /* block until a departure rouses us, then retry the claim */
				Cur->deadline = -1;
				Cur->waitlid = wlid;
				Cur->waitdep = 0; /* the claim above writes *departed, not the waker */
				w = lwp_park_wait();

				if (w) { /* interrupted by a signal */
					e = w;
					break;
				}
			}

			break;
		}

		case 318: { /* _lwp_kill(lwp, sig) -- deliver sig to a specific LWP */
			int tl = (int)sysarg(argbase, 0), gs = (int)sysarg(argbase, 1);
			struct glwp *t;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (gs < 0 || gs >= 32) {
				e = EINVAL;
				break;
			}

			lwp_main_init();
			t = (tl <= 0) ? Cur : lwp_by_lid(tl); /* <=0 targets the caller (lwpid 0/self) */

			if (!t) {
				e = ESRCH;
				break;
			}

			if (gs == 0) {
				rv = 0;
				break;
			} /* sig 0: existence check only */

			t->tpending[gs] = 1;
			SigRaised = 1; /* thread-directed: delivered on t, its mask */
			lwp_poke(t);   /* rouse t if parked or blocked in a syscall */
			rv = 0;
			break;
		}

		case 323: /* _lwp_setname -- accept */
		case 319: /* _lwp_detach -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 324: /* _lwp_getname(lwp, name, len) -> "" */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			uint32_t nb = sysarg(argbase, 1), nl = sysarg(argbase, 2);

			if (nb && nl)
				wb(nb, 0);

			rv = 0;
			break;

		case 325: { /* _lwp_ctl(features, &addr) -- per-LWP fast-info area.
				* struct lwpctl { volatile int lc_curcpu, lc_pctr; }; hand back
				* a small guest region with lc_curcpu = 0 (cpu 0, not NONE).
				*/
			uint32_t ap2 = sysarg(argbase, 1);

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			if (!NB_lwpctl) {
				NB_lwpctl = NB_mmap_next;
				NB_mmap_next += PGSZ;
				w32(NB_lwpctl, 0);
				w32(NB_lwpctl + 4, 0);
			}

			if (ap2)
				w32(ap2, NB_lwpctl);

			rv = 0;
			break;
		}

		case 346: /* _sched_setparam -- accept as a no-op (scheduling is the host's) */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 416: /* __posix_fadvise50(fd, PAD, off64, len64, advice) -- advisory
			* I/O hint (xz issues it); nothing to model, accept
			*/

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 309: { /* _lwp_create(ucontext, flags, &new_lwp) -- spawn an LWP (a
				* real host thread) sharing the guest address space.  The start
				* context's machine state (gregs at ucp+36: r0-r11, ap, fp, sp,
				* pc, psl) becomes the new LWP's registers; _UC_TLSBASE means the
				* TLS pointer sits at [sp] (pop it, as cpu_setmcontext does).
				*/
			uint32_t ucp = sysarg(argbase, 0), flags = sysarg(argbase, 1), nlp = sysarg(argbase, 2), fl, psl;
			struct glwp *l;
			int i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			lwp_main_init();
			l = lwp_alloc();

			if (!l) {
				e = EAGAIN;
				break;
			}

			for (i = 0; i < 12; i++)
				l->start_R[i] = r32(ucp + 36 + 4 * i);

			l->start_R[12] = r32(ucp + 36 + 48);
			l->start_R[13] = r32(ucp + 36 + 52);
			l->start_R[14] = r32(ucp + 36 + 56);
			l->start_R[15] = r32(ucp + 36 + 60);
			psl = r32(ucp + 36 + 64);
			l->start_cc[0] = (psl >> 3) & 1;
			l->start_cc[1] = (psl >> 2) & 1;
			l->start_cc[2] = (psl >> 1) & 1;
			l->start_cc[3] = psl & 1;
			fl = r32(ucp + 0);

			if (fl & 0x00080000) {
				l->start_priv = r32(l->start_R[14]);
				l->start_R[14] += 4;
			} /* _UC_TLSBASE */

			l->start_sigmask = Gsigmask;
			l->waitlid = -1;
			l->detached = (flags & 1) ? 1 : 0; /* LWP_DETACHED */
			l->state = LWP_RUN;
			Nlwp++;

			if (nlp)
				w32(nlp, (uint32_t)l->lid);

			if (pthread_create(&l->th, 0, lwp_thread_main, l) != 0) { /* spawn the host thread */
				l->state = LWP_FREE;
				Nlwp--;
				e = EAGAIN;
				break;
			}

			pthread_detach(l->th); /* never joined; LWP lifecycle is via glwp */
			LDBG("create lid=%d Nlwp=%d\n", l->lid, Nlwp);
			rv = 0;
			break;
		}

		case 418: { /* __gettimeofday50(tv, tz) -- 64-bit time_t */
			uint32_t tvp = sysarg(argbase, 0);
			struct timeval tv;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			gettimeofday(&tv, 0);

			if (tvp) {
				w32(tvp + 0, (uint32_t)tv.tv_sec);
				w32(tvp + 4, (uint32_t)((uint64_t)tv.tv_sec >> 32));
				w32(tvp + 8, tv.tv_usec);
			}

			rv = 0;
			break;
		}

		case 430: { /* __nanosleep50(rqtp, rmtp) -- timespec {time_t64, long nsec} */
			uint32_t rq = sysarg(argbase, 0), rm = sysarg(argbase, 1);
			struct timespec req, rem;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			req.tv_sec = (int32_t)r32(rq + 0);
			req.tv_nsec = (int32_t)r32(rq + 8);
			int rc;

			gil_block_enter();
			rc = nanosleep(&req, &rem);
			e = rc < 0 ? errno : 0;
			gil_block_leave();

			if (e) { /* EINTR: report remaining */
				if (rm) {
					w32(rm + 0, (uint32_t)rem.tv_sec);
					w32(rm + 4, 0);
					w32(rm + 8, rem.tv_nsec);
				}
			}

			break;
		}

		case 425:
		case 426: { /* __setitimer50(which,new,old) / __getitimer50(which,val)
				* NetBSD alarm(3) is setitimer(ITIMER_REAL) in libc, so every
				* timeout user (ftp, ping, ...) lands here.  itimerval is a
				* pair of 64-bit-time_t timevals: {sec64@0, usec@8} = 12 each,
				* interval@0 value@12.  VIRTUAL/PROF tick on host CPU time,
				* which runs hot relative to emulated instructions -- fine for
				* their profiling role.
				*/
			int which = (int)sysarg(argbase, 0), hw;
			uint32_t np, op;
			struct itimerval nv, ov;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			hw = which == 0 ? ITIMER_REAL : which == 1 ? ITIMER_VIRTUAL
						: which == 2	   ? ITIMER_PROF
								: -1;

			if (hw < 0) {
				e = EINVAL;
				break;
			}

			memset(&ov, 0, sizeof ov);

			if (code == 426) {
				op = sysarg(argbase, 1);

				if (getitimer(hw, &ov) < 0) {
					e = errno;
					break;
				}
			}
			else {
				np = sysarg(argbase, 1);
				op = sysarg(argbase, 2);

				if (!np) {
					e = EFAULT;
					break;
				}

				memset(&nv, 0, sizeof nv);
				nv.it_interval.tv_sec = (int32_t)r32(np + 0);
				nv.it_interval.tv_usec = (int32_t)r32(np + 8);
				nv.it_value.tv_sec = (int32_t)r32(np + 12);
				nv.it_value.tv_usec = (int32_t)r32(np + 20);

				if (setitimer(hw, &nv, &ov) < 0) {
					e = errno;
					break;
				}
			}

			if (op) {
				w32(op + 0, (uint32_t)ov.it_interval.tv_sec);
				w32(op + 4, 0);
				w32(op + 8, (uint32_t)ov.it_interval.tv_usec);
				w32(op + 12, (uint32_t)ov.it_value.tv_sec);
				w32(op + 16, 0);
				w32(op + 20, (uint32_t)ov.it_value.tv_usec);
			}

			rv = 0;
			break;
		}

		case 427: { /* __clock_gettime50(clk, ts) -- 64-bit time_t */
			int clk = (int)sysarg(argbase, 0);
			uint32_t tsp = sysarg(argbase, 1);
			struct timespec ts;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			clock_gettime(clk == 3 ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);

			if (tsp) {
				w32(tsp + 0, (uint32_t)ts.tv_sec);
				w32(tsp + 4, (uint32_t)((uint64_t)ts.tv_sec >> 32));
				w32(tsp + 8, ts.tv_nsec);
			}

			rv = 0;
			break;
		}
		/* ---- Ultrix-32: DEC's additions above the 4.2BSD numbering ----
		 * Gated on Kultrix because this range is not free in the other
		 * personalities -- NetBSD numbers 151-170 for its own calls, and
		 * System V R2 reaches the same IPC functionality through the
		 * multiplexed msgsys/semsys/shmsys at 49/53/52 instead.  Numbers
		 * are from the distribution's own syscall.h, and are stable across
		 * the Ultrix VAX line: 2.0 and 4.5 agree on all of them.
		 *
		 * They are stable only ON THE VAX.  Ultrix 4.x also ran on MIPS
		 * DECstations, and its syscall.h gives that port a DIFFERENT set
		 * behind #ifdef __mips -- uname 179, getdirentries 159,
		 * get/setdomainname 165/166 -- while the VAX arm keeps 158/164/
		 * 169/170 and spends 159 on shmsys.  Reading the MIPS arm as a
		 * later revision of the VAX one is a mistake worth naming here,
		 * because the header presents both without a version in sight.
		 */

