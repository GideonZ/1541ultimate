# Host test of the callers of I2C_Driver::i2c_lock(): when the lock is not obtained, a caller
# must neither use the bus nor release the mutex it does not hold.
#
# The driver (i2c_drv.h, i2c_drv.cc) is compiled as it is in the tree. The callers live in large
# files that do not build on the host, so their functions (and for two of them, the block that
# holds the lock) are cut out of the tree's sources into output/gen and included by the test.
CXX ?= g++
SW := ../../..
GEN := output/gen
CXXFLAGS := -std=c++14 -g -Wno-format -Istubs -I$(GEN) -I$(SW)/io/i2c -I$(SW)/io/usb/tests

PARTS := nau8822 video_pll external_pll read_edid sid_config save_edid config_socket test_keyboard
INCS := $(patsubst %,$(GEN)/%.inc,$(PARTS))

.PHONY: all
all: output/i2c_lock_test
	./output/i2c_lock_test

$(GEN)/nau8822.inc: $(SW)/io/audio/nau8822.cc
$(GEN)/video_pll.inc $(GEN)/external_pll.inc: $(SW)/system/u64ii_init.cc
$(GEN)/read_edid.inc $(GEN)/sid_config.inc $(GEN)/save_edid.inc: $(SW)/u64/u64_config.cc
$(GEN)/config_socket.inc $(GEN)/test_keyboard.inc: $(SW)/application/u64ii_tester/u64ii_tester.cc

$(GEN)/nau8822.inc:       CUT = /^void nau8822_set_input_level/,/^}/
$(GEN)/video_pll.inc:     CUT = /^extern "C" void SetVideoPll[^;]*$$/,/^}/
$(GEN)/external_pll.inc:  CUT = /^void SetExternalPLL/,/^}/
$(GEN)/read_edid.inc:     CUT = /^bool U64Config :: read_edid/,/^}/
$(GEN)/save_edid.inc:     CUT = /case MENU_U64_SAVEEDID:/{f=1} /case MENU_U64_POKE:/{f=0} f
$(GEN)/config_socket.inc: CUT = /^static void config_socket/,/^}/
# The "if(i2c)" block, up to its #endif, that names the SID configuration as the locker.
$(GEN)/sid_config.inc:    CUT = /^ *if\(i2c\) \{/{f=1; b=""} f && /^.endif/{f=0; if (b ~ /"SID Configuration"/) printf "%s", b} f{b = b $$0 "\n"}

$(GEN)/test_keyboard.inc: Makefile
	mkdir -p $(GEN)
	awk '/^#define TEST_(START|RESULT)/ || /^static const char .separator/ {print} /^int U64TestKeyboard/ {f=1} f {print} /^}/ {f=0}' $(filter-out Makefile,$^) > $@
	@grep -q 'U64TestKeyboard' $@

$(GEN)/%.inc: Makefile
	mkdir -p $(GEN)
	awk '$(CUT)' $(filter-out Makefile,$^) > $@
	@test -s $@ || { echo "nothing cut out for $@"; rm -f $@; exit 1; }

output/i2c_lock_test: i2c_lock_test.cpp $(INCS) $(SW)/io/i2c/i2c_drv.cc $(SW)/io/i2c/i2c_drv.h $(wildcard stubs/*.h) Makefile
	mkdir -p output
	$(CXX) $(CXXFLAGS) i2c_lock_test.cpp $(SW)/io/i2c/i2c_drv.cc $(SW)/io/usb/tests/host_test_main.cpp -o $@
