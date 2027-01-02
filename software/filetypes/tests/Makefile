# Host test of the "Flash into ESP32" file action (software/filetypes/filetype_esp.cc).
# FileTypeESP :: execute is cut out of the file as it is (extract.awk) and built against the
# stand-ins of esp_env.h: a file in memory, a scripted ESP32, a user interface that logs.
# md5_test.cpp tests the MD5 and the reply comparison of software/io/wifi/esp_md5.h.
# esp32_verify_test.cpp runs Esp32 :: VerifyFlash and Esp32 :: Command, cut out of
# software/io/wifi/esp32.cc, against a UART that answers with scripted frames. No hardware
# needed.
# filetype_sid_test.cpp runs filetype_sid.cc as it is against the stand-ins of sid_env.h: SID
# files in memory, the C64's memory and the cartridge ROM as arrays, and the SID configuration
# of sid_config.h as the test scripts it. A quoted #include first searches the directory of the
# including file, so filetype_sid.cc and filetype_sid.h are copied to $(SHADOW) and compiled from
# there, with the stubs in sid_stubs/ ahead of every other include path.
#
#   make          build and run
#
CXX ?= g++
SW := ../..
EXTRACT := ../../io/wifi/tests/extract.awk
SRC := ../filetype_esp.cc
HOST_TEST := ../../io/usb/tests
OUT := output

CXXFLAGS := -std=c++14 -g -O0 -Wall -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function \
	-Wno-format -Wno-unknown-warning-option -I. -I.. -I$(SW)/io/wifi
# esp32.h as it is, with the UART of esp32stubs and the other stand-ins of the WiFi host tests
VERIFY_FLAGS := -fno-access-control -DRISCV=1 -Iesp32stubs -I$(SW)/io/wifi/tests/stubs -I$(SW)/io/uart
ESP32_CC := ../../io/wifi/esp32.cc

SHADOW := $(OUT)/shadow
# -fpermissive: the firmware is 32-bit and keeps pointers in ints (Action and SubsysCommand modes)
SID_FLAGS := -std=gnu++11 -g -O0 -w -fpermissive -fno-access-control -Isid_stubs -I. -I$(SHADOW) \
	-I$(SW)/components -I$(SW)/infra -I$(SW)/io/audio

# Prints the function $(1) of $(SRC), and stops when it is not there
extract = out=$$(awk -v f="$(1)" -f $(EXTRACT) $(SRC) | tr -d '\r'); \
	[ -n "$$out" ] || { echo "esp_flash_test: $(1) not found in $(SRC)" >&2; exit 1; }; printf '%s\n' "$$out"

# Same for a function of $(ESP32_CC), given as written in the source (~ for a blank)
extract_esp32 = out=$$(awk -v f="$(subst ~, ,$(1))" -f $(EXTRACT) $(ESP32_CC) | tr -d '\r'); \
	[ -n "$$out" ] || { echo "esp_flash_test: $(subst ~, ,$(1)) not found in $(ESP32_CC)" >&2; exit 1; }; printf '%s\n' "$$out"

.PHONY: all run clean
all: run

$(OUT)/execute.cc: Makefile $(SRC) $(EXTRACT) esp_env.h
	@mkdir -p $(OUT)
	@{ echo '#include "esp_env.h"'; echo '#include "esp_image.h"'; \
	   if grep -q 'esp_read_at(' $(SRC); then $(call extract,esp_read_at); fi; \
	   $(call extract,status_callback); \
	   $(call extract,FileTypeESP::execute); } > $@.tmp
	@mv $@.tmp $@

$(OUT)/esp_flash_test: $(OUT)/execute.cc esp_env.cpp esp_flash_test.cpp md5_test.cpp esp_env.h \
		$(HOST_TEST)/host_test_main.cpp ../esp_image.h ../../io/wifi/esp_md5.h
	$(CXX) $(CXXFLAGS) -o $@ $(OUT)/execute.cc esp_env.cpp esp_flash_test.cpp md5_test.cpp $(HOST_TEST)/host_test_main.cpp

$(OUT)/esp32_funcs.cc: Makefile $(ESP32_CC) $(EXTRACT)
	@mkdir -p $(OUT)
	@{ $(call extract_esp32,Esp32::PackParams); $(call extract_esp32,Esp32::Command); \
	   $(call extract_esp32,Esp32~::~VerifyFlash); } > $@.tmp
	@mv $@.tmp $@

$(OUT)/esp32_verify_test: $(OUT)/esp32_funcs.cc esp32_verify_test.cpp esp32stubs/dma_uart.h \
		$(HOST_TEST)/host_test_main.cpp ../../io/wifi/esp32.h ../../io/wifi/esp_md5.h
	$(CXX) $(CXXFLAGS) $(VERIFY_FLAGS) -o $@ esp32_verify_test.cpp $(HOST_TEST)/host_test_main.cpp

$(SHADOW)/%: ../%
	@mkdir -p $(SHADOW)
	cp $< $@

# SubsysCommand :: error_string, the messages of the error popups, as it is in subsys.h
$(SHADOW)/subsys_error_string.inc: Makefile $(SW)/infra/subsys.h
	@mkdir -p $(SHADOW)
	@sed -n '/static const char \*error_string(/,/^    }/p' $(SW)/infra/subsys.h | tr -d '\r' > $@.tmp
	@grep -q 'return error_strings' $@.tmp || { echo "filetype_sid_test: error_string not found in subsys.h" >&2; exit 1; }
	@mv $@.tmp $@

$(OUT)/filetype_sid_test: filetype_sid_test.cpp sid_world.cpp sid_env.h sid_v5_panning.inc $(wildcard sid_stubs/*.h) \
		$(SHADOW)/subsys_error_string.inc $(SHADOW)/filetype_sid.cc $(SHADOW)/filetype_sid.h $(SW)/io/audio/sid_config.h $(HOST_TEST)/host_test_main.cpp
	$(CXX) $(SID_FLAGS) -o $@ filetype_sid_test.cpp sid_world.cpp $(SW)/components/mystring.cc \
		$(SW)/components/pattern.cc $(HOST_TEST)/host_test_main.cpp

run: $(OUT)/esp_flash_test $(OUT)/esp32_verify_test $(OUT)/filetype_sid_test
	@echo "esp_flash_test:"; $(OUT)/esp_flash_test
	@echo "esp32_verify_test:"; $(OUT)/esp32_verify_test
	@echo "filetype_sid_test:"; $(OUT)/filetype_sid_test > $(OUT)/filetype_sid_test.log 2>&1 \
		|| { cat $(OUT)/filetype_sid_test.log; exit 1; }; tail -1 $(OUT)/filetype_sid_test.log

clean:
	@rm -rf $(OUT)
