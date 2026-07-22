# Top-level Makefile: build the three VAX-11 host tools into ./bin
#
#   make          build vax11-as, vax11-das, vax11-apsim
#   make clean    remove objects and ./bin

TOOLS = vax11-as vax11-das vax11-apsim

all: $(TOOLS)

$(TOOLS):
	$(MAKE) -C src/$@

clean:
	@for t in $(TOOLS); do $(MAKE) -C src/$$t clean; done
	rm -rf bin

.PHONY: all clean $(TOOLS)
