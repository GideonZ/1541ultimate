CXX ?= g++
CXXFLAGS := -std=c++14 -g -Wall -Istub -I..
OUTPUT_DIR := output
SIDKICK_TEST := $(OUTPUT_DIR)/sidkickModeTest

.PHONY: all sidkick-mode clean

all: sidkick-mode

sidkick-mode:
	mkdir -p $(OUTPUT_DIR)
	$(CXX) $(CXXFLAGS) sidkick_mode_test.cpp -o $(SIDKICK_TEST) && $(SIDKICK_TEST)

clean:
	rm -rf $(OUTPUT_DIR)
