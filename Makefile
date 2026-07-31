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

clean:
	@for t in $(TOOLS); do $(MAKE) -C src/$$t clean; done
	rm -rf bin

.PHONY: all clean check test check-san $(TOOLS)
