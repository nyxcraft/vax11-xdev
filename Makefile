# Top-level Makefile: build the VAX-11 host tools into ./bin
#
#   make          build vax11-cpp, vax11-as, vax11-das, vax11-apsim, vax11-ar, vax11-ranlib, vax11-nm, vax11-strip, vax11-objdump, vax11-objcopy, vax11-strings, vax11-objread, vax11-size, vax11-addr2line, vax11-objedit, vax11-ld
#   make check    build all, then run the deterministic apsim regression suite
#   make check-san same suite under AddressSanitizer + UBSan
#   make clean    remove objects and ./bin

TOOLS = vax11-as vax11-das vax11-apsim vax11-ar vax11-ranlib vax11-nm vax11-strip \
	vax11-objdump vax11-objcopy vax11-strings vax11-objread vax11-size \
	vax11-addr2line vax11-objedit vax11-ld vax11-cpp vax11-pcc vax11-c2 vax11-cc vax11-lorder \
	vax11-tsort vax11-universe

all: $(TOOLS)

$(TOOLS):
	$(MAKE) -C src/$@

# Deterministic probe suite (assembler + simulator).  The NetBSD integration
# tier (src/vax11-apsim/tests/netbsd/rescue.sh) needs downloaded binary sets and
# is run separately -- see that directory's fetch-sets.sh.
check test: all
	$(MAKE) -C src/vax11-as check
	$(MAKE) -C src/vax11-das check
	$(MAKE) -C src/vax11-ar check
	$(MAKE) -C src/vax11-ranlib check
	$(MAKE) -C src/vax11-nm check
	$(MAKE) -C src/vax11-strip check
	$(MAKE) -C src/vax11-objdump check
	$(MAKE) -C src/vax11-objcopy check
	$(MAKE) -C src/vax11-strings check
	$(MAKE) -C src/vax11-objread check
	$(MAKE) -C src/vax11-size check
	$(MAKE) -C src/vax11-addr2line check
	$(MAKE) -C src/vax11-objedit check
	$(MAKE) -C src/vax11-ld check
	$(MAKE) -C src/vax11-cpp check
	$(MAKE) -C src/vax11-pcc check
	$(MAKE) -C src/vax11-c2 check
	$(MAKE) -C src/vax11-cc check
	$(MAKE) -C src/vax11-lorder check
	$(MAKE) -C src/vax11-tsort check
	$(MAKE) -C src/vax11-universe check
	cd src/vax11-apsim/tests && ./run.sh

check-san: vax11-as
	$(MAKE) -C src/vax11-apsim check-san

# ---- the universal libc (target VAX objects, built by the cross tools) ----
# Not part of `all' -- it needs the tools first and produces VAX code, not host
# code -- so it is a separate target the install depends on.
libc: all
	$(MAKE) -C src/vax11-libc

# ---- install -------------------------------------------------------------
# Everything lands under $(DESTDIR)$(PREFIX):
#   share/vax11-xdev/vax11-<tool>   the tool binaries (the real files)
#   share/vax11-xdev/bin/<tool>     -> ../vax11-<tool>  (plain names: as, cc, ld, ...)
#   share/vax11-xdev/lib/           libc.a and crt0.o (the universal libc)
#   share/vax11-xdev/include/       the matched target headers
#   bin/vax11-<tool>                -> ../share/vax11-xdev/vax11-<tool>
# Put $(PREFIX)/bin on PATH to get the tools under their vax11-* names, or
# $(PREFIX)/share/vax11-xdev/bin to get them under their plain (as, cc, ld, ...)
# names as a drop-in VAX cross-toolchain bin dir.  cc finds the lib/ and
# include/ dirs relative to its own installed location, so an installed cc
# compiles and links with no -I/-L needed.  Links are relative, so the whole
# tree relocates (DESTDIR staging, package moves) without breaking.
PREFIX  ?= /usr/local
DESTDIR ?=
INSTALL ?= install

pkgdir = $(DESTDIR)$(PREFIX)/share/vax11-xdev
bindir = $(DESTDIR)$(PREFIX)/bin

install: libc
	$(INSTALL) -d "$(pkgdir)" "$(pkgdir)/bin" "$(pkgdir)/lib" \
		"$(pkgdir)/include" "$(bindir)"
	@for t in $(TOOLS); do \
		echo "  install $$t"; \
		$(INSTALL) -m 0755 bin/$$t "$(pkgdir)/$$t" || exit 1; \
		ln -sf "../share/vax11-xdev/$$t" "$(bindir)/$$t"; \
		ln -sf "../$$t" "$(pkgdir)/bin/$${t#vax11-}"; \
	done
	@echo "  install libc.a crt0.o"
	$(INSTALL) -m 0644 src/vax11-libc/build/libc.a "$(pkgdir)/lib/libc.a"
	$(INSTALL) -m 0644 src/vax11-libc/build/crt0.o "$(pkgdir)/lib/crt0.o"
	@echo "  install target headers"
	cp -R src/vax11-libc/include/. "$(pkgdir)/include/"

uninstall:
	@for t in $(TOOLS); do \
		rm -f "$(pkgdir)/$$t" "$(pkgdir)/bin/$${t#vax11-}" "$(bindir)/$$t"; \
	done
	rm -f "$(pkgdir)/lib/libc.a" "$(pkgdir)/lib/crt0.o"
	rm -rf "$(pkgdir)/include"
	-rmdir "$(pkgdir)/bin" "$(pkgdir)/lib" "$(pkgdir)" 2>/dev/null || true

clean:
	@for t in $(TOOLS); do $(MAKE) -C src/$$t clean; done
	rm -rf bin

.PHONY: all clean check test check-san libc install uninstall $(TOOLS)
