#
# Host test of u64/caseled.h: the case LEDs, written by the settings and by a timer.
#
#   make test     build and run
#
RESULT  = result
PATH_SW = ../../../../software
CXX     = g++
SRC     = $(PATH_SW)/test/caseled/caseled_test.cc
HDR     = $(PATH_SW)/u64/caseled.h

.PHONY: all test clean

all: $(RESULT)/caseled

$(RESULT)/caseled: $(SRC) $(HDR)
	@mkdir -p $(RESULT)
	$(CXX) -std=c++11 -g -O0 -Wall -I$(PATH_SW)/u64 -o $@ $(SRC)

test: all
	@$(RESULT)/caseled

clean:
	@rm -rf $(RESULT)
