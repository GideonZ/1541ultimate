CXX ?= g++
CXXFLAGS := -std=c++11 -Wall -Wextra -Werror -I..
# The UCI Server's own source, against host stand-ins for the hardware and FreeRTOS.
UCI_FLAGS := -std=c++11 -g -Wall -Ihost_uci -Ihost_rtos -I.. -I../../../filemanager -DHOST_RTOS_NO_TASKS -Wno-format -fsanitize=address,undefined

all: palette uci-deferral irq-switch

palette:
	$(CXX) $(CXXFLAGS) palette_command_test.cpp -o paletteCommandTest
	./paletteCommandTest

# CI preloads a library; the sanitizer runtime has to be the first one loaded
uci-deferral:
	$(CXX) $(UCI_FLAGS) uci_deferral_test.cpp ../command_intf.cc -lpthread -o uciDeferralTest
	env -u LD_PRELOAD ./uciDeferralTest

# The RISC-V and Nios II interrupt dispatchers, cut out of riscv_main.c and nios_main.c (the
# rest of those files does not build on the host), each with the UCI interrupt handler. Each
# runs twice, with locals starting as zero and as a pattern, so that a return value that is
# never written shows either way. A compiler without that option (before GCC 12) builds it
# without.
RISCV_MAIN := ../../../portable/riscv/riscv_main.c
NIOS_MAIN := ../../../portable/nios/nios_main.c

riscvIrqDispatcher.inc: $(RISCV_MAIN)
	awk '/^typedef uint8_t \(\*irq_function_t\)/ {copy = 1} copy {print} copy && /^#endif/ {exit}' $< > $@

# up to the closing brace of ituIrqHandler
niosIrqDispatcher.inc: $(NIOS_MAIN)
	awk '/^typedef uint8_t \(\*irq_function_t\)/ {copy = 1} copy {print} /^static void ituIrqHandler/ {last = 1} last && /^}/ {exit}' $< > $@

irq-switch: riscvIrqDispatcher.inc niosIrqDispatcher.inc
	for cpu in riscv nios; do for init in zero pattern; do \
		flag=-ftrivial-auto-var-init=$$init; $(CXX) $$flag -x c++ -E /dev/null >/dev/null 2>&1 || flag=; \
		$(CXX) $(UCI_FLAGS) $$flag -DDISPATCHER=\"$$cpu\" irq_switch_test.cpp $${cpu}_irq_dispatcher.cpp \
			../command_intf.cc -lpthread -o irqSwitchTest && env -u LD_PRELOAD ./irqSwitchTest || failed=1; \
	done; done; test -z "$$failed"

clean:
	rm -f paletteCommandTest uciDeferralTest irqSwitchTest riscvIrqDispatcher.inc niosIrqDispatcher.inc

.PHONY: all palette uci-deferral irq-switch clean
