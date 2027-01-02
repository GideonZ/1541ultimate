CC ?= cc
CXX ?= g++
OUTPUT_DIR := output
INC := -Istub -I../../chan_fat/pc -I../../chan_fat/ff14/source -I.. -I../../components -I../../filemanager -I../../infra -I../../system \
	-I../../userinterface -I../../io/usb/tests
FF_INC := ../../chan_fat/pc ../../chan_fat/ff14/source .. ../../system
CXXFLAGS := -std=c++14 -g -DRUNS_ON_PC=1 $(INC)
C_SRCS := ../../chan_fat/ff14/source/ff.c ../../chan_fat/ff14/source/ffunicode.c ../../chan_fat/ff14/source/ffsystem.c
SRCS := image_dir_full_test.cpp exfat_large_file_test.cpp ../../io/usb/tests/host_test_main.cpp ../../filemanager/file_device.cc ../../filemanager/file_partition.cc \
	../../filemanager/path.cc ../../filemanager/filemanager.cc ../filesystem_root.cc ../disk.cc ../partition.cc ../blockdev.cc \
	../blockdev_ram.cc ../diskio.cc ../file_system.cc ../filesystem_fat.cc ../directory.cc ../filesystem_d64.cc ../embedded_d64.cc \
	../blockdev_file.cc ../../components/pattern.cc ../../components/mystring.cc ../../components/size_str.cc

.PHONY: all image-dir-full image-dir-full-asan

all: image-dir-full

# Creating a file or a directory in a disk image directory that is full, and files over 4 GB.
image-dir-full:
	mkdir -p $(OUTPUT_DIR)
	cd $(OUTPUT_DIR) && $(CC) -g -w $(FF_INC:%=-I../%) -c $(C_SRCS:%=../%)
	$(CXX) $(CXXFLAGS) $(SRCS) $(OUTPUT_DIR)/ff.o $(OUTPUT_DIR)/ffunicode.o $(OUTPUT_DIR)/ffsystem.o -o $(OUTPUT_DIR)/imageDirFullTest && $(OUTPUT_DIR)/imageDirFullTest

# It does not free everything it sets up at exit, so leak detection is off.
image-dir-full-asan:
	mkdir -p $(OUTPUT_DIR)/asan
	cd $(OUTPUT_DIR)/asan && $(CC) -g -w -fsanitize=address $(FF_INC:%=-I../../%) -c $(C_SRCS:%=../../%)
	$(CXX) $(CXXFLAGS) -fsanitize=address -fno-omit-frame-pointer $(SRCS) $(OUTPUT_DIR)/asan/ff.o $(OUTPUT_DIR)/asan/ffunicode.o $(OUTPUT_DIR)/asan/ffsystem.o -o $(OUTPUT_DIR)/asan/imageDirFullTest && env -u LD_PRELOAD ASAN_OPTIONS=detect_leaks=0 $(OUTPUT_DIR)/asan/imageDirFullTest
