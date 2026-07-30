/*
 * apsim_sys_vm.inc -- Virtual memory and kernel introspection: mmap/vadvise/munmap/
 * mprotect/madvise/minherit, __sysctl, and ptrace
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 197: { /* mmap(addr,len,prot,flags,fd,pad,off_t pos) -- NetBSD 6-arg+pad */
			uint32_t addr = sysarg(argbase, 0), len = sysarg(argbase, 1);
			int flags = (int)sysarg(argbase, 3), fd = (int)sysarg(argbase, 4);

			uint32_t alog = Knetbsd ? ((uint32_t)flags >> 24) & 0xff : 0; /* NetBSD MAP_ALIGNED(n): align to 1<<n.
									* jemalloc requires chunk-aligned chunks and computes
									* every pointer->metadata lookup by masking with the
									* chunk alignment -- ignoring this corrupts the heap.
									*/

			if (!Kvm) { /* addr,len,prot,flags,fd + padded quad offset; the
				     * pre-4.4 eras have no mmap.  MAP_ANON 0x1000, MAP_FIXED
				     * 0x10 across 4.4/Net2/NetBSD/OpenBSD. */
				e = EINVAL;
				break;
			}

			len = (len + PGMASK) & ~PGMASK;

			if (alog) {
				uint32_t align;

				if (alog < PGBITS)
					alog = PGBITS;

				if (alog > 28) {
					e = ENOMEM;
					break;
				} /* >256MB alignment: refuse */

				align = 1u << alog;
				NB_mmap_next = (NB_mmap_next + align - 1) & ~(align - 1);

				if (Dbg)
					fprintf(stderr, "{mmap MAP_ALIGNED(%u) -> 0x%08x}\n", alog, NB_mmap_next);
			}

			/* Address selection and content population are independent:
			* MAP_FIXED picks the caller's address but the file (or the
			* zero-fill for MAP_ANON) must still land there -- ld.elf_so
			* maps every library's data segment MAP_FIXED inside the range
			* it reserved, and the old "honor the address, load nothing"
			* handed rtld an image whose data segment read as zeros.
			*/

			if (flags & 0x10)
				rv = addr; /* MAP_FIXED */
			else {
				rv = NB_mmap_next;
				NB_mmap_next += len;
			}

			clear_pages(rv, len); /* discard any stale private pages in the range:
					       * a fresh mapping is a no-op (never touched), a
					       * MAP_FIXED remap or an rtld bss overlay on a file
					       * map's tail drops whatever was there.  The range
					       * now reads as zero until the guest writes it. */

			if (flags & 0x1000) {
				/* MAP_ANON: nothing more -- the cleared range already reads as
				 * zero and stores allocate on demand, so an anonymous mapping
				 * costs no host memory until the guest actually touches it. */
			}
			else if (fd >= 0) { /* file-backed: copy the content in, one bounded
						* chunk at a time.  The temp buffer is capped at
						* GIOMAX rather than malloc'd at the full mapping
						* size, so a huge len can't demand a multi-gigabyte
						* host alloc (which would also NULL-deref pread on
						* failure).  The tail past the file content stays
						* cleared, i.e. reads as zero.
						*/
				off_t pos;
				unsigned char *tmp;
				long got;
				uint32_t o, n;
				size_t chunk = len > GIOMAX ? GIOMAX : (len ? len : 1);

				pos = (off_t)sysarg(argbase, 6) | ((off_t)sysarg(argbase, 7) << 32);
				tmp = gbuf(chunk);

				if (!tmp) {
					e = ENOMEM;
					break;
				}

				for (o = 0; o < len; o += (uint32_t)got) {
					n = len - o > chunk ? (uint32_t)chunk : len - o;
					gil_block_enter(); /* file read can block; guest_write below needs the GIL */
					got = pread(fd, tmp, n, pos + o);

					if (got < 0)
						e = errno;

					gil_block_leave();

					if (got < 0)
						break;

					if (got == 0) /* EOF: the rest stays cleared (zero) */
						break;

					guest_write(rv + o, (char *)tmp, got);
				}

				free(tmp);

				if (e)
					break;
			}
			else
				e = EINVAL;

			break;
		}

		case 72: /* vadvise(param) -- 4.2BSD's paging hint, which 4.3 already
			  * called "old" and every later header still marks as such.
			  * Accepted and ignored, and that is not a stub: the call is
			  * ADVICE about reference patterns, free for a kernel to
			  * disregard, and apsim has no page replacement to advise.
			  * The one caller in the corpus is fp(1), the FP interpreter,
			  * on Ultrix 1.0 -- the sole miss across its 217 binaries.
			  *
			  * Not gated on Kultrix: 72 is generic 4.2BSD, not a DEC
			  * addition.  Gated away from the AT&T personalities, whose
			  * numbering has no relationship to this one -- the same
			  * reason 73/74/75 below are gated.
			  */
			if (Ksys3 || Ksvr2) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 73: { /* munmap(addr, len) -- release the private pages in the range */
			uint32_t addr = sysarg(argbase, 0), len = sysarg(argbase, 1);

			if (!Kvm) {
				e = EINVAL;
				break;
			}

			clear_pages(addr, (len + PGMASK) & ~PGMASK);
			rv = 0;
			break;
		}

		case 74: /* mprotect -- accept (no per-page protection emulated) */
			if (!Kvm) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 75: /* madvise -- accept */
			if (!Kvm) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 273: /* minherit -- accept */
			if (!Knetbsd) {
				e = EINVAL;
				break;
			}

			rv = 0;
			break;

		case 202: { /* __sysctl(name,namelen,old,oldlenp,new,newlen) */
			uint32_t namep = sysarg(argbase, 0), nlen = sysarg(argbase, 1);
			uint32_t oldp = sysarg(argbase, 2), oldlenp = sysarg(argbase, 3);
			uint32_t top, sub, want, i;
			static uint32_t sctl_seed = 0x2545f491u;

			/* 4.4BSD (K44) also uses __sysctl for getpagesize()/gethostname()
			 * etc. via direct MIBs (CTL_HW.HW_PAGESIZE, ...) -- the same nodes
			 * this handler answers.  Without this, 4.4's phkmalloc spins on a
			 * failed getpagesize().  (K44 issues plain MIBs, never NetBSD's
			 * CTL_QUERY sysctlnode walk, so that path stays NetBSD-only.) */
			if (!Kvm) {
				e = EINVAL;
				break;
			}

			top = nlen >= 1 ? r32(namep) : 0;
			sub = nlen >= 2 ? r32(namep + 4) : 0;
			want = oldlenp ? r32(oldlenp) : 0;

			/* CTL_QUERY (-2) as the LAST path element enumerates that node's
			 * children -- how sysctlbyname() resolves a name to a MIB. */
			if (nlen >= 1 && nlen <= 2 && (int32_t)r32(namep + (nlen - 1) * 4) == -2) {
				int par = nlen == 1 ? 0 : (int)top; /* {-2} = root, {N,-2} = node N */
				uint32_t need = 0, off = 0;
				size_t j, qq;

				for (j = 0; j < sizeof Sysctl_tab / sizeof Sysctl_tab[0]; j++)
					if (Sysctl_tab[j].parent == par)
						need += SC_NODESZ;

				if (oldp && want >= need)
					for (j = 0; j < sizeof Sysctl_tab / sizeof Sysctl_tab[0]; j++)
						if (Sysctl_tab[j].parent == par) {
							int kids = 0;

							if (Sysctl_tab[j].type == SC_NODE)
								for (qq = 0; qq < sizeof Sysctl_tab / sizeof Sysctl_tab[0]; qq++)
									if (Sysctl_tab[qq].parent == Sysctl_tab[j].num)
										kids++;

							sysctl_put_node(oldp + off, &Sysctl_tab[j], kids);
							off += SC_NODESZ;
						}

				if (oldlenp)
					w32(oldlenp, need);

				if (oldp && want < need) {
					e = ENOMEM; /* the caller sizes its buffer from *oldlenp */
					break;
				}

				rv = 0;
				break;
			}

			if (top == 1 && (sub == 81 || (Kopenbsd && sub == 37))) { /* CTL_KERN.KERN_ARND -> random bytes (stack guard); OpenBSD numbers it 37 */
				for (i = 0; oldp && i < want; i++) {
					sctl_seed = sctl_seed * 1103515245u + 12345u;
					wb(oldp + i, (sctl_seed >> 16) & 0xff);
				}

				if (oldlenp)
					w32(oldlenp, want);

				rv = 0;
				break;
			}

			/* CTL_HW.HW_PHYSMEM/USERMEM (5/6, int) and their 64-bit forms
			 * (13/14, quad).  apsim has no memory of its own to report, so it
			 * states a plausible fixed size for a large VAX; the value is
			 * cosmetic (ps computes %MEM from it).  It matters that SOMETHING
			 * is reported: unknown sysctl nodes below succeed with an empty
			 * result, so ps read total memory as 0 and divided by it -- which
			 * silently produced nonsense until the floating divide-by-zero
			 * became the fault the architecture requires. */
			if (top == 6 && (sub == 5 || sub == 6)) {
				if (oldp && want >= 4)
					w32(oldp, 64u * 1024 * 1024);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && (sub == 13 || sub == 14 || (Kopenbsd && sub == 19))) { /* ..._PHYSMEM64/USERMEM64; OpenBSD HW_PHYSMEM64 = 19 */
				if (oldp && want >= 8) {
					w32(oldp, 64u * 1024 * 1024);
					w32(oldp + 4, 0);
				}

				if (oldlenp)
					w32(oldlenp, 8);

				rv = 0;
				break;
			}

			if (top == 6 && sub == 4) { /* CTL_HW.HW_BYTEORDER -- VAX is little-endian */
				if (oldp && want >= 4)
					w32(oldp, 1234);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && sub == 11) { /* CTL_HW.HW_ALIGNBYTES (VAX: longword) */
				if (oldp && want >= 4)
					w32(oldp, 3);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			/* Nodes apsim has genuinely NO data for.  An empty result is what
			 * a machine with no disks and no tty accounting reports, and it
			 * is what vmstat renders as "no drives attached" -- so answer
			 * them explicitly rather than letting them fall through to the
			 * unknown-node path, which cannot tell "nothing to report" from
			 * "not implemented".
			 *   6.9  HW_IOSTATS   -- no disks
			 *   1.59 KERN_TKSTAT  -- no tty character counters
			 *   2.1  VM_METER     -- legacy vmmeter
			 */
			if ((top == 6 && sub == 9) || (top == 1 && sub == 59) ||
			    (top == 2 && sub == 1)) {
				if (oldlenp)
					w32(oldlenp, 0);

				rv = 0;
				break;
			}

			/* CTL_KERN.KERN_CLOCKRATE (12) -- struct clockinfo {hz, tick,
			 * tickadj, stathz, profhz}.  Programs DIVIDE by hz (and by tick)
			 * to turn ticks into time, so an unimplemented node handed them a
			 * zero divisor: the same shape as the KERN_FSCALE bug in ps.  100
			 * Hz is what NetBSD/vax runs at. */
			if (top == 1 && sub == 12) {
				if (oldp && want >= 20) {
					w32(oldp + 0, 100);   /* hz      */
					w32(oldp + 4, 10000); /* tick = 1e6/hz */
					w32(oldp + 8, 40);    /* tickadj */
					w32(oldp + 12, 100);  /* stathz  */
					w32(oldp + 16, 100);  /* profhz  */
				}

				if (oldlenp)
					w32(oldlenp, 20);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 18) { /* KERN_NGROUPS */
				if (oldp && want >= 4)
					w32(oldp, 16);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 22) { /* KERN_DOMAINNAME (unset) */
				if (oldp && want >= 1)
					wb(oldp, 0);

				if (oldlenp)
					w32(oldlenp, 1);

				rv = 0;
				break;
			}

			/* CTL_KERN.KERN_CP_TIME (51) -- five uint64 tick counters
			 * (user, nice, sys, intr, idle).  Consumers sample twice and
			 * divide by the DELTA, so a constant (or zero) reply is a
			 * divide-by-zero waiting to happen; derive it from the monotonic
			 * clock and this process's own CPU time so it always advances. */
			if (top == 1 && sub == 51) {
				struct timespec mts;
				struct rusage ru;
				uint64_t total, user = 0, sys2 = 0, idle;

				clock_gettime(CLOCK_MONOTONIC, &mts);
				total = (uint64_t)mts.tv_sec * 100 + (uint64_t)mts.tv_nsec / 10000000;

				if (getrusage(RUSAGE_SELF, &ru) == 0) {
					user = (uint64_t)ru.ru_utime.tv_sec * 100 + (uint64_t)ru.ru_utime.tv_usec / 10000;
					sys2 = (uint64_t)ru.ru_stime.tv_sec * 100 + (uint64_t)ru.ru_stime.tv_usec / 10000;
				}

				idle = total > user + sys2 ? total - (user + sys2) : 0;

				if (oldp && want >= 40) {
					int k;
					uint64_t cp[5];

					cp[0] = user;
					cp[1] = 0;
					cp[2] = sys2;
					cp[3] = 0;
					cp[4] = idle;

					for (k = 0; k < 5; k++) {
						w32(oldp + k * 8, (uint32_t)cp[k]);
						w32(oldp + k * 8 + 4, (uint32_t)(cp[k] >> 32));
					}
				}

				if (oldlenp)
					w32(oldlenp, 40);

				rv = 0;
				break;
			}

			/* CTL_VM.VM_LOADAVG (2.2) -- struct loadavg {fixpt_t ldavg[3];
			 * long fscale}.  The struct carries its OWN divisor, so an empty
			 * reply gives fscale 0 and every consumer (w, uptime, top) divides
			 * by it.  Report the host's real load in NetBSD's FSCALE units. */
			if (top == 2 && sub == 2) {
				double lav[3] = {0, 0, 0};
				int k;

				(void)getloadavg(lav, 3);

				if (oldp && want >= 16) {
					for (k = 0; k < 3; k++)
						w32(oldp + k * 4, (uint32_t)(lav[k] * 2048.0));

					w32(oldp + 12, 2048); /* fscale */
				}

				if (oldlenp)
					w32(oldlenp, 16);

				rv = 0;
				break;
			}

			/* CTL_VM.VM_UVMEXP2 (2.5) -- struct uvmexp_sysctl, 89 int64
			 * fields.  ps and top take page counts from here; npages of zero
			 * is another silent divisor. */
			if (top == 2 && sub == 5) {
				uint32_t need = 89 * 8, k;
				uint64_t npages = (64u * 1024 * 1024) / PGSZ;

				if (oldp && want >= need) {
					for (k = 0; k < need; k += 4)
						w32(oldp + k, 0);

					w32(oldp + 0, PGSZ);	   /* pagesize  */
					w32(oldp + 8, PGSZ - 1);   /* pagemask  */
					w32(oldp + 16, PGBITS);	   /* pageshift */
					w32(oldp + 24, (uint32_t)npages);     /* npages */
					w32(oldp + 32, (uint32_t)(npages / 2)); /* free */
				}

				if (oldlenp)
					w32(oldlenp, need);

				rv = 0;
				break;
			}

			if (top == 2 && (sub == 9 || sub == 10)) { /* VM_MAXSLP / VM_USPACE */
				if (oldp && want >= 4)
					w32(oldp, sub == 9 ? 20 : 8192);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			/* CTL_KERN.KERN_FSCALE (49) and KERN_CCPU (50): the fixed-point
			 * scale and load-decay constants.  ps divides p_pctcpu by fscale
			 * to get a percentage -- with the node unimplemented it read zero
			 * and divided by it, which produced silent nonsense until the
			 * floating divide-by-zero became the fault the VAX requires.
			 * NetBSD's values: FSCALE = 1<<FSHIFT = 2048, and ccpu is
			 * exp(-1/20) in that scale = 0.95122942 * 2048 = 1948. */
			if (top == 1 && (sub == 49 || sub == 50 ||
			    (Kopenbsd && (sub == 45 || sub == 46)))) {
				/* OpenBSD numbers these FSCALE 46 / CCPU 45 */
				int fscale = (sub == 49 || sub == 46);

				if (oldp && want >= 4)
					w32(oldp, fscale ? 2048 : 1948);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && sub == 7) { /* CTL_HW.HW_PAGESIZE */
				if (oldp && want >= 4)
					w32(oldp, PGSZ);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 6 && (sub == 3 || sub == 16)) { /* CTL_HW.HW_NCPU / HW_NCPUONLINE:
									* exactly one CPU everywhere, so libc's
									* hardware_concurrency() is 1 and thread pools
									* (gdb's DWARF workers) don't fan out
									*/

				if (oldp && want >= 4)
					w32(oldp, 1);

				if (oldlenp)
					w32(oldlenp, 4);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 47) { /* KERN_PROC2: {op, arg, elemsz, count} */
				uint32_t op = nlen >= 3 ? r32(namep + 8) : 0;
				uint32_t arg = nlen >= 4 ? r32(namep + 12) : 0;
				uint32_t esz = nlen >= 5 ? r32(namep + 16) : KP2_SZ;
				uint32_t cnt = nlen >= 6 ? r32(namep + 20) : ~0u;

				static struct hostproc hp[128];
				int n, k, m = 0;

				if (esz == 0 || esz > 4096) {
					e = EINVAL;
					break;
				}

				n = hostproc_scan(hp, 128);

				for (k = 0; k < n; k++) {
					struct hostproc *h = &hp[k];
					int keep = 1;

					switch (op) {
						case 1:
							keep = ((uint32_t)h->pid == arg);
							break; /* PID */
						case 2:
							keep = ((uint32_t)h->pgrp == arg);
							break; /* PGRP */
						case 3:
							keep = ((uint32_t)h->sess == arg);
							break; /* SESSION */
						case 4:
							keep = (arg == 0xffffffffu) ? (h->tty == 0) /* TTY; NODEV */
											: ((uint32_t)h->tty == arg);
							break;
						case 5:
						case 6:
							keep = (arg == (uint32_t)Guid);
							break; /* UID/RUID */
						default:
							break; /* ALL */
					}

					if (!keep)
						continue;

					if (oldp && (uint32_t)(m + 1) * esz <= want && (!cnt || (uint32_t)m < cnt))
						kp2_fill(oldp + (uint32_t)m * esz, h, esz);

					m++;
				}

				if (oldp && cnt && (uint32_t)m > cnt)
					m = cnt;

				/* the count limit caps the copy-out only; the
				* SIZING call (kvm_getproc2 passes count 0 with
				* a null buffer) must still report everything
				*/

				if (oldlenp)
					w32(oldlenp, (uint32_t)m * esz + (oldp ? 0 : esz));

				/* sizing call: pad by one entry, as the kernel
				* does, so ps's buffer absorbs new arrivals
				*/

				rv = 0;
				break;
			}

			if (top == 1 && sub == 66) { /* KERN_PROC (OpenBSD): {op, arg, elemsz, count}
							* -- the older struct kinfo_proc (608B); NetBSD
							* uses KERN_PROC2(47) instead, so gate to OpenBSD
							* and reply empty elsewhere.
							*/
				uint32_t op = nlen >= 3 ? r32(namep + 8) : 0;
				uint32_t arg = nlen >= 4 ? r32(namep + 12) : 0;
				uint32_t esz = nlen >= 5 ? r32(namep + 16) : KP_OBSD_SZ;
				uint32_t cnt = nlen >= 6 ? r32(namep + 20) : ~0u;
				static struct hostproc hp[128];
				int n, k, m = 0;

				if (!Kopenbsd) {
					if (oldlenp)
						w32(oldlenp, 0);

					rv = 0;
					break;
				}

				if (esz == 0 || esz > 4096) {
					e = EINVAL;
					break;
				}

				n = hostproc_scan(hp, 128);

				for (k = 0; k < n; k++) {
					struct hostproc *h = &hp[k];
					int keep = 1;

					switch (op) {
						case 1:
							keep = ((uint32_t)h->pid == arg);
							break; /* PID */
						case 2:
							keep = ((uint32_t)h->pgrp == arg);
							break; /* PGRP */
						case 3:
							keep = ((uint32_t)h->sess == arg);
							break; /* SESSION */
						case 4:
							keep = (arg == 0xffffffffu) ? (h->tty == 0)
											: ((uint32_t)h->tty == arg);
							break; /* TTY; NODEV */
						case 5:
						case 6:
							keep = (arg == (uint32_t)Guid);
							break; /* UID/RUID */
						default:
							break; /* ALL / KTHREAD */
					}

					if (!keep)
						continue;

					if (oldp && (uint32_t)(m + 1) * esz <= want && (!cnt || (uint32_t)m < cnt))
						kp_fill_obsd(oldp + (uint32_t)m * esz, h, esz);

					m++;
				}

				if (oldp && cnt && (uint32_t)m > cnt)
					m = cnt;

				/* sizing call (NULL buffer) reports one extra entry's
				 * worth, as the kernel pads for late arrivals */
				if (oldlenp)
					w32(oldlenp, (uint32_t)m * esz + (oldp ? 0 : esz));

				rv = 0;
				break;
			}

			if (top == 1 && sub == 64) { /* KERN_LWP: {pid, elemsz, count} -- one LWP
							* per process in apsim; ps cross-checks these
							* against KERN_PROC2 and rejects a process
							* whose LWP list is missing or inconsistent
							*/
				int32_t qpid = nlen >= 3 ? (int32_t)r32(namep + 8) : -1;
				uint32_t esz = nlen >= 4 ? r32(namep + 12) : 128;
				static struct hostproc hp[128];
				int n, k, m = 0;
				static char zl[128];

				if (esz == 0 || esz > 4096) {
					e = EINVAL;
					break;
				}

				n = hostproc_scan(hp, 128);

				for (k = 0; k < n; k++) {
					struct hostproc *h = &hp[k];
					unsigned char st;
					uint32_t cl, o;

					if (qpid > 0 && h->pid != qpid)
						continue;

					if (oldp && (uint32_t)(m + 1) * esz <= want) {
						uint32_t gl = oldp + (uint32_t)m * esz;

						for (o = 0; o < esz; o += sizeof zl)
							guest_write(gl + o, zl, esz - o < sizeof zl ? esz - o : sizeof zl);

						switch (h->st) {
							case 'R':
								st = 7;
								break;
							case 'T':
							case 't':
								st = 4;
								break;
							case 'Z':
								st = 5;
								break;
							default:
								st = 3;
								break;
						}

						if (32 + 4 <= esz)
							w32(gl + 32, 1); /* l_lid */

						if (36 + 4 <= esz)
							w32(gl + 36, 0x80); /* l_flag: L_SINTR */

						if (58 < esz)
							wb(gl + 58, st); /* l_stat */

						if (64 + 5 <= esz && st == 3)
							guest_write(gl + 64, "wait", 5); /* l_wmesg */

						if (104 + 4 <= esz)
							w32(gl + 104, (uint32_t)h->pid);

						cl = (uint32_t)strlen(h->comm);

						if (cl > 19)
							cl = 19;

						if (108 + cl <= esz)
							guest_write(gl + 108, h->comm, cl);
					}

					m++;
				}

				if (oldlenp)
					w32(oldlenp, (uint32_t)m * esz + (oldp ? 0 : esz));

				rv = 0;
				break;
			}

			if (top == 1 && sub == 48) { /* KERN_PROC_ARGS: {pid, op} */
				int32_t qpid = nlen >= 3 ? (int32_t)r32(namep + 8) : -1;
				uint32_t op = nlen >= 4 ? r32(namep + 12) : 1;
				char cm[64];
				FILE *cf;
				uint32_t l;

				if (qpid < 0)
					qpid = getpid();

				snprintf(cm, sizeof cm, "/proc/%d/comm", qpid);
				cf = fopen(cm, "r");
				cm[0] = 0;

				if (cf) {
					if (fgets(cm, sizeof cm, cf)) {
						char *nl = strchr(cm, '\n');

						if (nl)
							*nl = 0;
					}

					fclose(cf);
				}

				if (op == 2 || op == 4) { /* NARGV/NENV: an int */
					if (oldp && want >= 4)
						w32(oldp, op == 2 ? 1 : 0);

					if (oldlenp)
						w32(oldlenp, 4);

					rv = 0;
					break;
				}

				l = strlen(cm) + 1; /* ARGV/PATHNAME: one string */

				if (op == 3)
					l = 0; /* ENV: empty */

				if (oldp && l) {
					uint32_t nn = want < l ? want : l;

					guest_write(oldp, cm, nn);
				}

				if (oldlenp)
					w32(oldlenp, l);

				rv = 0;
				break;
			}

			if (top == 1 && sub == 83) { /* KERN_BOOTTIME: struct timeval {sec64,usec} */
				FILE *uf = fopen("/proc/uptime", "r");
				double up = 0;
				int64_t bt;

				if (uf) {
					if (fscanf(uf, "%lf", &up) != 1)
						up = 0;

					fclose(uf);
				}

				bt = (int64_t)time(0) - (int64_t)up;

				if (oldp && want >= 12) {
					w32(oldp, (uint32_t)bt);
					w32(oldp + 4, (uint32_t)(bt >> 32));
					w32(oldp + 8, 0);
				}

				if (oldlenp)
					w32(oldlenp, 12);

				rv = 0;
				break;
			}

			{ /* string nodes: hostname + the uname family */
				const char *s = 0;
				char hn[256];

				if (top == 1 && sub == 10) { /* KERN_HOSTNAME */
					if (gethostname(hn, sizeof hn))
						strcpy(hn, "apsim");

					hn[sizeof hn - 1] = 0;
					s = hn;
				}
				else if (top == 1 && sub == 1)
					s = "NetBSD"; /* KERN_OSTYPE */
				else if (top == 1 && sub == 2)
					s = "10.0"; /* KERN_OSRELEASE */
				else if (top == 1 && sub == 4)
					s = "NetBSD 10.0 (APSIM)"; /* KERN_VERSION */
				else if (top == 6 && sub == 1)
					s = "vax"; /* HW_MACHINE */
				else if (top == 6 && sub == 2)
					s = "VAX 11/780 (apsim)"; /* HW_MODEL */
				else if (top == 6 && sub == 12)
					s = "vax"; /* HW_MACHINE_ARCH */
				else if (top == 7 && sub == 4)
					s = "/netbsd"; /* CPU_BOOTED_KERNEL */

				if (s) {
					uint32_t l = strlen(s) + 1;

					if (oldp) {
						uint32_t n = want < l ? want : l;

						guest_write(oldp, s, n);
					}

					if (oldlenp)
						w32(oldlenp, l);

					rv = 0;
					break;
				}
			}

			/* Unknown node: succeed with an empty result.  That is right for
			 * the nodes apsim genuinely has no data for -- HW_IOSTATS (no
			 * disks), KERN_TKSTAT (no tty counters), VM_METER -- where a real
			 * kernel also reports nothing, and returning ENOENT instead would
			 * make callers fail rather than print "no drives attached".
			 *
			 * But it is silent, and that silence is a bug CONCEALER: a caller
			 * cannot tell "nothing to report" from "apsim does not implement
			 * this", so it reads an untouched buffer and uses it.  That is how
			 * ps came to divide by a zero KERN_FSCALE and w/uptime to print
			 * load averages in the tens of thousands from a zero fscale.  Log
			 * the miss under the debug/trace flags so the next such gap is
			 * findable instead of silently wrong. */
			if (Dbg || TraceSys)
				fprintf(stderr, "apsim: sysctl node %u.%u unimplemented -> empty result\n",
					(unsigned)top, (unsigned)sub);

			if (oldlenp)
				w32(oldlenp, 0);

			rv = 0;
			break;
		}

		case 26: { /* ptrace(request, pid, addr, data) -- opt-in APSIM_PTRACE.
				* syscall 26 = ptrace in both the BSD a.out lineage and NetBSD,
				* so this serves every personality (struct reg order matches).
				*/
			int req = (int)sysarg(argbase, 0), pid = (int)sysarg(argbase, 1);
			uint32_t addr = sysarg(argbase, 2), data = sysarg(argbase, 3);
			long prv = 0;
			int er;

			if (!Gptrace) {
				e = EINVAL;
				break;
			}

			if (req == PT_TRACE_ME) {
				Traced = 1;
				PtTracerPid = (int)getppid(); /* the tracer is our parent now;
							       * capture its pid while it is alive
							       * so a later connect can detect its
							       * death (getppid changes on reparent)
							       * instead of retrying forever */
				rv = 0;
				break;
			} /* tracee declares itself */

			er = pt_tracer_op(req, pid, addr, data, &prv);

			if (er) {
				e = er;
				break;
			}

			rv = prv;
			break;
		}

