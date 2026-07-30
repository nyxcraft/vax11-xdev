/*
 * apsim_sys_ipc.inc -- 4.3 stat trio (38/40/62), ulimit/plock, and the System V IPC
 * multiplexors -- shmsys(52), msgsys(49), semsys(53) and their Ultrix aliases
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 38: { /* stat(path, buf) */
			struct stat st;
			char *p = hostpath(sysarg(argbase, 0));

			if (stat(p, &st) < 0)
				e = errno;
			else if (K44stat)
				put_guest_stat44(sysarg(argbase, 1), &st);
			else
				put_guest_stat42(sysarg(argbase, 1), &st);

			break;
		}

		case 40: { /* lstat(path, buf) */
			struct stat st;
			char *p = hostpath_nf(sysarg(argbase, 0));

			if (lstat(p, &st) < 0)
				e = errno;
			else if (K44stat)
				put_guest_stat44(sysarg(argbase, 1), &st);
			else
				put_guest_stat42(sysarg(argbase, 1), &st);

			break;
		}

		case 62: { /* fstat(fd,buf) [BSD]  /  fcntl(fd,cmd,arg) [System III] */
			struct stat st;

			if (Ksys3) {
				rv = fcntl(sysarg(argbase, 0), sysarg(argbase, 1), sysarg(argbase, 2));

				if (rv < 0)
					e = errno;

				break;
			}

			if (fstat(sysarg(argbase, 0), &st) < 0)
				e = errno;
			else if (K44stat)
				put_guest_stat44(sysarg(argbase, 1), &st);
			else
				put_guest_stat42(sysarg(argbase, 1), &st);

			break;
		}

		case 63: { /* ulimit(cmd, newlimit) -- System III user limits (BSD leaves 63 unused) */
			int cmd = (int)sysarg(argbase, 0);

			if (cmd == 1 || cmd == 2)
				rv = 0x7fffffff; /* max file size, 512-blocks */
			else if (cmd == 3)
				rv = 0x40000000; /* max break value */
			else if (cmd == 4)
				rv = 64; /* max open files */
			else
				e = EINVAL;

			break;
		}

		/* ---- System V IPC (VAX11_UNIVERSE=svr2): all reserved/nosys in BSD ---- */

		case 160: /* Ultrix plock(op) -- same call, its own number */
		case 45:  /* lock/plock(flag) -- lock process in memory (needs privilege) */
			if (code == 45 ? !Ksvr2 : !Kultrix) {
				e = code == 45 ? EINVAL : ENOSYS;
				break;
			}

			e = EPERM;
			break; /* faithful: unprivileged guest can't lock */

		case 159:      /* Ultrix shmsys(which, ...) -- same shape, own number */
		case 52: {     /* shmsys(id, ...) : calls[] = {shmat, shmctl, shmdt, shmget}
				*
				* The one DEC did NOT break out: Ultrix keeps the shared
				* memory calls multiplexed exactly as System V R2 does and
				* merely moves the entry point to 159, so unlike msgsys
				* and semsys above there is no argument shift -- only a
				* second number reaching the same body.
				*/
			int id;

			/* Under K44 the only way to reach 52 is the remap from
			 * 4.4-Lite1's shmsys(171); Lite1 multiplexes it exactly
			 * as SVR2 does, so the same body serves both. */
			if (code == 52 ? (!Ksvr2 && !K44 && !Knet2) : !Kultrix) {
				e = code == 52 ? EINVAL : ENOSYS;
				break;
			}

			id = (int)sysarg(argbase, 0);

			if (id == 3) { /* shmget(key, size, shmflg) */
				rv = shmget((key_t)sysarg(argbase, 1), (size_t)sysarg(argbase, 2), (int)sysarg(argbase, 3));

				if (rv < 0)
					e = errno;

				break;
			}

			if (id == 0) { /* shmat(shmid, addr, shmflg) -> attach address */
				int sid = (int)sysarg(argbase, 1);
				uint32_t addr = sysarg(argbase, 2);
				int fl = (int)sysarg(argbase, 3);
				struct shmid_ds hs;
				void *hp;
				uint32_t npg, k, gva;
				int slot;

				if (shmctl(sid, IPC_STAT, &hs) < 0) {
					e = errno;
					break;
				}

				npg = ((uint32_t)hs.shm_segsz + PGMASK) >> PGBITS;

				if (!npg)
					npg = 1;

				for (slot = 0; slot < SHMATT_MAX && Shmatt[slot].host; slot++)
					;

				if (slot == SHMATT_MAX) {
					e = EMFILE;
					break;
				}

				if (addr) {
					if (fl & 020000)
						addr &= ~PGMASK; /* SHM_RND */
					else if (addr & PGMASK) {
						e = EINVAL;
						break;
					}

					gva = addr;
				}
				else {
					gva = Shm_next;
					Shm_next += (npg << PGBITS) + PGSZ;
				}

				for (k = 0; k < npg; k++) /* refuse overlap with a live attachment */

					if (shm_att_of(gva + (k << PGBITS)) >= 0)
						break;

				if (k < npg) {
					e = EINVAL;
					break;
				}

				/* Always attach the HOST side read-write: apsim has no per-page
				* protection, and a host-RO page would turn a guest store into a
				* host SIGSEGV.  SHM_RDONLY thus reads correctly but does not
				* trap guest writes -- same class of fiction as mprotect.
				*/
				hp = shmat(sid, 0, 0);

				if (hp == (void *)-1) {
					e = errno;
					break;
				}

				for (k = 0; k < npg; k++)
					set_page(gva + (k << PGBITS), (unsigned char *)hp + (k << PGBITS));

				Shmatt[slot].gva = gva;
				Shmatt[slot].npg = npg;
				Shmatt[slot].host = (unsigned char *)hp;
				Shmatt[slot].id = sid;
				rv = gva;
				break;
			}

			if (id == 2) { /* shmdt(addr) */
				uint32_t addr = sysarg(argbase, 1);
				int a = shm_att_of(addr);
				uint32_t k;

				if (a < 0 || Shmatt[a].gva != addr) {
					e = EINVAL;
					break;
				}

				for (k = 0; k < Shmatt[a].npg; k++)
					set_page(Shmatt[a].gva + (k << PGBITS), 0);

				shmdt(Shmatt[a].host);
				Shmatt[a].host = 0;
				rv = 0;
				break;
			}

			if (id == 1) { /* shmctl(shmid, cmd, buf) */
				int sid = (int)sysarg(argbase, 1), cmd = (int)sysarg(argbase, 2);
				uint32_t bp = sysarg(argbase, 3);
				struct shmid_ds hs;

				if (cmd == 2) { /* IPC_STAT */
					if (shmctl(sid, IPC_STAT, &hs) < 0) {
						e = errno;
						break;
					}

					if (bp)
						shmid_h2g(bp, &hs);

					rv = 0;
					break;
				}

				if (cmd == 1) { /* IPC_SET */
					if (shmctl(sid, IPC_STAT, &hs) < 0) {
						e = errno;
						break;
					} /* seed */

					if (bp)
						ipcperm_g2h(bp + 0, &hs.shm_perm);

					if (shmctl(sid, IPC_SET, &hs) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 0) { /* IPC_RMID */
					if (shmctl(sid, IPC_RMID, 0) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 3 || cmd == 4) {
					rv = 0;
					break;
				} /* SHM_LOCK/UNLOCK */

				e = EINVAL;
				break;
			}

			e = EINVAL;
			break;
		}

		case 151:      /* Ultrix msgctl(msqid, cmd, buf)                  */
		case 152:      /* Ultrix msgget(key, msgflg)                      */
		case 153:      /* Ultrix msgrcv(msqid, msgp, msgsz, msgtyp, flag) */
		case 154:      /* Ultrix msgsnd(msqid, msgp, msgsz, msgflg)       */
		case 49: {     /* msgsys(id, ...) : calls[] = {msgget, msgctl, msgrcv, msgsnd}
				*
				* Two doors into one room.  System V R2 multiplexes the
				* message calls through msgsys with a leading selector;
				* Ultrix, from 1.2 on, gives each its own number and no
				* selector.  Same arguments otherwise, one slot earlier,
				* so `as' shifts them and the selector is supplied here
				* rather than read from the frame.
				*/
			int id, as = 0;

			if (code == 49) {
				if (!Ksvr2) {
					e = EINVAL;
					break;
				}

				id = (int)sysarg(argbase, 0);
			}
			else {
				if (!Kultrix) {
					e = ENOSYS;
					break;
				}

				id = code == 152 ? 0 : code == 151 ? 1 : code == 153 ? 2 : 3;
				as = -1;
			}

			if (id == 0) { /* msgget(key, msgflg) */
				rv = msgget((key_t)sysarg(argbase, as + 1), (int)sysarg(argbase, as + 2));

				if (rv < 0)
					e = errno;

				break;
			}

			if (id == 3) { /* msgsnd(msqid, msgp, msgsz, msgflg) */
				int qid = (int)sysarg(argbase, as + 1);
				uint32_t mp = sysarg(argbase, as + 2);
				long sz = (int32_t)sysarg(argbase, as + 3);
				int fl = (int)sysarg(argbase, as + 4);
				char *hb;

				if (sz < 0) {
					e = EINVAL;
					break;
				}

				hb = gbuf(sizeof(long) + (size_t)sz);

				if (!hb) {
					e = EINVAL; /* guest msg size too large */
					break;
				}

				*(long *)hb = (int32_t)r32(mp); /* mtype (guest 4-byte long) */

				if (sz)
					guest_read(mp + 4, hb + sizeof(long), sz);

				gil_block_enter();

				if (msgsnd(qid, hb, sz, fl) < 0)
					e = errno;
				else
					rv = 0;

				gil_block_leave();
				free(hb);
				break;
			}

			if (id == 2) { /* msgrcv(msqid, msgp, msgsz, msgtyp, msgflg) */
				int qid = (int)sysarg(argbase, as + 1);
				uint32_t mp = sysarg(argbase, as + 2);
				long sz = (int32_t)sysarg(argbase, as + 3), typ = (int32_t)sysarg(argbase, as + 4);
				int fl = (int)sysarg(argbase, as + 5);
				char *hb;
				long n;

				if (sz < 0) {
					e = EINVAL;
					break;
				}

				hb = gbuf(sizeof(long) + (size_t)sz);

				if (!hb) {
					e = EINVAL; /* guest msg size too large */
					break;
				}

				gil_block_enter();
				n = msgrcv(qid, hb, sz, typ, fl);

				if (n < 0)
					e = errno;

				gil_block_leave();

				if (n < 0) {
					free(hb);
					break;
				}

				w32(mp, (uint32_t) * (long *)hb); /* mtype back into guest */

				if (n)
					guest_write(mp + 4, hb + sizeof(long), n);

				rv = n;
				free(hb);
				break;
			}

			if (id == 1) { /* msgctl(msqid, cmd, buf) */
				int qid = (int)sysarg(argbase, as + 1), cmd = (int)sysarg(argbase, as + 2);
				uint32_t bp = sysarg(argbase, as + 3);
				struct msqid_ds m;

				if (cmd == 2) { /* IPC_STAT */
					if (msgctl(qid, IPC_STAT, &m) < 0) {
						e = errno;
						break;
					}

					if (bp)
						msqid_h2g(bp, &m);

					rv = 0;
					break;
				}

				if (cmd == 1) { /* IPC_SET */
					if (msgctl(qid, IPC_STAT, &m) < 0) {
						e = errno;
						break;
					} /* seed */

					if (bp)
						msqid_g2h(bp, &m);

					if (msgctl(qid, IPC_SET, &m) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 0) { /* IPC_RMID */
					if (msgctl(qid, IPC_RMID, 0) < 0)
						e = errno;
					else
						rv = 0;

					break;
				}

				e = EINVAL;
				break;
			}

			e = EINVAL;
			break;
		}

		case 155:      /* Ultrix semctl(semid, semnum, cmd, arg) */
		case 156:      /* Ultrix semget(key, nsems, semflg)      */
		case 157:      /* Ultrix semop(semid, sops, nsops)       */
		case 53: {     /* semsys(id, ...) : calls[] = {semctl, semget, semop}
				* Multiplexed for SVR2, one number each for Ultrix -- see
				* the msgsys case above for what `as' is doing.
				*/
			int id, as = 0;

			if (code == 53) {
				if (!Ksvr2) {
					e = EINVAL;
					break;
				}

				id = (int)sysarg(argbase, 0);
			}
			else {
				if (!Kultrix) {
					e = ENOSYS;
					break;
				}

				id = code == 155 ? 0 : code == 156 ? 1 : 2;
				as = -1;
			}


			if (id == 1) { /* semget(key, nsems, semflg) */
				rv = semget((key_t)sysarg(argbase, as + 1), (int)sysarg(argbase, as + 2), (int)sysarg(argbase, as + 3));

				if (rv < 0)
					e = errno;

				break;
			}

			if (id == 2) { /* semop(semid, sops, nsops) */
				int sid = (int)sysarg(argbase, as + 1);
				uint32_t sp = sysarg(argbase, as + 2);

				unsigned n = sysarg(argbase, as + 3), i;
				struct sembuf *hb;

				if (n == 0) {
					rv = 0;
					break;
				}

				hb = gbuf_n(n, sizeof *hb); /* guest sembuf = 6 bytes each */

				if (!hb) {
					e = EINVAL; /* guest op count too large */
					break;
				}

				for (i = 0; i < n; i++) {
					hb[i].sem_num = r16(sp + i * 6 + 0);
					hb[i].sem_op = (int16_t)r16(sp + i * 6 + 2);
					hb[i].sem_flg = (int16_t)r16(sp + i * 6 + 4);
				}

				gil_block_enter(); /* semop can block on the semaphore */
				if (semop(sid, hb, n) < 0)
					e = errno;
				else
					rv = 0;

				gil_block_leave();
				free(hb);
				break;
			}

			if (id == 0) { /* semctl(semid, semnum, cmd, arg) */
				int sid = (int)sysarg(argbase, as + 1), num = (int)sysarg(argbase, as + 2);
				int cmd = (int)sysarg(argbase, as + 3);
				uint32_t arg = sysarg(argbase, as + 4);
				int hc = semcmd_g2h(cmd);
				union semun_h su;
				struct semid_ds sd;

				su.val = 0;

				if (hc < 0) {
					e = EINVAL;
					break;
				}

				if (cmd == 2) { /* IPC_STAT */
					su.buf = &sd;

					if (semctl(sid, 0, IPC_STAT, su) < 0) {
						e = errno;
						break;
					}

					if (arg)
						semid_h2g(arg, &sd);

					rv = 0;
					break;
				}

				if (cmd == 1) { /* IPC_SET */
					su.buf = &sd;

					if (semctl(sid, 0, IPC_STAT, su) < 0) {
						e = errno;
						break;
					}

					if (arg) {
						ipcperm_g2h(arg + 0, &sd.sem_perm);
					}

					if (semctl(sid, 0, IPC_SET, su) < 0) {
						e = errno;
						break;
					}

					rv = 0;
					break;
				}

				if (cmd == 0) { /* IPC_RMID */
					if (semctl(sid, 0, IPC_RMID, su) < 0)
						e = errno;
					else
						rv = 0;

					break;
				}

				if (cmd == 8) { /* SETVAL: arg = int value */
					su.val = (int)arg;

					if (semctl(sid, num, SETVAL, su) < 0)
						e = errno;
					else
						rv = 0;

					break;
				}

				if (cmd == 6 || cmd == 9) { /* GETALL / SETALL: arg -> ushort[nsems] */
					unsigned short *arr;
					int ns, k;

					su.buf = &sd;

					if (semctl(sid, 0, IPC_STAT, su) < 0) {
						e = errno;
						break;
					}

					ns = (int)sd.sem_nsems;
					arr = gbuf_n(ns ? ns : 1, sizeof(short));

					if (!arr) {
						e = ENOMEM;
						break;
					}

					if (cmd == 9) {
						for (k = 0; k < ns; k++)
							arr[k] = r16(arg + k * 2);
					}

					su.array = arr;

					if (semctl(sid, 0, hc, su) < 0) {
						e = errno;
						free(arr);
						break;
					}

					if (cmd == 6) {
						for (k = 0; k < ns; k++)
							w16(arg + k * 2, arr[k]);
					}

					free(arr);
					rv = 0;
					break;
				}

				int r = semctl(sid, num, hc, su); /* GETVAL/GETPID/GETNCNT/GETZCNT */

				if (r < 0)
					e = errno;
				else
					rv = r;

				break;
			}

			e = EINVAL;
			break;
		}

		/* ---- BSD sockets (opt-in via APSIM_NET; AF_UNIX + AF_INET) ---- */

