CXX ?= g++
CXXFLAGS := -std=c++11 -Wall -Wextra -Werror -I..
# The UCI Server's own source, against host stand-ins for the hardware and FreeRTOS.
UCI_FLAGS := -std=c++11 -g -Wall -Ihost_uci -Ihost_rtos -I.. -DHOST_RTOS_NO_TASKS -Wno-format -fsanitize=address,undefined

C64_SUBSYS := ../../c64/c64_subsys.cc
EXTRACT := ../../wifi/tests/extract.awk

all: palette uci-deferral uci-live-read

palette:
	$(CXX) $(CXXFLAGS) palette_command_test.cpp -o paletteCommandTest
	./paletteCommandTest

# CI preloads a library; the sanitizer runtime has to be the first one loaded
uci-deferral:
	$(CXX) $(UCI_FLAGS) uci_deferral_test.cpp ../command_intf.cc -lpthread -o uciDeferralTest
	env -u LD_PRELOAD ./uciDeferralTest

# The read of a running C64 is cut out of c64_subsys.cc as it is (extract.awk)
uci-live-read:
	grep '^#define READ_' $(C64_SUBSYS) > dma_load_raw_buffer.inc
	awk -v f='C64_Subsys :: dma_load_raw_buffer' -f $(EXTRACT) $(C64_SUBSYS) >> dma_load_raw_buffer.inc
	$(CXX) $(UCI_FLAGS) -DU64=1 uci_live_read_test.cpp ../command_intf.cc -lpthread -o uciLiveReadTest
	env -u LD_PRELOAD ./uciLiveReadTest

clean:
	rm -f paletteCommandTest uciDeferralTest uciLiveReadTest dma_load_raw_buffer.inc

.PHONY: all palette uci-deferral uci-live-read clean
