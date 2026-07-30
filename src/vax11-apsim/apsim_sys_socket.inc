/*
 * apsim_sys_socket.inc -- The BSD socket layer: socket/socketpair/bind/connect/listen/
 * accept, send/recv/sendto/recvfrom, shutdown, get{sock,peer}name,
 * set/getsockopt, sendmsg/recvmsg
 *
 * An #included fragment of do_syscall()'s switch (apsim_syscall.c): a
 * contiguous run of `case' labels, NOT a standalone translation unit.  It
 * shares do_syscall's frame (code, argbase, e, rv, rv2, K44stat, K44quad,
 * Kvm, ocode); its `break'/`return'/`goto' act on that function.  Generated
 * by split_switch.py; edit as part of that switch.
 */

		case 97: { /* socket(domain, type, protocol) */
			int hdom, htype;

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

		case 135: { /* socketpair(domain, type, protocol, sv[2]) */
			int sv[2], hdom, htype;

			if (!Gnet) {
				e = EAFNOSUPPORT;
				break;
			}

			if (sock_g2h(sysarg(argbase, 0), sysarg(argbase, 1), &hdom, &htype, &e) < 0)
				break;

			if (socketpair(hdom, htype, sysarg(argbase, 2), sv) < 0) {
				e = errno;
				break;
			}

			uint32_t p = sysarg(argbase, 3);

			w32(p, sv[0]);
			w32(p + 4, sv[1]);
			rv = 0;
			break;
		}

		case 104: { /* bind(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			int hl = sockaddr_g2h(sysarg(argbase, 1), &ss);

			if (hl < 0) {
				e = EAFNOSUPPORT;
				break;
			}

			if (bind(sysarg(argbase, 0), (struct sockaddr *)&ss, hl) < 0)
				e = errno;

			break;
		}

		case 98: { /* connect(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			int hl = sockaddr_g2h(sysarg(argbase, 1), &ss);

			if (hl < 0) {
				e = EAFNOSUPPORT;
				break;
			}

			gil_block_enter();

			if (connect(sysarg(argbase, 0), (struct sockaddr *)&ss, hl) < 0)
				e = errno;

			gil_block_leave();
			break;
		}

		case 106: /* listen(fd, backlog) */
			if (listen(sysarg(argbase, 0), sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 99: { /* accept(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;

			gil_block_enter();
			rv = accept(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv < 0) {
				break;
			}

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 101: { /* send(fd, buf, len, flags) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3);
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			guest_read(b, t, n);
			gil_block_enter(); /* a full socket/pipe blocks -> drop the GIL */
			rv = send(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();
			free(t);
			break;
		}

		case 102: { /* recv(fd, buf, len, flags) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3);
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			gil_block_enter();
			rv = recv(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0)
				guest_write(b, t, rv);

			free(t);
			break;
		}

		case 133: { /* sendto(fd, buf, len, flags, to, tolen) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3), to = sysarg(argbase, 4);
			struct sockaddr_storage ss;
			int hl = to ? sockaddr_g2h(to, &ss) : 0;
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			guest_read(b, t, n);
			gil_block_enter(); /* a full socket blocks -> drop the GIL */
			rv = sendto(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl, (to && hl >= 0) ? (struct sockaddr *)&ss : 0, hl > 0 ? hl : 0);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			free(t);
			break;
		}

		case 125: { /* recvfrom(fd, buf, len, flags, from, fromlen) */
			uint32_t fd = sysarg(argbase, 0), b = sysarg(argbase, 1), n = sysarg(argbase, 2), fl = sysarg(argbase, 3), from = sysarg(argbase, 4), flp = sysarg(argbase, 5);
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;
			char *t;

			t = guest_buf(&n);

			if (!t) {
				e = ENOMEM;
				break;
			}

			gil_block_enter();
			rv = recvfrom(fd, t, n, Knetbsd ? msgfl_g2h(fl) : (int)fl, (struct sockaddr *)&ss, &sl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv >= 0) {
				guest_write(b, t, rv);

				if (from)
					sockaddr_h2g((struct sockaddr *)&ss, from, flp);
			}

			free(t);
			break;
		}

		case 134: /* shutdown(fd, how) */
			if (shutdown(sysarg(argbase, 0), sysarg(argbase, 1)) < 0)
				e = errno;

			break;

		case 150: { /* getsockname(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;

			if (getsockname(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl) < 0) {
				e = errno;
				break;
			}

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 141: { /* getpeername(fd, addr, addrlen) */
			struct sockaddr_storage ss;
			socklen_t sl = sizeof ss;

			if (getpeername(sysarg(argbase, 0), (struct sockaddr *)&ss, &sl) < 0) {
				e = errno;
				break;
			}

			sockaddr_h2g((struct sockaddr *)&ss, sysarg(argbase, 1), sysarg(argbase, 2));
			break;
		}

		case 105: { /* setsockopt(fd, level, optname, optval, optlen) */
			int hl, ho;
			uint32_t fd = sysarg(argbase, 0), val = sysarg(argbase, 3), len = sysarg(argbase, 4);
			char buf[64];

			if (sockopt_g2h((int)sysarg(argbase, 1), (int)sysarg(argbase, 2), &hl, &ho) < 0) {
				rv = 0;
				break;
			}

			if (len > sizeof buf)
				len = sizeof buf;

			guest_read(val, buf, len);

			if (setsockopt(fd, hl, ho, buf, len) < 0)
				e = errno;

			break;
		}

		case 118: { /* getsockopt(fd, level, optname, optval, optlenp) */
			int hl, ho;
			uint32_t fd = sysarg(argbase, 0), val = sysarg(argbase, 3), lp = sysarg(argbase, 4);
			socklen_t sl;
			char buf[64];

			if (sockopt_g2h((int)sysarg(argbase, 1), (int)sysarg(argbase, 2), &hl, &ho) < 0) {
				if (val && lp) {
					uint32_t l = r32(lp);
					char z[4] = {0, 0, 0, 0};

					guest_write(val, z, l > 4 ? 4 : l);
				}

				rv = 0;
				break;
			}

			sl = lp ? r32(lp) : 0;

			if (sl > sizeof buf)
				sl = sizeof buf;

			if (getsockopt(fd, hl, ho, buf, &sl) < 0) {
				e = errno;
				break;
			}

			if (val)
				guest_write(val, buf, sl);

			if (lp)
				w32(lp, sl);

			break;
		}

		case 114: { /* sendmsg(fd, msghdr, flags) -- iov gathered; msg_name + msg_accrights (SCM_RIGHTS) */
			uint32_t fd = sysarg(argbase, 0), mp = sysarg(argbase, 1), fl = sysarg(argbase, 2);
			uint32_t np = r32(mp + 0), iovp = r32(mp + 8), iovc = r32(mp + 12), arp = r32(mp + 16), arl = r32(mp + 20);
			struct msghdr mh;
			struct iovec iv;
			struct sockaddr_storage ss;
			char *gb;
			long total;
			int hl;

			/* _Alignas: a bare char[] is not guaranteed to satisfy struct cmsghdr /
			 * int alignment (UB / a fault on strict-alignment hosts). */
			_Alignas(struct cmsghdr) char cbuf[CMSG_SPACE(16 * sizeof(int))];
			memset(&mh, 0, sizeof mh);
			gb = iov_gather(iovp, iovc, &total);
			iv.iov_base = gb;
			iv.iov_len = total;
			mh.msg_iov = &iv;
			mh.msg_iovlen = 1;

			if (np) {
				hl = sockaddr_g2h(np, &ss);

				if (hl >= 0) {
					mh.msg_name = &ss;
					mh.msg_namelen = hl;
				}
			}

			if (arp && arl > 0) {
				int gfds[16], nfds = 0, k;

				if (Knetbsd) {
					/* NetBSD msg_control: walk the guest cmsg buffer for a
					 * SOL_SOCKET/SCM_RIGHTS record (cmsghdr = {len,level,type},
					 * 4-byte aligned) and lift its fds. */
					uint32_t off = 0;

					while (off + 12 <= arl && nfds < 16) {
						uint32_t clen = r32(arp + off + 0);
						int lvl = (int)r32(arp + off + 4);
						int typ = (int)r32(arp + off + 8);

						if (clen < 12)
							break;

						if (lvl == 0xffff && typ == 1) { /* SOL_SOCKET, SCM_RIGHTS */
							uint32_t d = 12;

							while (d + 4 <= clen && nfds < 16) {
								gfds[nfds++] = (int)r32(arp + off + d);
								d += 4;
							}
						}

						off += (clen + 3u) & ~3u; /* CMSG_ALIGN */
					}
				}
				else { /* 4.3 msg_accrights: a raw array of fds */
					int n = (int)(arl / 4);

					if (n > 16)
						n = 16;

					for (k = 0; k < n; k++)
						gfds[nfds++] = (int)r32(arp + k * 4);
				}

				if (nfds > 0) {
					struct cmsghdr *c = (struct cmsghdr *)cbuf;
					int *fds;

					mh.msg_control = cbuf;
					mh.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
					c->cmsg_level = SOL_SOCKET;
					c->cmsg_type = SCM_RIGHTS;
					c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
					fds = (int *)CMSG_DATA(c);

					for (k = 0; k < nfds; k++)
						fds[k] = gfds[k];
				}
			} /* guest fd == host fd */

			gil_block_enter(); /* a full socket blocks -> drop the GIL */
			rv = sendmsg(fd, &mh, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			free(gb);
			break;
		}

		case 113: { /* recvmsg(fd, msghdr, flags) */
			uint32_t fd = sysarg(argbase, 0), mp = sysarg(argbase, 1), fl = sysarg(argbase, 2);
			uint32_t np = r32(mp + 0), iovp = r32(mp + 8), iovc = r32(mp + 12), arp = r32(mp + 16), arl = r32(mp + 20);
			struct msghdr mh;
			struct iovec iv;
			struct sockaddr_storage ss;
			char *rb;
			size_t total = 0;
			uint32_t i;

			/* _Alignas: a bare char[] is not guaranteed to satisfy struct cmsghdr /
			 * int alignment (UB / a fault on strict-alignment hosts). */
			_Alignas(struct cmsghdr) char cbuf[CMSG_SPACE(16 * sizeof(int))];
			memset(&mh, 0, sizeof mh);

			if (iovc > 1024)
				iovc = 1024;

			for (i = 0; i < iovc; i++) {
				int32_t l = (int32_t)r32(iovp + i * 8 + 4); /* checked, capped sum */

				if (l <= 0)
					continue;

				if ((size_t)l > GIOMAX - total) {
					total = GIOMAX;
					break;
				}

				total += (size_t)l;
			}

			rb = malloc(total ? total : 1);

			if (!rb) {
				e = ENOMEM;
				break;
			}

			iv.iov_base = rb;
			iv.iov_len = total;
			mh.msg_iov = &iv;
			mh.msg_iovlen = 1;

			if (np) {
				mh.msg_name = &ss;
				mh.msg_namelen = sizeof ss;
			}

			if (arp && arl > 0) {
				mh.msg_control = cbuf;
				mh.msg_controllen = sizeof cbuf;
			}

			gil_block_enter();
			rv = recvmsg(fd, &mh, Knetbsd ? msgfl_g2h(fl) : (int)fl);

			if (rv < 0)
				e = errno;

			gil_block_leave();

			if (rv < 0) {
				free(rb);
				break;
			}

			iov_scatter(iovp, iovc, rb, rv);
			free(rb);

			if (np)
				sockaddr_h2g((struct sockaddr *)&ss, np, mp + 4); /* addr + msg_namelen */

			if (arp) {
				int hfds[16], got = 0, k;
				struct cmsghdr *c;

				for (c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))

					if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
						int n = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)), j;
						int *fds = (int *)CMSG_DATA(c);

						for (j = 0; j < n; j++)
							if (got < 16)
								hfds[got++] = fds[j];
							else
								close(fds[j]); /* can't track it: close so it doesn't leak */
					}

				if (Knetbsd) {
					/* Write a NetBSD SCM_RIGHTS cmsg into msg_control (arp),
					 * bounded by the guest's msg_controllen (arl); set
					 * msg_controllen and msg_flags (MSG_CTRUNC if an fd didn't
					 * fit).  cmsghdr = {len,level,type}, fds follow at +12. */
					int fit = arl >= 12 ? (int)((arl - 12) / 4) : 0;

					if (fit > got)
						fit = got;

					for (k = fit; k < got; k++)
						close(hfds[k]); /* didn't fit: close so the host fd doesn't leak */

					if (fit > 0) {
						w32(arp + 0, 12u + (uint32_t)fit * 4); /* cmsg_len   */
						w32(arp + 4, 0xffff);		       /* SOL_SOCKET */
						w32(arp + 8, 1);		       /* SCM_RIGHTS */

						for (k = 0; k < fit; k++)
							w32(arp + 12 + k * 4, (uint32_t)hfds[k]);

						w32(mp + 20, 12u + (uint32_t)fit * 4); /* msg_controllen */
					}
					else
						w32(mp + 20, 0);

					w32(mp + 24, msgfl_h2g(mh.msg_flags) | (fit < got ? 0x20u : 0)); /* msg_flags */
				}
				else { /* 4.3 msg_accrights: a raw fd array at msg_accrights */
					int wr = 0;

					for (k = 0; k < got; k++)
						if ((uint32_t)(wr * 4) < arl) {
							w32(arp + wr * 4, (uint32_t)hfds[k]);
							wr++;
						}
						else
							close(hfds[k]);

					w32(mp + 20, wr * 4);
				}
			}

			break;
		}

		/* ---- 4.2BSD filesystem / process syscalls (host passthrough) ---- */

