# vax11-lorder -- object dependency pairs for tsort(1), 4.4BSD lorder.sh
include ../common/config.mk

all: $(BIN)/vax11-lorder

# A shell script there and a shell script here: the only VAX-specific part is
# reading the symbol tables, and vax11-nm does that.
$(BIN)/vax11-lorder: lorder.sh
	@mkdir -p $(BIN)
	cp lorder.sh $@
	chmod +x $@

check: $(BIN)/vax11-lorder
	@sh tests/run.sh

clean:
	rm -f $(BIN)/vax11-lorder

.PHONY: all check clean
