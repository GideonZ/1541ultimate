
CROSS	     = riscv32-unknown-elf-
ELFTYPE      = elf32-littleriscv
ARCHITECTURE = riscv
# CPU architecture and ABI
MARCH ?= rv32i
MABI  ?= ilp32

include ../../../common/environment.mk

# Test of the TRNG, to be loaded with 'Run Update'. See doc/trng_test.md
PRJ      =  trngtest
FINAL    =  $(RESULT)/$(PRJ).u2l $(RESULT)/$(PRJ).elf

SRCS_C   =	itu.c \
			trng.c \
			trng_mbedtls.c \
			trng_stats.c \
			trng_test.c

SRCS_CC	 =  small_printf.cc

SRCS_ASMS = crt0.S

VPATH +=	$(PATH_SW)/portable/riscv
VPATH +=	$(PATH_SW)/application/trng_test

PATH_INC =  $(addprefix -I, $(VPATH))
OPTIONS  = -march=$(MARCH) -mabi=$(MABI) -ffunction-sections -fdata-sections -nostartfiles -mno-fdiv
OPTIONS += -gdwarf-2 -O2 -DRISCV -DIOBASE=0x10000000 -DU2P_IO_BASE=0x10100000 -DCLOCK_FREQ=50000000
COPTIONS = $(OPTIONS) -std=gnu99
CPPOPT   = $(OPTIONS) -std=gnu++11 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fpermissive
LINK 	 = ../updater/linker.x
LFLAGS   = --gc-sections
LINKMETHOD = ld

include ../../../common/rules.mk

$(RESULT)/$(PRJ).u2l: $(RESULT)/$(PRJ).app
	@cp $< $@
