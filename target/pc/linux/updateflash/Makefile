#
# Host build of the image writing of the updaters (io/flash/prog_flash.cc and
# application/update_u2p/flash_with_retry.h) against a flash that can be told to fail.
#
#   make test     build and run, with AddressSanitizer (env -u LD_PRELOAD: it has to be loaded first)
#
RESULT  = result
PATH_SW = ../../../../software
TESTDIR = $(PATH_SW)/test/update_flash
CXX     = g++
# prog_flash.cc keeps addresses in an int: fine for a difference, but g++ has to be told
CXXOPTIONS = -std=gnu++14 -g -O0 -w -fsanitize=address -fpermissive -I$(TESTDIR)/stubs -I$(PATH_SW)/io/flash -I$(PATH_SW)/system -I$(PATH_SW)/components -I$(PATH_SW)/application/update_u2p
SRCS    = $(PATH_SW)/io/flash/prog_flash.cc $(TESTDIR)/update_flash_test.cc
DEPS    = $(PATH_SW)/application/update_u2p/flash_with_retry.h $(wildcard $(TESTDIR)/stubs/*.h)

.PHONY: all test clean

all: $(RESULT)/updateflash

$(RESULT)/updateflash: $(SRCS) $(DEPS)
	@mkdir -p $(RESULT)
	$(CXX) $(CXXOPTIONS) -o $@ $(SRCS)

test: all
	@env -u LD_PRELOAD $(RESULT)/updateflash

clean:
	@rm -rf $(RESULT)
