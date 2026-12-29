#
# Host test of the check for damaged updates (application/update_u2p/check_update.h)
# against the values of tools/checksum.c.
#
#   make test     build and run
#
RESULT  = result
ROOT    = ../../../..
TESTDIR = $(ROOT)/software/test/check_update
HEADER  = $(ROOT)/software/application/update_u2p/check_update.h
ROM1    = $(ROOT)/roms/1541.bin
ROM2    = $(ROOT)/roms/snds1541.bin

.PHONY: all test clean

all: $(RESULT)/checkupdate

$(RESULT)/checksum: $(ROOT)/tools/checksum.c
	@mkdir -p $(RESULT)
	$(CC) -std=gnu99 -O2 -w -o $@ $<

$(RESULT)/checksums.h: $(RESULT)/checksum $(ROM1) $(ROM2)
	$(RESULT)/checksum $(ROM1) $(RESULT)/1.chk
	$(RESULT)/checksum $(ROM2) $(RESULT)/2.chk
	cat $(RESULT)/1.chk $(RESULT)/2.chk >$@

$(RESULT)/checkupdate: $(TESTDIR)/check_update_test.cc $(HEADER) $(RESULT)/checksums.h
	$(CXX) -std=gnu++14 -g -O2 -Wall -I$(RESULT) -I$(dir $(HEADER)) -o $@ $<

test: all
	@$(RESULT)/checkupdate $(ROM1) $(ROM2)

clean:
	@rm -rf $(RESULT)
