#
# Host build of the hand-over of the answers to an unattended updater: the
# marker in the update file, and the search for it. Runs anywhere g++ runs.
#
#   make          build
#   make test     build and run
#
PRJ     = updateoptions
RESULT  = result
OUTPUT  = output

PATH_SW = ../../../../software

# The test directory first: its file.h and subsys.h stand in for the real ones.
VPATH   = $(PATH_SW)/test/update_options $(PATH_SW)/filetypes $(PATH_SW)/infra

CPP     = g++
COPTIONS = -std=c++11 -g -O0 -Wall -Wextra -Wno-unused-parameter \
           $(addprefix -I, $(VPATH))

SRCS_CC = update_options_test.cc
OBJS    = $(addprefix $(OUTPUT)/, $(SRCS_CC:%.cc=%.o))

.PHONY: all test clean

all: $(RESULT)/$(PRJ)

$(OUTPUT)/%.o: %.cc
	@mkdir -p $(OUTPUT)
	$(CPP) $(COPTIONS) -c -o $@ $<

$(RESULT)/$(PRJ): $(OBJS)
	@mkdir -p $(RESULT)
	$(CPP) -o $@ $(OBJS)

test: all
	@$(RESULT)/$(PRJ)

clean:
	@rm -rf $(OUTPUT) $(RESULT)
