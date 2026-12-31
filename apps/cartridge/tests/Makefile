# Host test of the cartridge app: the whole app against simulated cartridges.
#
#   make -C apps/cartridge/tests

CC        = gcc
CXX       = g++
SW        = ../../../software
HOST_TEST = ../../../software/io/usb/tests
BUILD     = build
INC       = -I$(SW)/app_loader -I$(SW)/appsdk/include
APP_SRC   = main ui_shim cart_base cart_screen cart_dumper cart_writer cart_inspector eapi_drivers
APP_OBJ   = $(APP_SRC:%=$(BUILD)/%.o)

all: $(BUILD)/cartridge_test
	./$(BUILD)/cartridge_test

$(BUILD)/%.o: ../src/%.c $(wildcard ../src/*.h) $(SW)/app_loader/app_api.h
	@mkdir -p $(BUILD)
	$(CC) -g -O1 -fno-builtin -D_FORTIFY_SOURCE=0 -Wall -Wno-attributes -Wno-unknown-pragmas $(INC) -c $< -o $@

$(BUILD)/cartridge_test: cartridge_test.cpp $(APP_OBJ)
	$(CXX) -std=gnu++11 -g -O1 -Wall $(INC) -I$(HOST_TEST) $^ $(HOST_TEST)/host_test_main.cpp -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
