# Host test of the TapePlayer task in io/tape/tape_controller.cc. It is kept apart from the tests
# one directory up, which replace the tape player by a stand-in. The code under test is compiled
# as it is in the tree; the stand-ins here and in ../stubs take the place of the RTOS, the
# registers, the configuration store and the file manager.
CXX ?= g++
SW := ../../../..
TAPE := $(SW)/io/tape
CXXFLAGS := -std=c++14 -g -DRUNS_ON_PC -Wno-format -Wno-macro-redefined -Wno-nontrivial-memcall -include stubs/host_regs.h \
	-Istubs -I$(TAPE) -I../stubs -I$(SW)/io/usb/tests -I$(SW)/components -I$(SW)/filesystem \
	-I$(SW)/filemanager -I$(SW)/infra -I$(SW)/system -I$(SW)/userinterface -I$(SW)/portable/riscv \
	-I$(SW)/httpd/c-version/lib -I$(SW)/io/stream
SOURCES := tape_controller_test.cpp $(TAPE)/tape_controller.cc $(SW)/components/mystring.cc \
	$(SW)/io/usb/tests/host_test_main.cpp

.PHONY: all
all: output/tape_controller_test
	./output/tape_controller_test

output/tape_controller_test: $(SOURCES) $(TAPE)/tape_controller.h $(SW)/infra/subsys.h $(wildcard stubs/*.h ../stubs/*.h) Makefile
	mkdir -p output
	$(CXX) $(CXXFLAGS) $(SOURCES) -o $@
