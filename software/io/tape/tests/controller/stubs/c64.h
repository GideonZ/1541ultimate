#ifndef TAPE_CONTROLLER_TEST_C64_H
#define TAPE_CONTROLLER_TEST_C64_H
#include <stdint.h>
#define CAPAB_C2N_STREAMER 0x00000080
uint32_t getFpgaCapabilities(void);
class C64
{
public:
    static C64 *getMachine() { static C64 machine; return &machine; }
    void setButtonPushed(void) { }
};
#endif
