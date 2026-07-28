# src/common holds headers shared by the tools.  The only generated one is
# universe.h, rebuilt from the canonical universes.tsv.

all: universe.h

universe.h: universes.tsv mkuniverse.py
	python3 mkuniverse.py universes.tsv > $@

.PHONY: all
