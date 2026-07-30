/*
 * apsim_sys_proc.inc -- Signals, process control and lifecycle: alarm/kill/pause, the 4.1
 * one-shot and 4.2/4.3 sigvec/sigblock/sigsetmask/sigreturn/sigstack suites,
 * getppid/getpgrp/setsid/setpgrp, fork/vfork, wait/wait3, pipe, exec/execve
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 27: /* alarm(sec) */
			rv = alarm(sysarg(argbase, 0));
			break;

		case 48: { /* ssig(sig, handler) -> old handler  (4.1 one-shot signal()) */
			int sig = sysarg(argbase, 0);
			uint32_t h = sysarg(argbase, 1);

			if (sig >= 1 && sig < 32) {
				rv = Gsig[sig];
				Gsig[sig] = h;
				Gsig_reliable[sig] = 0;
				Gsig_mask[sig] = 0;
				Gsig_flags[sig] = 0; /* v7/4.1: interrupted syscalls EINTR */
				sync_sigign(sig);
			}
			else
				e = EINVAL;

			break;
		}

		case 37: { /* kill(pid,sig) */
			int pid = (int)sysarg(argbase, 0), gsig = (int)sysarg(argbase, 1);
			int self = getenv("APSIM_DET") ? 4242 : (int)getpid();

			if (pid == self || pid == (int)getpid()) { /* kill self == raise: deliver in-loop */
				if (gsig >= 1 && gsig < 32) {
					GSI[gsig].code = 0; /* SI_USER, from ourselves */
					GSI[gsig].pid = (int32_t)getpid();
					GSI[gsig].uid = (int32_t)Guid;
					GSI[gsig].status = 0;
					GSI[gsig].addr = 0;
					Pending[gsig] = 1;
					SigRaised = 1;
					rv = 0;
				}
				else
					e = EINVAL;
			}
			else { /* other process: translate BSD->host signal */
				int hs = (gsig >= 1 && gsig < 32) ? sig_g2h(gsig) : gsig;

				rv = kill(pid, hs ? hs : gsig);

				if (rv < 0)
					e = errno;
			}

			break;
		}

		case 29: /* pause -- block until a deliverable signal, then EINTR */
			for (;;) {
				struct timespec ts = {0, 50 * 1000 * 1000};

				if (sig_deliverable_here())
					break; /* a signal is pending+unblocked: return, exec loop delivers */

				gil_block_enter();
				nanosleep(&ts, 0); /* bounded (see sig_suspend): a raced signal
						    * can't hang us; forwarded signals wake it now */
				gil_block_leave();
			}

			e = EINTR;
			break;

		case 39: /* getppid [4.4, NetBSD] vs old-4.1 setpgrp -- the number was reused.
			  * 4.4 is where getppid took it; NetBSD inherited that. */
			if (Knetbsd || K44 || Knet2) {
				rv = getppid(); /* guest pids are host pids (real fork) */
				break;
			}

			rv = 0; /* old 4.1 setpgrp: no-op */
			break;

		case 81: /* getpgrp(pid) [BSD] / getpgrp(void) [NetBSD] -> own pgrp.
			* NetBSD takes NO argument, so a garbage pid word must not
			* reach getpgid() -- doing so returned ESRCH and made ksh
			* disable job control ("j_init: getpgrp() failed").
			*/
			rv = getpgid(Knetbsd ? 0 : (pid_t)sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 207: /* getpgid(pid) [NetBSD] */
			rv = getpgid((pid_t)sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 286: /* getsid(pid) [NetBSD] */
			rv = getsid((pid_t)sysarg(argbase, 0));

			if (rv < 0)
				e = errno;

			break;

		case 172: /* setsid(void) [Ultrix 3.0+] -- same call at DEC's number */
			if (!Kultrix) {
				e = ENOSYS;
				break;
			}

			/* FALLTHROUGH */
		case 147: /* setsid(void) [NetBSD] -- new session/pgrp */
			rv = setsid();

			if (rv < 0)
				e = errno;

			break;

		case 82: /* setpgrp(pid, pgrp) / NetBSD setpgid(pid, pgrp) */
			rv = setpgid((pid_t)sysarg(argbase, 0), (pid_t)sysarg(argbase, 1));

			if (rv < 0)
				e = errno;

			break;

		case 2:
		case 66:
		case 282: { /* fork / vfork(66) / NetBSD __vfork14(282) --
				* real host fork; r1 flags parent(0)/child(1)
				*/
			int mt = Nlwp > 1;
			pid_t pid = fork();

			if (pid < 0) {
				syscall_ret(0, 0, errno);

				if (TraceSys)
					fprintf(stderr, " -> err\n");

				return;
			}

			if (pid == 0) {
				if (mt)
					lwp_fork_child_reset(); /* survive a multithreaded fork */

				LDBG("fork child (mt=%d) Nlwp=%d\n", mt, Nlwp);
				R[0] = getppid();
				R[1] = 1;
				trace_reopen(); /* child: own trace file */
				sig_pipe_init(); /* child: own signal self-pipe, not the parent's */

				{ /* POSIX: the child starts with NO pending signals -- the
				   * parent's Pending[]/GSI[] and the surviving LWP's
				   * tpending[] do not carry over (the signal MASK does).
				   * Only the calling thread survives the fork, so its
				   * tpending is the only per-LWP set to clear. */
					int gs;

					for (gs = 0; gs < 32; gs++) {
						Pending[gs] = 0;
						Cur->tpending[gs] = 0;
						memset(&GSI[gs], 0, sizeof GSI[gs]);
					}

					SigRaised = 0;
				}

				if (Gptrace) {	/* a forked child is untraced and is nobody's tracer
						* yet: drop inherited channels/table (real ptrace has
						* no TRACEFORK here) so it starts clean
						*/
					int fi;

					for (fi = 0; fi < PtFdN; fi++)
						close(PtFd[fi]);

					PtFdN = 0;
					PtListen = -1;
					PtToTracer = -1;
					Traced = 0;
					TraceStep = 0;
					pt_init_tracer_state();
				}
			}
			else {
				R[0] = pid;
				R[1] = 0;
			} /* parent: child pid */

			CC_C = 0;

			if (TraceSys)
				fprintf(stderr, " -> fork %s\n", pid == 0 ? "child" : "parent");

			return;
		}

		case 7: { /* old (4.1) wait(&status) -- blocking, any child */
			int st;
			pid_t pid;

			if (Gptrace) {
				int rp, rc = pt_wait(-1, &st, 0, &rp);

				if (rc == -1) {
					e = EINTR;
					break;
				}

				if (rc == -2) {
					e = ECHILD;
					break;
				}

				if (rc == 1) {
					R[0] = rp;
					R[1] = wait_status_42(st);
					CC_C = 0;
					return;
				}
			}

			pid = blk_waitpid(-1, &st, 0);

			if (pid < 0) {
				e = errno;
				break;
			}

			R[0] = pid;
			R[1] = wait_status_42(st);
			CC_C = 0;

			if (TraceSys)
				fprintf(stderr, " -> pid %d st %x\n", pid, R[1]);

			return;
		}

		case 84: { /* wait(&status) / wait3(&status, options, &rusage).  The 4.2/4.3
				* kernel distinguishes wait3 by all condition codes set on entry
				* (libc's `bispsw $0xf`): then options are in r0, &rusage in r1.
				*/
			int st, opts = 0;
			uint32_t rup = 0;
			pid_t pid;

			if (CC_N && CC_Z && CC_V && CC_C) {
				opts = (int)R[0] & (WNOHANG | WUNTRACED);
				rup = R[1];
			}

			if (Gptrace) {
				int rp, rc = pt_wait(-1, &st, opts, &rp);

				if (rc == -1) {
					e = EINTR;
					break;
				}

				if (rc == -2) {
					e = ECHILD;
					break;
				}

				if (rc == 1) {
					if (rup) {
						char z[72];

						memset(z, 0, sizeof z);
						guest_write(rup, z, sizeof z);
					}

					R[0] = rp;
					R[1] = (rp == 0) ? 0 : wait_status_42(st);
					CC_C = 0;
					return;
				}
			}

			pid = blk_waitpid(-1, &st, opts);

			if (pid < 0) {
				e = errno;
				break;
			}

			if (rup) {
				char z[72];

				memset(z, 0, sizeof z);
				guest_write(rup, z, sizeof z);
			} /* rusage: zeroed */

			R[0] = pid;
			R[1] = (pid == 0) ? 0 : wait_status_42(st);
			CC_C = 0; /* WNOHANG: pid 0 = none ready */

			if (TraceSys)
				fprintf(stderr, " -> pid %d st %x\n", pid, R[1]);

			return;
		}

		case 42: { /* pipe -> r0=readfd, r1=writefd */
			int fds[2];

			if (pipe(fds) < 0) {
				e = errno;
				break;
			}

			R[0] = fds[0];
			R[1] = fds[1];
			CC_C = 0;

			if (TraceSys)
				fprintf(stderr, " -> pipe %d,%d\n", fds[0], fds[1]);

			return;
		}

		case 11: /* exec(path, argv) -- envp inherited (kept as current) */
			e = do_execve(sysarg(argbase, 0), sysarg(argbase, 1), 0);

			if (e == 0)
				return; /* new image running */

			break;

		case 59: /* execve(path, argv, envp) */
			e = do_execve(sysarg(argbase, 0), sysarg(argbase, 1), sysarg(argbase, 2));

			if (e == 0)
				return;

			break;

		case 43: { /* times(buf) [V7..4.3]  /  getegid [NetBSD] */
			uint32_t buf;
			clock_t c;

			if (Knetbsd) {
				rv = Ggid;
				break;
			}

			buf = sysarg(argbase, 0);
			c = clock();
			w32(buf + 0, (uint32_t)c);
			w32(buf + 4, 0);
			w32(buf + 8, 0);
			w32(buf + 12, 0);
			rv = (long)time(0) * 60;
			break;
		}

		/* ---- 4.2BSD reliable-signal API (sigvec/sigblock/sigsetmask/sigreturn) */

		case 108: { /* sigvec(sig, vec, ovec): struct sigvec{sv_handler,sv_mask,sv_onstack} */
			int sig = sysarg(argbase, 0);
			uint32_t vec = sysarg(argbase, 1), ovec = sysarg(argbase, 2);

			if (sig < 1 || sig >= 32) {
				e = EINVAL;
				break;
			}

			if (ovec) {
				w32(ovec + 0, Gsig[sig]);
				w32(ovec + 4, Gsig_mask[sig]);
				w32(ovec + 8, Gsig_onstack[sig] ? 1 : 0);
			}

			if (vec) {
				uint32_t svf = r32(vec + 8);

				Gsig[sig] = r32(vec + 0);
				Gsig_mask[sig] = r32(vec + 4);
				Gsig_reliable[sig] = 1;
				Gsig_onstack[sig] = (svf & 0x0001);	  /* SV_ONSTACK */
				Gsig_flags[sig] = (svf & 0x0002) ? 0 : 2; /* SV_INTERRUPT off
									* = 4.2 default: restart
									*/
				sync_sigign(sig);
			}

			rv = 0;
			break;
		}

		case 109: { /* sigblock(mask) -> old mask */
			uint32_t old = Gsigmask;

			Gsigmask |= sysarg(argbase, 0);
			rv = old;
			sync_tty_sigs();
			break;
		}

		case 110: { /* sigsetmask(mask) -> old mask */
			uint32_t old = Gsigmask;

			Gsigmask = sysarg(argbase, 0);
			rv = old;
			SigRaised = 1; /* unblocking may make a pending signal deliverable */
			sync_tty_sigs();
			break;
		}

		case 103:
		case 139: { /* sigreturn(scp): 103 in 4.3, 139 in 4.2 (libc trampoline) */
			uint32_t scp = sysarg(argbase, 0);

			if (SigDepth <= 0) {
				e = EINVAL;
				break;
			}

			do_sigreturn(scp); /* context fully replaced -- no syscall_ret */

			if (TraceSys)
				fprintf(stderr, " -> sigreturn\n");

			return;
		}

		case 111: /* sigpause(mask): unblock per mask and wait for a signal.  The
			* pre-suspend mask is restored by the woken handler's return
			* (susp_restore), not here -- see sig_suspend().
			*/
			sig_suspend(sysarg(argbase, 0));
			SigRaised = 1;
			e = EINTR;
			break;

		case 112: { /* sigstack(ss, oss): struct sigstack{ char *ss_sp; int ss_onstack } */
			uint32_t ss = sysarg(argbase, 0), oss = sysarg(argbase, 1);

			if (oss) {
				w32(oss + 0, AltSp);
				w32(oss + 4, Gonstack ? 1 : 0);
			}

			if (ss) {
				/* 4.2BSD sigstack names the usable stack POINTER
				 * directly rather than a base and a size, so there
				 * is no size to record; a later __sigaltstack14
				 * query reports what this set, with size 0. */
				AltSp = AltBase = r32(ss + 0);
				AltSize = 0;
			}

			rv = 0;
			break;
		}

		/* ---- 4.2BSD stat family (new 64-byte struct stat) ---- */

