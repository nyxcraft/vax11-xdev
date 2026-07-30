/*
 * apsim_sys_kqueue.inc -- The kqueue event facility: kqueue/kqueue1 and __kevent50/100
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 344:
		case 455: { /* kqueue() / kqueue1(flags) */
			int i;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			for (i = 0; i < KQ_MAX && Kq[i].fd > 0; i++)
				;

			if (i == KQ_MAX) {
				e = EMFILE;
				break;
			}

			rv = open("/dev/null", O_RDONLY | (code == 455 && (sysarg(argbase, 0) & 0x400000) ? O_CLOEXEC : 0));

			if (rv < 0) {
				e = errno;
				break;
			}

			Kq[i].fd = (int)rv;
			memset(Kq[i].ev, 0, sizeof Kq[i].ev);
			break;
		}

		case 435:
		case 501: { /* __kevent50/__kevent100(kq, chg, nchg, evl, nev, ts) */
			struct kq *kqp;
			uint32_t chg, nchg, evl, nev, tsp, i, nout = 0;
			int64_t deadline = -1;

			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			kqp = kq_find((int)sysarg(argbase, 0));

			if (!kqp) {
				e = EBADF;
				break;
			}

			chg = sysarg(argbase, 1);
			nchg = sysarg(argbase, 2);
			evl = sysarg(argbase, 3);
			nev = sysarg(argbase, 4);
			tsp = sysarg(argbase, 5);

			if (nchg > 64 || nev > 64) {
				e = EINVAL;
				break;
			}

			if (tsp)
				deadline = now_ms() + (int64_t)(int32_t)r32(tsp) * 1000 + (int32_t)r32(tsp + 8) / 1000000;

			for (i = 0; i < nchg; i++) { /* apply the changelist */
				uint32_t c = chg + i * 28, id = r32(c), fil = r32(c + 4), fl = r32(c + 8);
				int k, free_ = -1, found = -1;

				for (k = 0; k < KQEV_MAX; k++) {
					if (kqp->ev[k].live && kqp->ev[k].ident == id && kqp->ev[k].filter == fil)
						found = k;
					else if (!kqp->ev[k].live && free_ < 0)
						free_ = k;
				}

				if (fl & 0x0002) {
					if (found >= 0)
						kqp->ev[found].live = 0;

					continue;
				} /* EV_DELETE */

				if (!(fl & 0x0001))
					continue; /* !EV_ADD */

				k = found >= 0 ? found : free_;

				if (k < 0)
					continue;

				kqp->ev[k].live = 1;
				kqp->ev[k].ident = id;
				kqp->ev[k].filter = fil;
				kqp->ev[k].flags = fl;
				kqp->ev[k].fflags = r32(c + 12);
				kqp->ev[k].udata = r32(c + 24);

				if (fil == 3) {
					struct stat st; /* VNODE: baseline */

					if (fstat((int)id, &st) == 0) {
						kqp->ev[k].vsize = st.st_size;
						kqp->ev[k].vmtime = st.st_mtime;
						kqp->ev[k].vnlink = st.st_nlink;
					}
				}

				if (fil == 6) {
					int64_t iv = (int64_t)(int32_t)r32(c + 16); /* TIMER: ms */

					kqp->ev[k].tival_ms = iv > 0 ? iv : 1;
					kqp->ev[k].tnext_ms = now_ms() + kqp->ev[k].tival_ms;
				}
			}

			for (;;) { /* poll loop until an event or the timeout */
				int k;

				for (k = 0; k < KQEV_MAX && nout < nev; k++) {
					struct kqev *v = &kqp->ev[k];
					uint32_t trig = 0;
					int64_t data = 0;

					if (!v->live)
						continue;

					if (v->filter == 0 || v->filter == 1) { /* READ/WRITE */
						struct pollfd pf;

						pf.fd = (int)v->ident;
						pf.events = v->filter == 0 ? POLLIN : POLLOUT;
						pf.revents = 0;

						if (poll(&pf, 1, 0) > 0 && (pf.revents & (pf.events | POLLHUP))) {
							trig = 1;

							if (v->filter == 0) {
								int na = 0;

								if (ioctl(pf.fd, FIONREAD, &na) == 0)
									data = na;
							}
						}
					}
					else if (v->filter == 3) { /* VNODE */
						struct stat st;

						if (fstat((int)v->ident, &st) < 0 || st.st_nlink == 0) {
							if (v->fflags & 0x0001) {
								trig = 0x0001;
							} /* NOTE_DELETE */
						}
						else {
							uint32_t ff = 0;

							if (st.st_size > v->vsize && (v->fflags & (0x0002 | 0x0004)))
								ff |= 0x0002 | 0x0004;
							else if (st.st_mtime != v->vmtime && (v->fflags & 0x0002))
								ff |= 0x0002;

							if (ff) {
								trig = ff & v->fflags;
								v->vsize = st.st_size;
								v->vmtime = st.st_mtime;
							}
						}
					}
					else if (v->filter == 6) { /* TIMER */
						if (now_ms() >= v->tnext_ms) {
							trig = 1;
							data = 1;
							v->tnext_ms += v->tival_ms;
						}
					}

					if (trig) {
						uint32_t o = evl + nout * 28;

						w32(o, v->ident);
						w32(o + 4, v->filter);
						w32(o + 8, v->flags & 0x0020);
						w32(o + 12, v->filter == 3 ? trig : 0);
						w32(o + 16, (uint32_t)data);
						w32(o + 20, (uint32_t)(data >> 32));
						w32(o + 24, v->udata);

						if (v->flags & 0x0010)
							v->live = 0; /* EV_ONESHOT */

						nout++;
					}
				}

				if (nout || nev == 0)
					break;

				if (deadline >= 0 && now_ms() >= deadline)
					break;

				struct timespec del = {0, 100000000};

				int rc, se; /* 100ms tick */
				gil_block_enter();
				rc = nanosleep(&del, 0);
				se = errno;
				gil_block_leave();

				if (rc < 0 && se == EINTR) {
					e = EINTR;
					break;
				}

				if (SigRaised) {
					e = EINTR;
					break;
				}
			}

			if (!e)
				rv = nout;

			break;
		}

