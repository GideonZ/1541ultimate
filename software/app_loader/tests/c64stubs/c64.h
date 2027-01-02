// Registers and bus of the C64 for the host test: plain memory.
#pragma once
#include <stdint.h>

extern uint8_t c64_bus[0x10000];
extern uint8_t c64_regs[8];

#define C64_PEEK(x) (c64_bus[(x)])
#define C64_POKE(x, y) c64_bus[(x)] = y;
#define C64_MODE c64_regs[0]
#define C64_SERVE_CONTROL c64_regs[1]
#define SERVE_WHILE_STOPPED 0x01
#define CFG_C64_CART_PREF 0xCE

struct C64
{
    static C64 *getMachine(void)
    {
        static C64 machine;
        return &machine;
    }
    int get_cfg_value(uint8_t id) { return (id == CFG_C64_CART_PREF) ? 2 : -1; }
};
