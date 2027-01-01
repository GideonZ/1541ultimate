#
# Host tests of the code of the ESP32 WiFi modules (raw_u64 = Ultimate 64, raw_c3 = Ultimate II+L,
# u64ctrl = Elite II / C64 Ultimate): their connector, dispatcher commands, event handler and AP
# selection, and the radio switch (wifi/common). The functions are cut out of each module's
# wifi_modem.c and rpc_dispatch.c as they are (software/io/wifi/tests/extract.awk) and run
# against the stand-ins of ESP-IDF, FreeRTOS and the UART in module_stubs.c. No hardware and no
# ESP-IDF needed.
#
#   make                       all modules and the radio switch
#   make test                  all modules and the radio switch
#   make MODULE=u64ctrl test   one module (raw_u64, raw_c3, u64ctrl)
#
# The cases are the C++ files picked up by name, so that a case file is added without touching
# this file:  module_*_test.cpp  run against each module,  radio_*test.cpp  against wifi/common.
# log_test.c runs against each module as a program of its own.
#
PATH_SW  := ../..
EXTRACT  := awk -f $(PATH_SW)/io/wifi/tests/extract.awk
OUT      := output
ALL      := raw_u64 raw_c3 u64ctrl
MODULE   ?= $(ALL)
CXX      ?= g++
CC       ?= gcc

DIR_raw_u64 := $(PATH_SW)/wifi/raw_u64/main
DIR_raw_c3  := $(PATH_SW)/wifi/raw_c3/main
DIR_u64ctrl := $(PATH_SW)/u64ctrl/main
# The U64 and U2+L modules have the radio switch (radio_boot.h): only they see wifi/common
INC_raw_u64 := -I$(PATH_SW)/wifi/common
INC_raw_c3  := -I$(PATH_SW)/wifi/common
# u64ctrl's rpc_calls.h and wifi_modem.h include rpc_shared.h and radio_entropy.h from there. It has no radio
# switch: module_env.h does not count it as one, although radio_boot.h is on its path now
INC_u64ctrl := -I$(PATH_SW)/wifi/common

HOSTTEST := $(PATH_SW)/io/usb/tests
CASES    := $(wildcard module_*_test.cpp)
RADIO    := $(wildcard radio_*test.cpp)
# radio_entropy.h includes rpc_calls.h of raw_u64, which needs lwIP's headers; stub/lwip stubs them out
RADIO_INC := -I$(PATH_SW)/wifi/common -I$(PATH_SW)/wifi/raw_u64/main -Istub
COMMON   := -g -O0 -Wall -Wno-unused-parameter -D_FORTIFY_SOURCE=0
CFLAGS   := -std=gnu11 $(COMMON) -Wno-unused-variable -Wno-unused-function
CXXFLAGS := -std=c++14 $(COMMON) -I$(HOSTTEST) -I. -Istub
INCLUDES  = -I. -Istub -I$(DIR_$(M)) -I$(PATH_SW)/io/uart $(INC_$(M))

# What the extracted code of a module is made of ...
FUNCS_MODEM := wifi_start_at_boot wifi_record_netif_defaults enable_hook disable_hook send_event wifi_event_handler wifi_note_identify wifi_send_connected_event attempt_connect \
               wifi_connect_to_scanned store_wifi_enabled enable_wifi_if_needed wifi_report_disabled handle_connect_command \
               connector_boot_state connect_thread
FUNCS_RPC   := cmd_identify cmd_wifi_connect cmd_wifi_endisable cmd_get_connection cmd_send_eth_packet
# ... and what every module must have
NEEDED      := send_event wifi_event_handler attempt_connect wifi_connect_to_scanned enable_wifi_if_needed \
               handle_connect_command connect_thread cmd_identify cmd_wifi_connect cmd_wifi_endisable cmd_get_connection cmd_send_eth_packet

.PHONY: all test clean radio entropy random voltages

all: test

test:
	@set -e; for m in $(MODULE); do $(MAKE) --no-print-directory M=$$m run; done
	@$(MAKE) --no-print-directory radio entropy random voltages

# --- one module: M=<module> -------------------------------------------------------------

# The module's functions, verbatim, behind module_env.h, and the stubs at the end. The
# typedef of ConnectState_t is taken along with the awk of the three lines it needs.
define EXTRACTED
	@mkdir -p $(1)
	@{ echo '#include "module_env.h"'; \
	   awk '/^typedef enum \{/ { t = 1; buf = "" } t { buf = buf $$0 "\n" } t && /\} ConnectState_t;/ { if (buf ~ /LastAP/) printf "%s", buf; t = 0 }' $(DIR_$(M))/wifi_modem.c; \
	   grep -E '^static const char \*states\[\]' $(DIR_$(M))/wifi_modem.c; \
	   grep -E '^(#define WIFI_STORE_|static int store_)' $(DIR_$(M))/wifi_modem.c; \
	   for f in $(FUNCS_MODEM); do $(EXTRACT) -v f=$$f $(DIR_$(M))/wifi_modem.c; done; \
	   for f in $(FUNCS_RPC); do $(EXTRACT) -v f=$$f $(DIR_$(M))/rpc_dispatch.c; done; } > $(1)/module_code.in
	$(if $(filter u64ctrl,$(M)),@$(EXTRACT) -v f=wifi_init $(DIR_$(M))/wifi_modem.c > $(1)/wifi_init.in; \
	   grep -q 'wifi_start_at_boot()' $(1)/wifi_init.in && ! grep -q 'esp_wifi_start()' $(1)/wifi_init.in && grep -q 'wifi_record_netif_defaults()' $(1)/wifi_init.in \
	   || { echo "wifi tests: wifi_init of $(M) must start the radio only through wifi_start_at_boot() and record the netif through wifi_record_netif_defaults()"; exit 1; })
	@for f in ConnectState_t $(NEEDED); do grep -q "$$f" $(1)/module_code.in || { echo "wifi tests: $$f not found in $(M)"; exit 1; }; done
	@{ cat $(1)/module_code.in; echo '#include "module_stubs.c"'; for f in $(wildcard module_*_stubs.c); do echo "#include \"$$f\""; done; } > $(1)/module_code.c
