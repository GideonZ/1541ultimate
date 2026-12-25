// Puts the tape playback registers of system/iomap.h into plain memory. Included by the
// compiler ahead of every source file of this test.
#ifndef TAPE_CONTROLLER_TEST_HOST_REGS_H
#define TAPE_CONTROLLER_TEST_HOST_REGS_H
#include <stdint.h>
extern uint8_t c2n_play_regs[0x1000];
#define IOBASE ((uintptr_t)c2n_play_regs - 0xA0000)
#endif
