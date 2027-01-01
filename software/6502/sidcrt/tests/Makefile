# Unit tests of the SID player cartridge (software/6502/sidcrt) on a 6502 emulator, see
# sidcrt_test.py: the memory layout of memalloc.asm for thousands of SID headers, and the
# relocation of the advanced player (relocator.asm) and of the player (through its header
# fields), compared with the players assembled for the page itself. sidcrt.asm is assembled as
# the firmware build does and its routines are called by their labels on tests/e2e/monitor/mcm6502.py.
# Needs Python 3 and tools/64tass, which is built here when it is missing. No hardware needed.
#
#   make                      build and run
#   make PYTHON=/path/python  with another Python 3
#
# python3 when it runs, otherwise python (on Windows python3 can be the Microsoft Store alias)
PYTHON ?= $(shell python3 -c "" >/dev/null 2>&1 && echo python3 || echo python)
TASS_DIR := ../../../../tools/64tass
OUT := output

.PHONY: run assembler

run: assembler
	@mkdir -p $(OUT)
	@echo "sidcrt_test:"; $(PYTHON) sidcrt_test.py > $(OUT)/sidcrt_test.log 2>&1 \
		|| { cat $(OUT)/sidcrt_test.log; exit 1; }; tail -3 $(OUT)/sidcrt_test.log

# A firmware build makes tools/64tass/64tass; a checkout that has not built firmware makes it here.
assembler:
	@test -x $(TASS_DIR)/64tass || test -x $(TASS_DIR)/64tass.exe || $(MAKE) -C $(TASS_DIR)
