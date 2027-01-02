/*
 * app_c64.cc
 *
 * App loader: the 'c64' table, access to the bus of the stopped C64 and to the cartridge in its port.
 */

#include "app_c64.h"
#include "c64.h"
#include "u64.h"

// Registers changed by cart_setup_bus
static struct
{
    bool valid;
    uint8_t bridge;
    uint8_t internal;
    uint8_t external;
    uint8_t serve_control;
    uint8_t memonly;
    uint8_t mode;
    uint8_t cpu_ddr;
    uint8_t cpu_port;
} saved;

static uint8_t c64_peek(uint16_t addr) { return C64_PEEK(addr); }

static void c64_poke(uint16_t addr, uint8_t value) { C64_POKE(addr, value); }

static int c64_read(uint16_t addr, void *dest, int len)
{
    if (!dest || (len < 0) || (len > 0x10000 - addr)) {
        return U2P_ERR_ARG;
    }
    for (int i = 0; i < len; i++) {
        ((uint8_t *)dest)[i] = C64_PEEK(addr + i);
    }
    return len;
}

static uint8_t cart_detect(void) { return U64_CART_DETECT & 0x03; }

static int cart_preference(void) { return C64::getMachine()->get_cfg_value(CFG_C64_CART_PREF); }

static void cart_setup_bus(void)
{
    if (saved.valid) {
        return;
    }
    saved.bridge = C64_BUS_BRIDGE;
    saved.internal = C64_BUS_INTERNAL;
    saved.external = C64_BUS_EXTERNAL;
    saved.serve_control = C64_SERVE_CONTROL;
    saved.memonly = C64_DMA_MEMONLY;
    saved.mode = C64_MODE;
    saved.cpu_ddr = C64_PEEK(0);
    saved.cpu_port = C64_PEEK(1);
    saved.valid = true;

    C64_DMA_MEMONLY = 0; // access the memory map of the C64, not only its RAM
    C64_SERVE_CONTROL = saved.serve_control | SERVE_WHILE_STOPPED;
    C64_BUS_BRIDGE = 0x03;
    C64_BUS_INTERNAL = 0;
    C64_BUS_EXTERNAL = 0x0F;
    C64_POKE(0, 0x2F);
    C64_POKE(1, 0x37);
}

static void cart_restore_bus(void)
{
    if (!saved.valid) {
        return;
    }
    C64_MODE = saved.mode;
    C64_POKE(0, saved.cpu_ddr);
    C64_POKE(1, saved.cpu_port);
    C64_BUS_BRIDGE = saved.bridge;
    C64_BUS_INTERNAL = saved.internal;
    C64_BUS_EXTERNAL = saved.external;
    C64_SERVE_CONTROL = saved.serve_control;
    C64_DMA_MEMONLY = saved.memonly;
    saved.valid = false;
}

static void cart_mode(uint8_t mode) { C64_MODE = mode; }

void app_c64_release(void) { cart_restore_bus(); }

const u2p_c64_api_t app_c64_table = {
    sizeof(u2p_c64_api_t), c64_peek,       c64_poke,         c64_read,  cart_detect,
    cart_preference,       cart_setup_bus, cart_restore_bus, cart_mode,
};