endef

define BUILD
	$(CC) $(CFLAGS) $(INCLUDES) -D$(DEF) -c -o $(1)/module_code.o $(1)/module_code.c
	$(CXX) $(CXXFLAGS) -I$(DIR_$(M)) -I$(PATH_SW)/io/uart $(INC_$(M)) -D$(DEF) -DMODULE_NAME='"$(M)"' \
	    -o $(1)/wifi_module_test $(CASES) $(HOSTTEST)/host_test_main.cpp $(1)/module_code.o -lpthread
endef

run: DEF = MODULE_$(shell echo $(M) | tr a-z A-Z)
run:
	$(call EXTRACTED,$(OUT)/$(M))
	$(call BUILD,$(OUT)/$(M))
	@echo "== $(M)"; $(OUT)/$(M)/wifi_module_test
	@for f in attempt_connect wifi_list_aps; do $(EXTRACT) -v f=$$f $(DIR_$(M))/wifi_modem.c; done > $(OUT)/$(M)/log_code.in
	$(CC) $(CFLAGS) $(INCLUDES) -I$(OUT)/$(M) -D$(DEF) -o $(OUT)/$(M)/wifi_log_test log_test.c
	@$(OUT)/$(M)/wifi_log_test

# --- the radio switch: wifi_radio.c and radio_boot.c against a chip stub ---------------------

radio:
	@mkdir -p $(OUT)/radio
	$(CC) -std=c99 $(COMMON) $(RADIO_INC) -c -o $(OUT)/radio/wifi_radio.o $(PATH_SW)/wifi/common/wifi_radio.c
	$(CC) -std=c99 $(COMMON) -I$(PATH_SW)/wifi/common -c -o $(OUT)/radio/radio_boot.o $(PATH_SW)/wifi/common/radio_boot.c
	$(CXX) $(CXXFLAGS) $(RADIO_INC) -o $(OUT)/radio/wifi_radio_test $(RADIO) $(HOSTTEST)/host_test_main.cpp \
	    $(OUT)/radio/wifi_radio.o $(OUT)/radio/radio_boot.o -lpthread
	@echo "== radio"; $(OUT)/radio/wifi_radio_test
	$(CXX) $(CXXFLAGS) $(RADIO_INC) -o $(OUT)/radio/weak_hooks_test weak_hooks_check.cpp $(HOSTTEST)/host_test_main.cpp \
	    $(OUT)/radio/wifi_radio.o -lpthread
	@echo "== radio without an entropy gate"; $(OUT)/radio/weak_hooks_test

# --- the entropy gate (radio_entropy.c), with wifi_radio.c, against a model of the chip that fails
# the test on any call the hardware would not allow -------------------------------------------

entropy:
	@mkdir -p $(OUT)/entropy
	$(CC) -std=gnu11 -g -O0 -Wall -Wextra -Wno-unused-parameter -pthread $(RADIO_INC) -I. \
	    -o $(OUT)/entropy/radio_entropy_test radio_entropy_test.c \
	    $(PATH_SW)/wifi/common/radio_entropy.c $(PATH_SW)/wifi/common/wifi_radio.c
	@echo "== entropy"; $(OUT)/entropy/radio_entropy_test

# --- the check on the module's answer to GET_RANDOM (io/wifi/wifi_random.cc), against the headers of
# each module that serves it: raw_u64 (U64 == 1) and u64ctrl (U64 == 2) ----------------------------

random:
	@mkdir -p $(OUT)/random
	$(CXX) -std=gnu++11 -g -O0 -Wall -Wextra -Wno-unused-parameter -DU64=1 -Istub -I$(PATH_SW)/io/wifi \
	    -I$(DIR_raw_u64) -I$(PATH_SW)/wifi/common -o $(OUT)/random/u64 wifi_random_test.cc $(PATH_SW)/io/wifi/wifi_random.cc
	$(CXX) -std=gnu++11 -g -O0 -Wall -Wextra -Wno-unused-parameter -DU64=2 -Istub -I$(PATH_SW)/io/wifi \
	    -I$(DIR_u64ctrl) -I$(PATH_SW)/wifi/common -o $(OUT)/random/u64ctrl wifi_random_test.cc $(PATH_SW)/io/wifi/wifi_random.cc
	@echo "== random, raw_u64"; $(OUT)/random/u64
	@echo "== random, u64ctrl"; $(OUT)/random/u64ctrl

# --- cmd_get_voltages of u64ctrl: a read that fails says so and carries no stale bytes ---------------

voltages:
	@mkdir -p $(OUT)/voltages
	@{ grep -E '^#define UART_CHAN' $(DIR_u64ctrl)/rpc_dispatch.c; $(EXTRACT) -v f=cmd_get_voltages $(DIR_u64ctrl)/rpc_dispatch.c; } > $(OUT)/voltages/voltages_extract.c
	@grep -q cmd_get_voltages $(OUT)/voltages/voltages_extract.c || { echo "wifi tests: cmd_get_voltages not found"; exit 1; }
	$(CC) -std=gnu11 -g -O0 -Wall -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function \
	    -I$(OUT)/voltages -Istub -I$(DIR_u64ctrl) -I$(PATH_SW)/wifi/common -o $(OUT)/voltages/voltages_test voltages_test.c
	@echo "== voltages"; $(OUT)/voltages/voltages_test

clean:
	@rm -rf $(OUT)
