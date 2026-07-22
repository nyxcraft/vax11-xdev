# vax11-as -- universal full-ISA VAX-11 assembler (host tool)
include ../common/config.mk

CFLAGS = $(OPT) $(COMPAT) -DUNIX -DFLEXNAMES -I. -I$(COMMON)
TARGET = $(BIN)/vax11-as

OBJS = asscan.o asmain.o asparse.o asexpr.o assyms.o \
       asjxxx.o ascode.o aspseudo.o asio.o

# Any header change rebuilds every object (small project; keep it simple).
HDRS = as.h astoks.h asexpr.h asscan.h assyms.h \
       $(COMMON)/pagsiz.h $(COMMON)/vaxfp.h $(COMMON)/vaxatof.h $(COMMON)/vaxatof41.h \
       $(COMMON)/instrs $(COMMON)/instrs.esc

all: $(TARGET)

$(TARGET): $(OBJS)
	@mkdir -p $(BIN)
	$(CC) $(OPT) -o $@ $(OBJS)

$(OBJS): $(HDRS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean
