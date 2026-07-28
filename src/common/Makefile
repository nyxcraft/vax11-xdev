# src/common holds headers shared by the tools.  The only generated one is
# universe.h, rebuilt from the canonical universes.tsv.

all: universe.h

universe.h: universes.tsv mkuniverse.py
	python3 mkuniverse.py universes.tsv > $@

# guard against a hand-edited header drifting from the table
check:
	@python3 mkuniverse.py universes.tsv | diff -u universe.h - \
	  && echo "universe.h ok  (regenerates clean from universes.tsv)" \
	  || { echo "universe.h STALE -- run: make -C src/common"; exit 1; }

.PHONY: all check
