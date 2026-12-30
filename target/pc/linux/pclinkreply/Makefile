#
# Host test of io/c64/pclink_reply.h: how the replies of the PC are passed on to the IDE64.
#
#   make test     build and run
#
RESULT  = result
PATH_SW = ../../../../software
CXX     = g++
SRC     = $(PATH_SW)/test/pclink_reply/pclink_reply_test.cc
HDR     = $(PATH_SW)/io/c64/pclink_reply.h

.PHONY: all test clean

all: $(RESULT)/pclinkreply

$(RESULT)/pclinkreply: $(SRC) $(HDR)
	@mkdir -p $(RESULT)
	$(CXX) -std=c++11 -g -O1 -Wall -Wextra -I$(PATH_SW)/io/c64 -o $@ $(SRC)

test: all
	@$(RESULT)/pclinkreply

clean:
	@rm -rf $(RESULT)
