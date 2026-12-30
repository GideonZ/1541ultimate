CC ?= cc
CXX ?= g++
OUTPUT_DIR := output
SW := ../../..
INC := -Istub -I$(SW)/chan_fat/pc -I$(SW)/chan_fat/ff14/source -I$(SW)/filesystem -I$(SW)/components -I$(SW)/filemanager \
	-I$(SW)/infra -I$(SW)/system -I$(SW)/userinterface -I$(SW)/io/usb/tests
# Without the fix the value under test is never assigned: the tests then see what
# was on the stack, which differs between compilers and optimisation levels.
CXXFLAGS := -std=c++14 -g -DRUNS_ON_PC=1 $(INC)
C_SRCS := $(SW)/chan_fat/ff14/source/ff.c $(SW)/chan_fat/ff14/source/ffunicode.c $(SW)/chan_fat/ff14/source/ffsystem.c
SRCS := rel_start_block_test.cpp $(SW)/io/usb/tests/host_test_main.cpp $(SW)/filemanager/file_device.cc \
	$(SW)/filemanager/file_partition.cc $(SW)/filemanager/path.cc $(SW)/filemanager/filemanager.cc \
	$(SW)/filesystem/filesystem_root.cc $(SW)/filesystem/disk.cc $(SW)/filesystem/partition.cc $(SW)/filesystem/blockdev.cc \
	$(SW)/filesystem/blockdev_ram.cc $(SW)/filesystem/diskio.cc $(SW)/filesystem/file_system.cc \
	$(SW)/filesystem/filesystem_fat.cc $(SW)/filesystem/directory.cc $(SW)/filesystem/filesystem_d64.cc \
	$(SW)/filesystem/embedded_d64.cc $(SW)/filesystem/blockdev_file.cc $(SW)/components/pattern.cc \
	$(SW)/components/mystring.cc $(SW)/components/size_str.cc
OBJS := ff.o ffunicode.o ffsystem.o

.PHONY: all rel-start-block rel-start-block-asan

all: rel-start-block

# The start block of a relative file in a disk image that has no data block.
rel-start-block:
	mkdir -p $(OUTPUT_DIR)
	cd $(OUTPUT_DIR) && $(CC) -g -w $(patsubst %,-I../%,$(SW)/chan_fat/pc $(SW)/chan_fat/ff14/source $(SW)/filesystem $(SW)/system) -c $(C_SRCS:%=../%)
	$(CXX) $(CXXFLAGS) $(SRCS) $(OBJS:%=$(OUTPUT_DIR)/%) -o $(OUTPUT_DIR)/relStartBlockTest && $(OUTPUT_DIR)/relStartBlockTest

# It does not free everything it sets up at exit, so leak detection is off.
rel-start-block-asan:
	mkdir -p $(OUTPUT_DIR)/asan
	cd $(OUTPUT_DIR)/asan && $(CC) -g -w -fsanitize=address $(patsubst %,-I../../%,$(SW)/chan_fat/pc $(SW)/chan_fat/ff14/source $(SW)/filesystem $(SW)/system) -c $(C_SRCS:%=../../%)
	$(CXX) $(CXXFLAGS) -fsanitize=address -fno-omit-frame-pointer $(SRCS) $(OBJS:%=$(OUTPUT_DIR)/asan/%) -o $(OUTPUT_DIR)/asan/relStartBlockTest && env -u LD_PRELOAD ASAN_OPTIONS=detect_leaks=0 $(OUTPUT_DIR)/asan/relStartBlockTest
