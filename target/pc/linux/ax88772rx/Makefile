#
# Host test of io/usb/ax88772_rx.h: the frames in the USB transfers of an AX88772.
#
#   make test     build and run
#
RESULT  = result
PATH_SW = ../../../../software
CXX     = g++
SRC     = $(PATH_SW)/test/ax88772_rx/ax88772_rx_test.cc
HDR     = $(PATH_SW)/io/usb/ax88772_rx.h

.PHONY: all test clean

all: $(RESULT)/ax88772rx

$(RESULT)/ax88772rx: $(SRC) $(HDR)
	@mkdir -p $(RESULT)
	$(CXX) -std=c++11 -g -O1 -fsanitize=address -Wall -Wextra -I$(PATH_SW)/io/usb -o $@ $(SRC)

test: all
	@env -u LD_PRELOAD $(RESULT)/ax88772rx

clean:
	@rm -rf $(RESULT)
