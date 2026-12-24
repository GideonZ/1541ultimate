# The drive suite of ../iecdrive under AddressSanitizer, which turns a use after free or a
# double free in the drive into an immediate report, and reports leaks at exit. Run it from
# this directory.
include ../iecdrive/Makefile

OPTIONS := $(OPTIONS) -fsanitize=address -fno-omit-frame-pointer
LIBS := $(LIBS) -fsanitize=address
