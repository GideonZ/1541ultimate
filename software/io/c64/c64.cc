/*
 * c64.cc
 *
 * Written by 
 *    Gideon Zweijtzer <info@1541ultimate.net>
 *    Daniel Kahlin <daniel@kahlin.net>
 *
 *  This file is part of the 1541 Ultimate-II application.
 *  Copyright (C) 2007-2021 Gideon Zweijtzer <info@1541ultimate.net>
 *  Copyright (C) 2011 Daniel Kahlin <daniel@kahlin.net>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "integer.h"
#include "dump_hex.h"
#include "c64.h"
#include "monitor_init.h"
#include "raster_wait.h"
#include "u64.h"
#include "c64_crt.h"
#include "flash.h"
#include "keyboard_c64.h"
#include "config.h"
#if U64
#include "u64_machine.h"
#endif

#if U64
// Pristine FPGA ROM-image snapshot + dirty flag: a warm-reset safety net so a
// debug BRK trap left in the volatile ROM buffers (U64_*_BASE) can't survive
// into the next boot. Re-applied during reset; unrelated to flash/firmware.
namespace {
    uint8_t s_pristine_kernal[8192];
    uint8_t s_pristine_basic[8192];
    bool s_pristine_rom_valid = false;
}

// The FPGA ROM-image apertures must be copied byte-by-byte through volatile
// pointers (block memcpy reads back zeros here), matching the snapshot path in
// u64_memory_backend.cc.
static void copy_rom_aperture_in(uint8_t *dst, volatile uint8_t *src, unsigned len)
{
    for (unsigned i = 0; i < len; i++) dst[i] = src[i];
}
static void copy_rom_aperture_out(volatile uint8_t *dst, const uint8_t *src, unsigned len)
{
    for (unsigned i = 0; i < len; i++) dst[i] = src[i];
}
static bool rom_aperture_differs(volatile uint8_t *live, const uint8_t *snap,
                                 unsigned len)
{
    for (unsigned i = 0; i < len; i++) if (live[i] != snap[i]) return true;
    return false;
}
static bool buffer_all_zero(const uint8_t *p, unsigned len)
{
    for (unsigned i = 0; i < len; i++) if (p[i]) return false;
    return true;
}

static void capture_pristine_rom_image(void)
{
    // Only BASIC and KERNAL are healed: a stale debug BRK there executes during
    // boot and wedges the machine. CHAR ROM is never executed, so a leaked CHAR
    // patch is cosmetic and left to the normal per-session restore instead.
    copy_rom_aperture_in(s_pristine_basic,  (volatile uint8_t *)U64_BASIC_BASE,   sizeof(s_pristine_basic));
    copy_rom_aperture_in(s_pristine_kernal, (volatile uint8_t *)U64_KERNAL_BASE,  sizeof(s_pristine_kernal));
    // Only trust the snapshot if the KERNAL image actually read back (guards
    // against a bad capture ever being restored as a zeroed, unbootable ROM).
    s_pristine_rom_valid = !buffer_all_zero(s_pristine_kernal, sizeof(s_pristine_kernal));
}

static void restore_pristine_rom_image(void)
{
    if (!s_pristine_rom_valid) {
        return;
    }
    // Compare rather than track a dirty flag: a flag could go stale if a byte
    // reached the aperture by any path other than the debugger's own patch. A
    // legitimate runtime ROM replacement isn't clobbered because enable_kernal()
    // and init_system_roms() retake the snapshot when they load one.
    if (!rom_aperture_differs((volatile uint8_t *)U64_KERNAL_BASE, s_pristine_kernal,
                              sizeof(s_pristine_kernal)) &&
        !rom_aperture_differs((volatile uint8_t *)U64_BASIC_BASE, s_pristine_basic,
                              sizeof(s_pristine_basic))) {
        return;
    }
    printf("C64: ROM image differed from the loaded one; restoring\n");
    copy_rom_aperture_out((volatile uint8_t *)U64_BASIC_BASE,   s_pristine_basic,  sizeof(s_pristine_basic));
    copy_rom_aperture_out((volatile uint8_t *)U64_KERNAL_BASE,  s_pristine_kernal, sizeof(s_pristine_kernal));
}

// Callable from the monitor's debug session so the volatile ROM image is handed
// back when debugging ends, rather than staying patched until something resets
// the machine. Declared weak in monitor_init.h and left undefined on targets
// without a ROM aperture, where the callers skip it on the null check.
extern "C" void u64_restore_pristine_rom_image(void)
{
    restore_pristine_rom_image();
}
#endif

#ifndef CMD_IF_SLOT_BASE
#define CMD_IF_SLOT_BASE       *((volatile uint8_t *)(CMD_IF_BASE + 0x0))
#define CMD_IF_SLOT_ENABLE     *((volatile uint8_t *)(CMD_IF_BASE + 0x1))
#endif

#ifndef NO_FILE_ACCESS
#include "filemanager.h"
#include "FreeRTOS.h"
#include "task.h"
#include "filetype_crt.h"
#include "modem.h"
#endif

#ifndef RECOVERYAPP
extern bool connectedToU64;
#endif

/* Configuration */
static const char *reu_size[] = { "128 KB", "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB" };
static const char *reu_offset[] = { "0 KB", "128 KB", "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB" };
static const char *buttons[] = { "Reset|Menu|Freezer", "Freezer|Menu|Reset" };
static const char *timing1[] = { "20ns", "40ns", "60ns", "80ns", "100ns", "120ns", "140ns", "160ns", "180ns", "200ns", "220ns", "240ns", "260ns", "280ns", "300ns", "320ns" };
static const char *timing2[] = { "16ns", "32ns", "48ns", "64ns",  "80ns",  "96ns", "112ns", "128ns", "144ns", "160ns", "176ns", "192ns", "208ns", "224ns", "240ns", "256ns" };
static const char *timing3[] = { "15ns", "30ns", "45ns", "60ns", "75ns", "90ns", "105ns", "120ns" };
static const char *cartmodes[] = { "Auto", "Internal", "External", "Manual" };
static const char *bus_modes[] = { "Quiet", "Writes", "Dynamic", "Dyn. & Writes", "Compatibility" };
static const uint8_t bus_mode_values[] = { 0x00, 0x01, 0x02, 0x03, 0x05 }; // Compatibility has write also enabled
static const char *bus_sharing[] = { "Internal", "External", "Both" };
static const char *en_dis_geo[] = { "Disabled", "Enabled", "GeoRAM Mode" };

struct t_cfg_definition c64_config[] = {
    { CFG_C64_CART_CRT,    CFG_TYPE_STRFUNC,"Cartridge",                  "%s", (const char **)C64 :: list_crts,  0, 30, (int)"" },
#if U64
    { CFG_C64_CART_PREF,   CFG_TYPE_ENUM, "Cartridge Preference",         "%s", cartmodes,  0,  3, 0 },
    { CFG_BUS_MODE,        CFG_TYPE_ENUM, "Bus Operation Mode",           "%s", bus_modes,    0,  4, 0 },
    { CFG_BUS_SHARING_ROM, CFG_TYPE_ENUM, "Bus Sharing - ROMs",           "%s", bus_sharing,  0,  2, 2 },
    { CFG_BUS_SHARING_IO1, CFG_TYPE_ENUM, "Bus Sharing - I/O1",           "%s", bus_sharing,  0,  2, 2 },
    { CFG_BUS_SHARING_IO2, CFG_TYPE_ENUM, "Bus Sharing - I/O2",           "%s", bus_sharing,  0,  2, 2 },
    { CFG_BUS_SHARING_IRQ, CFG_TYPE_ENUM, "Bus Sharing - Interrupts",     "%s", bus_sharing,  0,  2, 2 },
#endif
    { CFG_C64_FASTRESET, CFG_TYPE_ENUM,   "Fast Reset",                   "%s", en_dis,     0,  1, 0 },
#if U64
    { CFG_C64_KERNFILE, CFG_TYPE_STRFUNC, "Kernal ROM",                   "%s", (const char **)C64 :: list_kernals, 0, 30, (int)"kernal.bin" },
    { CFG_C64_BASIFILE, CFG_TYPE_STRFUNC, "Basic ROM",                    "%s", (const char **)C64 :: list_basics, 0, 30, (int)"basic.bin" },
    { CFG_C64_CHARFILE, CFG_TYPE_STRFUNC, "Char ROM",                     "%s", (const char **)C64 :: list_chars, 0, 30, (int)"chars.bin" },
#else
    { CFG_C64_KERNFILE, CFG_TYPE_STRFUNC, "Alternate Kernal",             "%s", (const char **)C64 :: list_kernals, 0, 30, (int)"" },
#endif
    { CFG_C64_REU_EN,   CFG_TYPE_ENUM,   "RAM Expansion Unit",           "%s", en_dis_geo, 0,  2, 0 },
    { CFG_C64_REU_SIZE, CFG_TYPE_ENUM,   "REU Size",                     "%s", reu_size,   0,  7, 4 },
    { CFG_C64_REU_PRE,  CFG_TYPE_ENUM,   "REU Preload",                  "%s", en_dis,     0,  1, 0 },
    { CFG_C64_REU_IMG,  CFG_TYPE_STRING, "REU Preload Image",            "%s", NULL,       0, 31, (int)"/Usb0/preload.reu" },
    { CFG_C64_REU_OFFS, CFG_TYPE_ENUM,   "REU Preload Offset",           "%s", reu_offset, 0,  8, 0 }, 
    { CFG_C64_MAP_SAMP, CFG_TYPE_ENUM,   "Map Ultimate Audio $DF20-DFFF","%s", en_dis,     0,  1, 0 },
    { CFG_C64_DMA_ID,   CFG_TYPE_VALUE,  "DMA Load Mimics ID:",          "%d", NULL,       8, 31, 8 },
#ifndef U64
    { CFG_C64_SWAP_BTN, CFG_TYPE_ENUM,   "Button order",                 "%s", buttons,    0,  1, 1 },
#endif
#if CLOCK_FREQ == 62500000
    { CFG_C64_TIMING,   CFG_TYPE_ENUM,   "CPU Addr valid after PHI2",    "%s", timing2,    0,  15, 6 },
    { CFG_C64_TIMING1,  CFG_TYPE_ENUM,   "CPU Addr valid after PHI1",    "%s", timing2,    0,  15, 6 },
    { CFG_SERVE_PHI1,   CFG_TYPE_ENUM,   "Force 2 MHz support",          "%s", en_dis,     0,  1, 0 },
//    { CFG_MEASURE_MODE, CFG_TYPE_ENUM,   "Enable timing measurement",    "%s", en_dis,     0,  1, 0 },
    { CFG_KERNAL_SHADOW,CFG_TYPE_ENUM,   "Kernal Shadow RAM",            "%s", en_dis,     0,  1, 1 },
    { CFG_C64_PHI2_REC, CFG_TYPE_ENUM,   "PHI2 edge recovery",           "%s", en_dis,     0,  1, 0 },
#elif CLOCK_FREQ == 50000000
    { CFG_C64_TIMING,   CFG_TYPE_ENUM,   "CPU Addr valid after PHI2",    "%s", timing1,    0,  15, 4 },
    { CFG_C64_TIMING1,  CFG_TYPE_ENUM,   "CPU Addr valid after PHI1",    "%s", timing1,    0,  15, 4 },
    { CFG_SERVE_PHI1,   CFG_TYPE_ENUM,   "Force 2 MHz support",          "%s", en_dis,     0,  1, 0 },
//    { CFG_MEASURE_MODE, CFG_TYPE_ENUM,   "Enable timing measurement",    "%s", en_dis,     0,  1, 0 },
    { CFG_KERNAL_SHADOW,CFG_TYPE_ENUM,   "Kernal Shadow RAM",            "%s", en_dis,     0,  1, 1 },
    { CFG_C64_PHI2_REC, CFG_TYPE_ENUM,   "PHI2 edge recovery",           "%s", en_dis,     0,  1, 0 },
#endif
    { CFG_CMD_ENABLE,   CFG_TYPE_ENUM,   "Command Interface",            "%s", en_dis,     0,  1, 0 },
//    { CFG_CMD_ALLOW_WRITE, CFG_TYPE_ENUM,   "UltiDOS: Allow SetDate",    "%s", en_dis,     0,  1, 0 },
#if DEVELOPER > 0
    { CFG_C64_DO_SYNC,  CFG_TYPE_ENUM,   "Perform VIC sync at DMA RUN",  "%s", en_dis,     0,  1, 0 },
#endif
    { CFG_TYPE_END,     CFG_TYPE_END,    "", "", NULL, 0, 0, 0 }         
};

extern uint8_t _chars_bin_start;

static unsigned char fastresetPatch[] = { 0xa2, 0x00, 0xa0, 0xa0, 0xad, 0x00, 0x80, 0x49, 0xff, 0x8d, 0x00, 0x80, 0xcd, 0x00, 0x80, 0xf0, 0x02, 0xa0, 0x80, 0x4c, 0x8c, 0xfd };
static unsigned char fastresetOrg[] =   { 0xe6, 0xc2, 0xb1, 0xc1, 0xaa, 0xa9, 0x55, 0x91, 0xc1, 0xd1, 0xc1, 0xd0, 0x0f, 0x2a, 0x91, 0xc1, 0xd1, 0xc1, 0xd0, 0x08, 0x8a, 0x91, 0xc1, 0xc8, 0xd0, 0xe8, 0xf0, 0xe4, 0x98, 0xaa, 0xa4, 0xc2, 0x18, 0x20, 0x2D, 0xfe, 0xa9, 0x08, 0x8d, 0x82, 0x02, 0xa9, 0x04, 0x8d, 0x88, 0x02, 0x60 };

C64::C64()
{
    ownershipLock = xSemaphoreCreateRecursiveMutex();
    flash = get_flash();

    register_store(0x43363420, "C64 and Cartridge Settings", c64_config);
    cfg->set_alt_name("Cartridge and ROM Settings");
    cfg->set_sort_order(SORT_ORDER_CFG_MEM);

#ifdef U64
    cfg->set_change_hook(CFG_C64_CART_PREF, C64::setCartPref);
    setCartPrefUI(cfg->find_item(CFG_C64_CART_PREF));
#endif

    setup_config_menu();

    char_set = (uint8_t *) &_chars_bin_start;
    keyb = new Keyboard_C64(this, &CIA1_DPB, &CIA1_DPA, &CIA1_DPA);
    screen = new Screen_MemMappedCharMatrix((char *) C64_SCREEN, (char *) C64_COLORRAM, 40, 25);

    C64_STOP_MODE = STOP_COND_FORCE;
    C64_MODE = MODE_NORMAL;
    isFrozen = false;
    keyboardScanAllowed = false;
    dmaModeWindow = 0;
    nmi_on_resume = false;
    cpu_port_captured = false;
    captured_cpu_port = 0;
    captured_cpu_ddr = 0;
    cpu_port_capture_unavailable = false;
    cpu_port_capture_failures = 0;
    frozen_mode = MODE_NORMAL;
    backupIsValid = false;
    frozen_cia2_porta_changed = false;
    buttonPushSeen = false;
    client = 0;
    available = false;
    clear_cart_definition(&current_cart_def);

#ifndef U64
#ifdef OS
    if (!phi2_present()) {
        printf("No PHI2 clock detected.. Stand alone mode. Stopped = %d\n", C64_STOP);
        xTaskCreate(C64 :: init_poll_task, "C64 Init poll task", 500, this, PRIO_BACKGROUND, NULL);
    }
#endif
#else
    if (!phi2_present()) {
        printf("U64, and no PHI2?  Something is seriously wrong!!\n");
    }
#endif
}

int C64 :: setCartPref(ConfigItem *item) // also set store update
{
    if (!item) {
        return 0;
    }
    item->store->set_need_effectuate();
    return setCartPrefUI(item);
}

int C64 :: setCartPrefUI(ConfigItem *item)
{
    if (!item) {
        return 0;
    }
    // This is only a UI thing
    if (item->getValue() == 3) { // If manual, enable the other settings
        item->store->enable(CFG_BUS_SHARING_ROM);
        item->store->enable(CFG_BUS_SHARING_IO1);
        item->store->enable(CFG_BUS_SHARING_IO2);
        item->store->enable(CFG_BUS_SHARING_IRQ);
    } else {
        item->store->disable(CFG_BUS_SHARING_ROM);
        item->store->disable(CFG_BUS_SHARING_IO1);
        item->store->disable(CFG_BUS_SHARING_IO2);
        item->store->disable(CFG_BUS_SHARING_IRQ);
    }
    return 1;
}

void C64 :: init(void)
{
    effectuate_registered_settings();

    if (getFpgaCapabilities() & CAPAB_ULTIMATE64) {
        init_system_roms();
        init_cartridge();
    } else if (strlen(cfg->get_string(CFG_C64_CART_CRT)) || strlen(cfg->get_string(CFG_C64_KERNFILE)) || cfg->get_value(CFG_C64_REU_EN) == 2 || is_in_reset()) {
        init_cartridge();
    }
    available = true;
}

bool C64 :: is_stopped(void)
{
    return ((C64_STOP & C64_HAS_STOPPED) == C64_HAS_STOPPED);
}

void C64 :: start(void)
{
    C64_STOP = 0;
}

#ifdef OS
void C64 :: init_poll_task(void *a)
{
    C64 *obj = (C64 *)a;
    while(!phi2_present()) {
        ioWrite8(UART_DATA, '\\');
        vTaskDelay(100);
    }
    obj->init();
    obj->start(); // assumed that this will only happen on a U2/U2+ inside a U64
    vTaskDelete(NULL);
}
#endif

C64::~C64()
{
    if (isFrozen) {
        keyboardScanAllowed = false;
        restore_io();
        resume();
        isFrozen = false;
    }

    delete keyb;

    if (screen)
        delete screen;
}

void C64 :: resetConfigInFlash(int page)
{
    // deprecated
}

C64 *C64 :: getMachine(void)
{
    static C64 *c64 = NULL;
    if (!c64) {
#if U64
        c64 = new U64Machine();
#else
        c64 = new C64();
#endif
    }
    return c64;
}

void C64::effectuate_settings(void)
{
    // this function will set the parameters that can be switched while the machine is running
    // init_cartridge is called only at reboot, and will cause the C64 to reset.
    C64_SWAP_CART_BUTTONS = cfg->get_value(CFG_C64_SWAP_BTN);

#if U64
    ConfigureU64SystemBus();
#endif
    set_emulation_flags();
}


void C64::set_rom_config(uint8_t idx, const char *fname)
{
    switch(idx) {
    case 0:
        cfg->set_string(CFG_C64_KERNFILE, fname);
        break;
    case 1:
        cfg->set_string(CFG_C64_BASIFILE, fname);
        break;
    case 2:
        cfg->set_string(CFG_C64_CHARFILE, fname);
        break;
    case 3:
        cfg->set_string(CFG_C64_CART_CRT, fname);
    }

    cfg->write();
    if (idx < 3) {
        init_system_roms();
    }
}

void C64::set_emulation_flags(void)
{
    cart_def *def = &current_cart_def;

    C64_REU_ENABLE = 0;
    C64_SAMPLER_ENABLE = 0;
    if (getFpgaCapabilities() & CAPAB_COMMAND_INTF) {
        CMD_IF_SLOT_ENABLE = 0;
    }

    C64_REU_SIZE = cfg->get_value(CFG_C64_REU_SIZE);
    if (cfg->get_value(CFG_C64_REU_EN) == 1) {
        C64_REU_ENABLE = 1;
    }
    if (getFpgaCapabilities() & CAPAB_SAMPLER) {
        printf("Sampler found in FPGA... IO map: ");
        if (cfg->get_value(CFG_C64_MAP_SAMP)) {
            printf("Enabled!\n");
            C64_SAMPLER_ENABLE = 1;
        } else {
            printf("disabled.\n");
        }
    }
    if (getFpgaCapabilities() & CAPAB_COMMAND_INTF) {
        int choice = cfg->get_value(CFG_CMD_ENABLE);
        CMD_IF_SLOT_ENABLE = !!choice;
        CMD_IF_SLOT_BASE = 0x47; // $$DF1C
    }

#if U64
    C64_PHI2_EDGE_RECOVER = 0;
    C64_TIMING_ADDR_VALID = 0xBB;
#else
    uint8_t edge = cfg->get_value(CFG_C64_PHI2_REC) | (cfg->get_value(CFG_SERVE_PHI1) << 2); // | (cfg->get_value(CFG_MEASURE_MODE) << 1) | 
    C64_PHI2_EDGE_RECOVER = edge;
    if (cfg->get_value(CFG_C64_TIMING1) >= 0) {
        uint8_t byte = cfg->get_value(CFG_C64_TIMING) | (cfg->get_value(CFG_C64_TIMING1) << 4);
        printf("Writing %b to timing register. %d/%d/%d\n", byte, cfg->get_value(CFG_C64_TIMING), cfg->get_value(CFG_C64_TIMING1), cfg->get_value(CFG_SERVE_PHI1));
        C64_TIMING_ADDR_VALID = byte;
    } else {
        C64_TIMING_ADDR_VALID = cfg->get_value(CFG_C64_TIMING);
    }
#endif
    printf("Cartridge registers:\n");
    dump_hex(((uint8_t *)(C64_CARTREGS_BASE + 0x0)), 16);
}

bool C64::exists(void)
{
    if (phi2_present()) {
        return true;
    }
    C64_STOP_MODE = STOP_COND_FORCE;
    C64_MODE = MODE_NORMAL;
    C64_STOP = 0;
    return false;
}

void C64::determine_d012(void)
{
    uint8_t b;
    // pre-condition: C64 is already in the stopped state, and IRQ registers have already been saved
    //                C64 IRQn to SD-IRQ is not enabled.

    VIC_REG(26) = 0x01; // interrupt enable = raster only
    VIC_REG(25) = 0x81; // clear raster interrupts

    // poll until VIC interrupt occurs

    vic_d012 = 0;
    vic_d011 = 0;

    // A compare on a line that exists matches within one frame (20 ms PAL, 17 ms NTSC),
    // so 22 ms (one partial and 21 whole 1 ms ticks) is enough; menu entry waits for it.
    b = 0;
    while (!(VIC_REG(25) & 0x81)) {
        if (!ioRead8(ITU_TIMER)) {
            ioWrite8(ITU_TIMER, 200);
            b++;
            if (b == 22)
                break;
        }
    }

    if (b < 22) {
        vic_d012 = VIC_REG(18); // d012
        vic_d011 = VIC_REG(17); // d011
    } else {
        // No match in a whole frame: the compare is past the last line, so it never fires.
        // Keep it that way rather than putting back whatever line the raster is on.
        vic_d012 = 0xFF;
        vic_d011 = VIC_REG(17) | 0x80;
    }

    VIC_REG(26) = 0x00; // disable interrutps
    VIC_REG(25) = 0x81; // clear raster interrupt
}

void C64 :: goUltimax(void)
{
    C64_MODE = MODE_ULTIMAX;
}

void C64 :: hard_stop(void)
{
    if (!(C64_STOP & C64_HAS_STOPPED)) {
        C64_STOP_MODE = STOP_COND_FORCE;
        C64_STOP = 1;
        // wait until it is stopped (it always will!)
        while (!(C64_STOP & C64_HAS_STOPPED))
            ;
    }
    wait_10us(2);
}

// The VIC registers and the 1 ms timer as raster_wait.h reads and writes them
namespace {
struct VicRasterBus {
    uint8_t read(int reg) { return VIC_REG(reg); }
    void write(int reg, uint8_t v) { VIC_REG(reg) = v; }
    bool ms_elapsed()
    {
        if (ioRead8(ITU_TIMER)) {
            return false;
        }
        ioWrite8(ITU_TIMER, 200); // 1 ms
        return true;
    }
};
}

void C64::stop(bool do_raster)
{
    int b, w;

//    bool do_raster = true;

    // stop the c-64
    stop_mode = 0;
    raster = 0;
    raster_hi = 0;
    vic_irq_en = 0;
    vic_irq = 0;

    // First we try to break on the occurence of a bad line.
    C64_STOP_MODE = STOP_COND_BADLINE;

    //printf("Stop.. ");

    if (do_raster) {
        // wait maximum for 25 ms (that is 1/40 of a second; there should be a bad line in this time frame
        ioWrite8(ITU_TIMER, 200); // 1 ms

        // request to stop the c-64
        C64_STOP = 1;
        //printf(" condition set.\n");

        for (b = 0; b < 25;) {
            if (C64_STOP & C64_HAS_STOPPED) {  // has the C64 stopped already?
                //            VIC_REG(48) = 0;  // switch to slow mode (C128)
                // enter ultimax mode, so we can be sure that we can access IO space!
                goUltimax();

                // the line first: the raster moves on while printf waits for the UART
                VicRasterBus bus;
                raster_read(bus, raster, raster_hi);
                vic_irq_en = VIC_REG(26);
                vic_irq = VIC_REG(25);
                printf("Ultimax set.. Registers read.\n");
                stop_mode = 1;
                printf("Mode=1\n");
                break;
            }
            if (!ioRead8(ITU_TIMER)) {
                ioWrite8(ITU_TIMER, 200); // 1 ms
                b++;
            }
        }
    }

    //printf("Raster failed.\n");

    // If that fails, the screen must be blanked or so, so we try to break upon a safe R/Wn sequence
    if (!stop_mode) {
        C64_STOP_MODE = STOP_COND_RWSEQ;

        // request to stop the c-64
        C64_STOP = 1; // again, in case we had to stop without trying raster first

        ioWrite8(ITU_TIMER, 200); // 1 ms

        // A running 6510 writes every few cycles, so a safe R/Wn sequence
        // arrives in microseconds or not at all; running out the budget only
        // happens where the STOP_COND_FORCE below produces the same stop anyway.
        for (w = 0; w < 10;) { // was 1500
            if (C64_STOP & C64_HAS_STOPPED) {
                stop_mode = 2;
                break;
            }
//            printf("#%b^%b ", ITU_TIMER, w);
            if (!ioRead8(ITU_TIMER)) {
                ioWrite8(ITU_TIMER, 200); // 1 ms
                w++;
            }
        }
    }
//    printf("SM=%d.", stop_mode);

    // If that fails, the CPU must have disabled interrupts, and be in a polling read loop
    // since no write occurs!
    if (!stop_mode) {
        C64_STOP_MODE = STOP_COND_FORCE;

        // wait until it is stopped (it always will!)
        while (!(C64_STOP & C64_HAS_STOPPED))
            ;

        stop_mode = 3;
    }

    if (do_raster) {  // WRONG parameter actually, but this function is only called in two places:
                      // entering the menu, and dma load. menu calls it with true, dma load with false.... :-S
                      // TODO: Clean up
        switch (stop_mode) {
        case 1:
            printf("Frozen on Bad line. Raster = %02x. VIC Irq Enable: %02x. Vic IRQ: %02x\n", raster, vic_irq_en, vic_irq);
            // resume() writes the compare back whether or not the raster interrupt is enabled
            // ($D019 latches the match either way), so find it either way. $D011 reads the
            // raster, not the compare, in bit 7.
        {
            bool detect_compare = true;
#if U64
            // A monitor Debug session stops the C64 around every step. With the compare
            // searched for on those stops while the raster interrupt is off, a Continue
            // from ROM left the jiffy clock stopped on an Ultimate 64.
            detect_compare = (vic_irq_en & 0x01) ||
                !(machine_monitor_global_reset_sees_debug_session &&
                  machine_monitor_global_reset_sees_debug_session());
#endif
            if (detect_compare) {
                determine_d012();
                printf("Original d012/11 content = %02x %02x.\n", vic_d012, vic_d011);
            } else {
                vic_d011 = VIC_REG(17); // for all other bits
            }
            break;
        }
        case 2:
            printf("Frozen on R/Wn sequence.\n");
            break;
        case 3:
            printf("Hard stop!!!\n");
            break;
        default:
            printf("Internal error. Should be one of the cases.\n");
        }
    }
}

void C64::resume(void)
{
    int dummy;
    VicRasterBus bus;

    // either resume in mode 0 or in mode 3  (never on R/Wn sequence of course!)
    if (stop_mode == 1) {
        // this can only occur when we exit from the menu, so we are still
        // in ultimax mode, so we can see the VIC here.
        RasterResume state;
        state.raster = raster;
        state.raster_hi = raster_hi;
        state.vic_irq = vic_irq;
        state.vic_irq_en = vic_irq_en;
        state.vic_d011 = vic_d011;
        state.vic_d012 = vic_d012;
#if U64
        raster_resume(bus, state, true);  // stop and release are immediate (g_direct_dma)
#else
        raster_resume(bus, state, false); // released on the next bad line
#endif

        raster = VIC_REG(18);
        vic_irq_en = VIC_REG(26);
        vic_irq = VIC_REG(25);

        C64_STOP_MODE = STOP_COND_BADLINE;

        // return to normal mode (keep the NMI asserted when a debug launch needs
        // the 6510 to observe it as it un-stops)
        C64_MODE = nmi_on_resume ? C64_MODE_NMI : MODE_NORMAL;

        // dummy cycle
        dummy = VIC_REG(0);

        // un-stop the c-64
        C64_STOP = 0;

        // printf("Resumed on Bad line. Raster = %02x. VIC Irq Enable: %02x. Vic IRQ: %02x\n", raster, vic_irq_en, vic_irq);
    } else {
        C64_STOP_MODE = STOP_COND_FORCE;
        // un-stop the c-64
        // return to normal mode (keep the NMI asserted when requested; see above)
        C64_MODE = nmi_on_resume ? C64_MODE_NMI : MODE_NORMAL;

        C64_STOP = 0;
    }
}

// A cartridge releases the CPU on the next bad line after resume() and reads as
// stopped until then. A debugger that goes on in that window takes the CPU for
// held and writes memory the CPU starts running in the middle of.
void C64::wait_for_release(void)
{
    for (int i = 0; i < 2500 && is_stopped(); i++) { // 25 ms, over one frame
        wait_10us(1);
    }
}

void C64::end_stopped_session_nmi(bool stopped_it)
{
    if (!stopped_it) {
        return;
    }
    // resume() would clear C64_MODE (and thus the NMI) before un-stopping the
    // CPU; setting nmi_on_resume makes it leave C64_MODE_NMI asserted through the
    // un-stop so the 6510 takes the pending edge and vectors through the debug
    // redirect trampoline. Clear the request once the CPU has observed it.
    nmi_on_resume = true;
    resume();
    nmi_on_resume = false;
    wait_for_release();
    wait_10us(1);
    C64_MODE = MODE_NORMAL;
}

void C64::reset(void)
{
    // The 6510 comes out of reset with its port back at the default, so the
    // last capture stops describing the machine.
    invalidate_captured_cpu_port();
    // Give the capture a fresh start too, or one bad run (mid-reset, a stuck
    // interrupt handler) permanently disables the banking display.
    cpu_port_capture_unavailable = false;
    cpu_port_capture_failures = 0;
#if U64
    // Heal any debug BRK patch left in the volatile FPGA ROM image before the CPU
    // starts executing reset/boot code. A cold device boot reloads the configured
    // ROM images; this restore keeps warm C64 resets equally self-healing.
    restore_pristine_rom_image();
#endif
    C64_MODE = MODE_NORMAL;
    C64_MODE = C64_MODE_RESET;
    ioWrite8(ITU_TIMER, 20);
    while (ioRead8(ITU_TIMER))
        ;
#if U64
    // The FPGA 6510 never writes $00/$01 through to RAM, so the DMA-side mirror
    // (read by the monitor's bank display and breakpoint check) goes stale the
    // moment banking changes; restore it to the real post-reset DDR=$2F/port=$37.
    C64_POKE(0x0000, 0x2F);
    C64_POKE(0x0001, 0x37);
#endif
    C64_MODE = C64_MODE_UNRESET;
}

bool C64::is_in_reset(void)
{
    return (C64_MODE & C64_MODE_RESET);
}

// Addresses the freezer's own forced-Ultimax cartridge hides from DMA: Ultimax
// decodes only $0000-$0FFF, I/O, and the cartridge's ROM windows, so the C64's
// own ROMs at $8000/$A000/$E000 and $1000-$7FFF/$A000-$CFFF are unreachable
// until the C64 mode is put back to the frozen one.
#define ULTIMAX_HIDES_MEMORY(addr) \
    ((((addr) >= 0x1000) && ((addr) < 0xD000)) || ((addr) >= 0xE000))

uint8_t C64::peek(uint16_t address)
{
    bool stopped_it = false;
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t value;

    if (!is_stopped()) {
        stop(false);
        stopped_it = true;
    }

    if (isFrozen && address >= 0x0400 && address < 0x0800) {
        value = ((uint8_t *)screen_backup)[address - 0x0400];
    } else if (isFrozen && address >= 0x0800 && address < 0x1000) {
        value = ((uint8_t *)ram_backup)[address - 0x0800];
    } else if (isFrozen && address >= 0xD800 && address < 0xDC00) {
        value = ((uint8_t *)color_backup)[address - 0xD800];
    } else if (isFrozen) {
        // One byte through the block transfer, so a single access here and a
        // REST readmem/writemem of the same address run identical code.
        dma_transfer_frozen(address, &value, 1, 1);
    } else {
        value = ram[address];
    }

    if (stopped_it) {
        resume();
    }
    return value;
}

void C64::poke(uint16_t address, uint8_t value)
{
    bool stopped_it = false;
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;

    if (!is_stopped()) {
        stop(false);
        stopped_it = true;
    }

    if (isFrozen && address >= 0x0400 && address < 0x0800) {
        ((uint8_t *)screen_backup)[address - 0x0400] = value;
    } else if (isFrozen && address >= 0x0800 && address < 0x1000) {
        ((uint8_t *)ram_backup)[address - 0x0800] = value;
    } else if (isFrozen && address >= 0xD800 && address < 0xDC00) {
        ((uint8_t *)color_backup)[address - 0xD800] = value;
    } else if (isFrozen) {
        // Same single-byte-through-the-block-transfer rule as peek().
        dma_transfer_frozen(address, &value, 1, 0);
    } else {
        ram[address] = value;
    }

    if (stopped_it) {
        resume();
    }
}

bool C64::begin_stopped_session(void)
{
    bool wasStopped = is_stopped();
    if (!wasStopped) {
        stop(false);
    }
    return !wasStopped;
}

bool C64::begin_stopped_session(bool raster)
{
    bool wasStopped = is_stopped();
    if (!wasStopped) {
        stop(raster);
    }
    return !wasStopped;
}

void C64::end_stopped_session(bool stopped_it)
{
    if (stopped_it) {
        resume();
    }
}

// A cartridge reaches C64 memory through the 6510's own $01 mapping, so this is
// the CPU view, read as machine:readmem reads it. The I/O registers are left at
// $FF rather than read: a read acknowledges CIA flags and switches some carts.
void C64::get_all_memory(uint8_t *pb)
{
    static const uint16_t spans[][2] = { { 0x0000, 0xD000 }, { 0xD800, 0x0400 }, { 0xE000, 0x2000 } };
    bool stopped_it = !is_stopped();
    if (stopped_it) {
        stop(false);
    }
    memset(pb + 0xD000, 0xFF, 0x1000);
    for (int i = 0; i < 3; i++) {
        uint16_t start = spans[i][0];
        if (isFrozen) {
            dma_transfer_frozen(start, pb + start, spans[i][1], 1);
        } else {
            memcpy(pb + start, (const void *)(C64_MEMORY_BASE + start), spans[i][1]);
        }
    }
    if (stopped_it) {
        resume();
    }
}

// While the freezer's menu is up it owns screen RAM, the 2KB above it and
// color RAM, so a frozen access to any of the three is served from the copy
// taken at freeze time, which restore_io() puts back on unfreeze. Returns
// where in that copy `addr` lives, and where its range ends, or 0 for an
// address the menu does not own.
static uint8_t *frozen_backup_for(int addr, int *range_end,
                                  uint32_t *screen_backup,
                                  uint32_t *ram_backup,
                                  uint32_t *color_backup)
{
    if ((addr >= 0x0400) && (addr < 0x0800)) {
        *range_end = 0x0800;
        return (uint8_t *)screen_backup + (addr - 0x0400);
    }
    if ((addr >= 0x0800) && (addr < 0x1000)) {
        *range_end = 0x1000;
        return (uint8_t *)ram_backup + (addr - 0x0800);
    }
    if ((addr >= 0xD800) && (addr < 0xDC00)) {
        *range_end = 0xDC00;
        return (uint8_t *)color_backup + (addr - 0xD800);
    }
    return 0;
}

// Unserialised, and known to be: two tasks reach this (UI via C64::peek/poke,
// HTTP via machine:readmem/writemem), and an interleaved call can read the
// other's already-restored mode and hand the bus back to Ultimax mid-transfer.
// Never observed in practice; not serialised here.
void C64::dma_transfer_frozen(uint16_t offset, uint8_t *buffer, int length, int rw)
{
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    // U64-only: on a U2+L this address decodes to u2p_io register 3 instead,
    // whose write handler bit-bangs the cartridge's I2C bus (u2p_io.vhd).
#if U64
    uint8_t saved_memonly = C64_DMA_MEMONLY;
    C64_DMA_MEMONLY = 1;
#endif

    int pos = 0;
    while (pos < length) {
        int addr = offset + pos;
        int remaining = length - pos;
        int chunk = remaining;
        uint8_t *backup;
        int backup_range_end = 0;

        if (ULTIMAX_HIDES_MEMORY(addr)) {
            // The freezer menu has its own ultimax cart banked in, which leaves
            // this address with no device on the bus (see ULTIMAX_HIDES_MEMORY),
            // so temporarily restore the C64 mode the machine was frozen in.
            int region_end = (addr < 0xD000) ? 0xD000 : 0x10000;
            if ((region_end - addr) < chunk) {
                chunk = region_end - addr;
            }
            uint8_t saved_mode = C64_MODE;
            bool restore_mode = (saved_mode & C64_MODE_ULTIMAX) && (saved_mode != frozen_mode);
            if (restore_mode) {
                dmaModeWindow++;
                C64_MODE = frozen_mode;
                // The mode change reaches the C64's memory decoding over the
                // cartridge port with a delay that a one- or two-byte transfer
                // does not outlast. The matching wait below lets the last cycle
                // finish before the freezer's own mode goes back.
                wait_10us(2);
            }
#if U64
            C64_DMA_MEMONLY = 0;
#endif
            // Both registers above re-decode the C64 bus, and that has to
            // reach the machine before the transfer is issued. Reading the
            // registers back does not achieve it: they are on this side and
            // the read never becomes a C64 bus cycle. One discarded read
            // through the C64 memory aperture is that cycle. resume() takes
            // the same kind of dummy cycle after its own C64_MODE write. This
            // range never contains I/O, so the read has no side effect.
            (void)ram[addr];
            if (rw) {
                memcpy(buffer + pos, (const void *)(ram + addr), chunk);
            } else {
                memcpy((void *)(ram + addr), buffer + pos, chunk);
                // memcpy() drops volatile, so the last store could still be
                // in flight when the mode below flips Ultimax back in; a
                // volatile read of the same region forces it out first.
                (void)ram[addr];
            }
#if U64
            C64_DMA_MEMONLY = 1;
#endif
            if (restore_mode) {
                wait_10us(2);
                C64_MODE = saved_mode;
                // The mode change reaches the C64's decoding with the same
                // delay as above, so the window closes only after it.
                wait_10us(2);
                dmaModeWindow--;
            }
        } else if ((backup = frozen_backup_for(addr, &backup_range_end,
                                               screen_backup, ram_backup,
                                               color_backup)) != 0) {
            // The monitor's Hex view and machine:readmem/writemem both reach
            // memory through this path, and they answer for these three
            // ranges the same way C64::peek/poke and the U64's
            // read_cpu_block/poke_cpu do: from the copy, so that a read and a
            // write of one address see the same memory.
            if ((backup_range_end - addr) < chunk) {
                chunk = backup_range_end - addr;
            }
            if (rw) {
                memcpy(buffer + pos, backup, chunk);
            } else {
                memcpy(backup, buffer + pos, chunk);
            }
        } else {
            // Only $0000-$03FF, $D000-$D7FF and $DC00-$DFFF reach here; every
            // other address is claimed by a branch above.
            int next_boundary;
            if (addr < 0x0400) {
                next_boundary = 0x0400;
            } else if (addr < 0xD800) {
                next_boundary = 0xD800;
            } else {
                next_boundary = 0xE000;
            }
            if ((next_boundary - addr) < chunk) {
                chunk = next_boundary - addr;
            }
            if (rw) {
                memcpy(buffer + pos, (const void *)(ram + addr), chunk);
            } else {
                memcpy((void *)(ram + addr), buffer + pos, chunk);
            }
        }
        pos += chunk;
    }

#if U64
    C64_DMA_MEMONLY = saved_memonly;
#endif
}

#if U64
// Defined in u64_config.cc, which owns the FPGA audio mixer and the settings
// it is programmed from. Weak because the updater application links this file
// without that one; there the SID writes below stand on their own.
extern void u64_mute_sids(void) __attribute__((weak));
extern void u64_unmute_sids(void) __attribute__((weak));
#endif

// Silence the SIDs while the freezer owns the machine. Where an FPGA mixer is
// available, use it instead of stepping the SID master-volume DC offset. Other
// targets retain the portable SID-register fallback.
static void freezer_mute_sids(void)
{
#if U64
    if (u64_mute_sids) {
        u64_mute_sids();
        return;
    }
#endif
    SID_VOLUME = 0;
    SID2_VOLUME = 0;
    SID3_VOLUME = 0;
}

static void freezer_unmute_sids(void)
{
#if U64
    if (u64_unmute_sids) {
        u64_unmute_sids();
        return;
    }
#endif
    SID_VOLUME = 15;
    SID2_VOLUME = 15;
    SID3_VOLUME = 15;
}

/*
 -------------------------------------------------------------------------------
 freeze (split in subfunctions)
 ======
 Abstract:

 Stops the C64. Backups the resources the cardridge is allowed to use.
 Clears the screen and sets the default colours.

 -------------------------------------------------------------------------------
 */
void C64::backup_io(void)
{
#ifdef OS
    configASSERT( !backupIsValid );
#endif
    int i;
    // enter ultimax mode, as this might not have taken place already!
    goUltimax();

    // back up VIC registers
    for (i = 0; i < NUM_VICREGS; i++)
        vic_backup[i] = VIC_REG(i);

    // now we can turn off the screen to avoid flicker
    VIC_CTRL = 0;
    BORDER = 0; // black
    BACKGROUND = 0; // black for later
    freezer_mute_sids();

    // have a look at the timers.
    // These printfs introduce some delay.. if you remove this, some programs won't resume well. Why?!
    printf("CIA1 registers: ");
    for (i = 0; i < 13; i++) {
        if(i != 8 && i != 11) // reading registers 8 or 11 will mess with the TOD latching, so.. don't.
            printf("%b ", CIA1_REG(i));
        else
            printf("--- "); // don't read registes 8 and 11, but still waste a bit of time with the printf
    }
    printf("\n");

    // back up 3 kilobytes of RAM to do our thing
    for (i = 0; i < BACKUP_SIZE / 4; i++) {
        ram_backup[i] = MEM_LOC[i];
    }
    for (i = 0; i < COLOR_SIZE / 4; i++) {
        color_backup[i] = COLOR_RAM[i];
    }
    for (i = 0; i < COLOR_SIZE / 4; i++) {
        screen_backup[i] = SCREEN_RAM[i];
    }

    // now copy our own character map into that piece of ram at 0800
    for (i = 0; i < CHARSET_SIZE; i++) {
        CHAR_DEST[i] = char_set[i];
    }

    // backup CIA registers
    cia_backup[0] = CIA2_DDRA;
    cia_backup[1] = CIA2_DPA;
    frozen_cia2_porta_changed = false;
    cia_backup[2] = CIA1_DDRA;
    cia_backup[3] = CIA1_DDRB;
    CIA1_DDRA = 0x00;
    CIA1_DDRB = 0xFF;
    cia_backup[5] = CIA1_DPB;
    CIA1_DDRB = 0x00;
    CIA1_DDRA = 0xFF;
    cia_backup[4] = CIA1_DPA;
    cia_backup[6] = CIA1_CRA;
    cia_backup[7] = CIA1_CRB;

    backupIsValid = true;
}

void C64::init_io(void)
{
    printf("Init IO.\n");

    // set VIC bank to 0
    CIA2_DDRA &= 0xFC; // set bank bits to input
//  CIA2_DPA  |= 0x03; // don't touch!

    // enable keyboard
    CIA1_DDRB = 0x00; // all in
    CIA1_DDRA = 0xFF; // all out

    printf("CIA DDR: %b %b Mode: %b\n", CIA1_DDRB, CIA1_DDRA, C64_MODE);
    CIA1_DDRA = 0xFF; // all out
    CIA1_DDRB = 0x00; // all in
    printf("CIA DDR: %b %b\n", CIA1_DDRB, CIA1_DDRA);

    CIA1_CRA &= 0xFD; // no PB6 output, interferes with keyboard
    CIA1_CRB &= 0xFD; // no PB7 output, interferes with keyboard

    // Set VIC to use charset at 0800
    // Set VIC to use screen at 0400
    VIC_MMAP = 0x12; // screen $0400 / charset at 0800

    // init_cia_handler clears the state of the cia interrupt handlers.
    // Because we cannot read which interrupts are enabled,
    // the handler simply catches the interrupts and logs which interrupts must
    // have been enabled. These are disabled consequently, and enabled again
    // upon leaving the freezer.
//	init_cia_handler();
//    printf("cia irq mask = %02x. Test = %02X.\n", cia1_imsk, cia1_test);

    VIC_REG(17) = 0x1B; // vic_ctrl	// Enable screen in text mode, 25 rows
    VIC_REG(18) = 0xF8; // raster line to trigger on
    VIC_REG(21) = 0x00; // turn off sprites
    VIC_REG(22) = 0xC8; // Screen = 40 cols with correct scroll
    VIC_REG(32) = 0x00; // black border
    //VIC_REG(26) = 0x01; // Enable Raster interrupt
    //VIC_REG(48) = 252;
}

// Sits in the gap the debugger's cassette-buffer map leaves between its
// instruction trampoline ($0340-$0344) and its handler ($035D). The bytes are
// saved and put back, so the interrupted program keeps whatever it had there.
#define NMI_CAP_STUB   0x0345
#define NMI_CAP_PORT   0x0357
#define NMI_CAP_DDR    0x0358
#define NMI_CAP_DONE   0x0359
#define NMI_CAP_STUB_LEN 18

bool C64::capture_cpu_port_via_nmi(void)
{
    // Dropped first, so a refusal can never leave the previous freeze's value
    // on display for this one.
    // A refusal must leave any existing reading alone: this is also called
    // opportunistically when the monitor opens, and by then the machine is
    // usually already frozen -- with a reading taken as it froze. Dropping it
    // here would throw away the only value there is. A fresh freeze drops the
    // previous one itself, before calling, so a refusal there still cannot put
    // the last freeze's banking on this one's footer.
    if (cpu_port_capture_unavailable || isFrozen || !phi2_present()) {
        printf("CAP: skip unavail=%d frozen=%d phi2=%d\n",
               cpu_port_capture_unavailable, isFrozen, phi2_present());
        return false;
    }
    cpu_port_captured = false;

    // The debugger's BRK capture reads the port off the 6510 and is exact, so
    // once it holds one there is nothing here to add. Skipping then keeps the
    // NMI round trip out of every step's refreeze.
    if (machine_monitor_debug_has_captured_cpu_port &&
        machine_monitor_debug_has_captured_cpu_port()) {
        printf("CAP: skip brk-held\n");
        return false;
    }

    // Both NMI vectors ($0318 RAM, $FFFA ROM) are patched, avoiding a banking
    // guess: which one is live depends on KERNAL mapping, which can't be read
    // reliably here since the DMA-visible $00/$01 mirror only refreshes at reset.
    static const uint16_t vectors[2] = { 0x0318, 0xFFFA };

    const uint8_t stub[NMI_CAP_STUB_LEN] = {
        0x48,                                       // PHA
        0xA5, 0x01,                                 // LDA $01
        0x8D, NMI_CAP_PORT & 0xFF, NMI_CAP_PORT >> 8,
        0xA5, 0x00,                                 // LDA $00
        0x8D, NMI_CAP_DDR & 0xFF, NMI_CAP_DDR >> 8,
        0xA9, 0x5A,                                 // LDA #$5A
        0x8D, NMI_CAP_DONE & 0xFF, NMI_CAP_DONE >> 8,
        0x68,                                       // PLA
        0x40                                        // RTI
    };

    // freeze() latches frozen_mode from C64_MODE straight after this returns,
    // and end_stopped_session_nmi() leaves MODE_NORMAL behind, so the mode has
    // to be put back or every later frozen DMA access restores the wrong one.
    const uint8_t entry_mode = C64_MODE;
    bool stopped_it = begin_stopped_session();
    if (!stopped_it) {
        // Someone else already holds the machine stopped; must check before the
        // first write, or a stub/vector written here would leak into the
        // interrupted program since the restore below is skipped on this path.
        end_stopped_session(stopped_it);
        C64_MODE = entry_mode;
        printf("CAP: skip already-stopped\n");
        return false;
    }

    uint8_t saved_vector[2][2];
    for (int v = 0; v < 2; v++) {
        saved_vector[v][0] = peek(vectors[v]);
        saved_vector[v][1] = peek((uint16_t)(vectors[v] + 1));
    }
    uint8_t saved[NMI_CAP_STUB_LEN];
    for (int i = 0; i < NMI_CAP_STUB_LEN; i++) {
        saved[i] = peek((uint16_t)(NMI_CAP_STUB + i));
    }
    uint8_t saved_results[3] = { peek(NMI_CAP_PORT), peek(NMI_CAP_DDR), peek(NMI_CAP_DONE) };

    for (int i = 0; i < NMI_CAP_STUB_LEN; i++) {
        poke((uint16_t)(NMI_CAP_STUB + i), stub[i]);
    }
    // The done flag is the last thing the stub writes, so a changed value is
    // proof the whole stub ran rather than that the bytes merely landed.
    poke(NMI_CAP_DONE, 0x00);
    poke(NMI_CAP_PORT, 0x00);
    poke(NMI_CAP_DDR, 0x00);
    for (int v = 0; v < 2; v++) {
        poke(vectors[v], NMI_CAP_STUB & 0xFF);
        poke((uint16_t)(vectors[v] + 1), NMI_CAP_STUB >> 8);
    }
    end_stopped_session_nmi(stopped_it);

    // The stub is a handful of instructions, so one short wait covers it. Do NOT
    // poll: peek() on a running machine stops and resumes it for every access,
    // and stop() waits for a bad line, so a polling loop costs tens of
    // milliseconds per iteration and blanks the picture for as long as it runs.
    wait_10us(400);                                 // 4 ms

    bool stopped_again = begin_stopped_session();
    const bool ran = (peek(NMI_CAP_DONE) == 0x5A);
    if (ran) {
        captured_cpu_port = peek(NMI_CAP_PORT);
        captured_cpu_ddr = peek(NMI_CAP_DDR);
        cpu_port_captured = true;
        cpu_port_capture_failures = 0;
        printf("CAP: ok port=%02X ddr=%02X\n", captured_cpu_port, captured_cpu_ddr);
    } else if (printf("CAP: stub did not run (fail %d)\n",
                      cpu_port_capture_failures + 1),
               ++cpu_port_capture_failures >= CPU_PORT_CAPTURE_MAX_FAILURES) {
        // A host that never delivers the cartridge NMI never will; stop paying
        // the wait. Requires repeated misses, since interrupts-masked code can
        // legitimately defer the NMI past a single wait.
        cpu_port_capture_unavailable = true;
        printf("C64: cartridge NMI did not reach the 6510 in %d attempts; "
               "the CPU port cannot be captured on this host\n",
               CPU_PORT_CAPTURE_MAX_FAILURES);
    }
    for (int v = 0; v < 2; v++) {
        poke(vectors[v], saved_vector[v][0]);
        poke((uint16_t)(vectors[v] + 1), saved_vector[v][1]);
    }
    for (int i = 0; i < NMI_CAP_STUB_LEN; i++) {
        poke((uint16_t)(NMI_CAP_STUB + i), saved[i]);
    }
    poke(NMI_CAP_PORT, saved_results[0]);
    poke(NMI_CAP_DDR, saved_results[1]);
    poke(NMI_CAP_DONE, saved_results[2]);
    end_stopped_session(stopped_again);
    C64_MODE = entry_mode;
    return ran;
}

void C64::freeze(void)
{
    lock_ownership();
    freeze_locked();
    unlock_ownership();
}

void C64::freeze_locked(void)
{
    if (!phi2_present())
        return;

    // Idempotent: a second freeze would call backup_io() again, which trips
    // configASSERT(!backupIsValid) (a Nios hard-halt) and overwrites the saved
    // pre-freeze state, corrupting the eventual restore. The local-UI monitor
    // can reach freeze() twice over REST without an intervening unfreeze().
    // isFrozen is the single source of truth for this guard, kept in sync
    // with backupIsValid by unfreeze() (see the desync note there).
    if (isFrozen)
        return;

#if !U64 && defined(MACHINE_MONITOR)
    // The machine code monitor's banking display is the only reader of this,
    // and only on a backend that cannot read the 6510 port directly. On the
    // U64 it would cost a stop/NMI/restore round trip and could swallow an NMI
    // edge meant for the interrupted program; in a build without the monitor
    // nothing ever asks for the answer. Dropped first, so this freeze shows
    // its own banking or none, never the previous freeze's.
    invalidate_captured_cpu_port();
    capture_cpu_port_via_nmi();
#endif

    frozen_mode = C64_MODE;
    stop(true);
    backup_io();
    init_io();

    isFrozen = true;
    keyboardScanAllowed = true;
}

/*
 -------------------------------------------------------------------------------
 unfreeze (split in subfunctions)
 ========
 Abstract:

 Restores the backed up resources and resumes the C64

 Parameters:
 Mode:  0 = normal resume
 1 = make screen black, and release in a custom cart
 -------------------------------------------------------------------------------
 */

void C64::restore_io(void)
{
#ifdef OS
    configASSERT( backupIsValid );
#endif

    int i;

    // disable screen
    VIC_CTRL = 0;

    // restore memory
    for (i = 0; i < BACKUP_SIZE / 4; i++) {
        MEM_LOC[i] = ram_backup[i];
    }
    for (i = 0; i < COLOR_SIZE / 4; i++) {
        COLOR_RAM[i] = color_backup[i];
    }
    for (i = 0; i < COLOR_SIZE / 4; i++) {
        SCREEN_RAM[i] = screen_backup[i];
    }

    // restore the cia registers
    if (frozen_cia2_porta_changed) {
        CIA2_DPA = cia_backup[1];
    }
    CIA2_DDRA = cia_backup[0];
//    CIA2_DPA  = cia_backup[1]; // don't touch!
    CIA1_DDRA = cia_backup[2];
    CIA1_DDRB = cia_backup[3];
    CIA1_DPA = cia_backup[4];
    CIA1_DPB = cia_backup[5];
    CIA1_CRA = cia_backup[6];
    CIA1_CRB = cia_backup[7];

    printf("Set CIA1 %b %b %b %b %b %b\n", cia_backup[0], cia_backup[1], cia_backup[2], cia_backup[3], cia_backup[4],
            cia_backup[5]);

    // restore vic registers
    for (i = 0; i < NUM_VICREGS; i++) {
        VIC_REG(i) = vic_backup[i];
    }

//    restore_cia();  // Restores the interrupt generation

    freezer_unmute_sids();
    SID_DUMMY = 0;   // clear internal charge on databus!
    SID2_DUMMY = 0;   // clear internal charge on databus!
    SID3_DUMMY = 0;   // clear internal charge on databus!

    backupIsValid = false;
}

void C64::init_system_roms(void)
{
    C64_KERNAL_ENABLE = 0;
    
#if U64
    extern uint8_t _default_kernal_65_start[];
    extern uint8_t _default_chars_bin_start[];

    // U64_KERNAL_BASE is write only, so the Fast Reset patch below cannot compare
    // against it. Stage the image in RAM and write it to the aperture once.
    // A KERNAL shorter than 8192 bytes has no reset vector at $FFFC, so it is
    // rejected in favour of the default.
    unsigned char *kernal = new unsigned char[8192];
    uint32_t kernal_bytes = 0;
    FRESULT fres = FileManager :: getFileManager()->load_file(ROMS_DIRECTORY, cfg->get_string(CFG_C64_KERNFILE), (uint8_t *)kernal, 8192, &kernal_bytes);
    if (fres != FR_OK || kernal_bytes != 8192) {
        printf("Failed to load KERNAL ROM; loading default.\n");
        memcpy((void *)kernal, (void *)_default_kernal_65_start, 8192);
    } else if (cfg->get_value(CFG_C64_FASTRESET)) {
        if (!memcmp((void *) (kernal+0x1d6c), (void *) fastresetOrg, sizeof(fastresetOrg))) {
            memcpy((void *) (kernal+0x1d6c), (void *) fastresetPatch, 22);
        }
    }
    memcpy((void *)U64_KERNAL_BASE, kernal, 8192);
    delete[] kernal;

    FileManager :: getFileManager()->load_file(ROMS_DIRECTORY, cfg->get_string(CFG_C64_BASIFILE), (uint8_t *)U64_BASIC_BASE, 8192, NULL);
    fres = FileManager :: getFileManager()->load_file(ROMS_DIRECTORY, cfg->get_string(CFG_C64_CHARFILE), (uint8_t *)U64_CHARROM_BASE, 4096, NULL);
    if (fres != FR_OK) {
        printf("Failed to load CHAR ROM; loading default.\n");
        memcpy((void *)U64_CHARROM_BASE, (void *)_default_chars_bin_start, 4096);
    }

    // The ROM image is now authoritative (freshly loaded from config). Snapshot it
    // so reset() can heal any debug BRK patch left in the volatile FPGA ROM image.
    capture_pristine_rom_image();

#else
    uint8_t *temp = new uint8_t[8192];
    FRESULT fres = FileManager :: getFileManager()->load_file(ROMS_DIRECTORY, cfg->get_string(CFG_C64_KERNFILE), temp, 8192, NULL);
    if (fres == FR_OK) {
        enable_kernal(temp);
    } else {
        disable_kernal();
    }
    delete[] temp;
#endif
}

/*
 * Unfreeze - Resumes the C64 after it was frozen by entering the Ultimate Menu.
 */
void C64::unfreeze()
{
    lock_ownership();
    unfreeze_locked();
    unlock_ownership();
}

void C64::unfreeze_locked()
{
    if (!isFrozen)
        return;

    // restore_io() hands the CIA back to the program, and a scan before resume() would leave
    // the keyboard column select as the scan set it.
    keyboardScanAllowed = false;

    if (!backupIsValid) {
        // Nothing left to put back: something else already restored it
        // while isFrozen stayed set. A reset issued with the menu open
        // takes that path, because closing the menu restores the
        // registers before MENU_C64_RESET calls this. restore_io()
        // asserts on it, and a failed configASSERT spins with
        // interrupts off, so the device stops answering and needs a
        // power cycle. Clear the flag and let the caller carry on.
        printf("C64::unfreeze: no backup held, nothing to restore\n");
        isFrozen = false;
        return;
    }

    if (!phi2_present())
        return;

    // The captured 6510 port describes a halted CPU. From here the program runs
    // again and can rewrite $01, so the reading stops being a fact about the
    // machine. The next freeze takes a new one.
    invalidate_captured_cpu_port();

    // Only restore when a valid backup exists. isFrozen and backupIsValid can
    // desync if a reset path (machine:reset -> MENU_C64_RESET calls unfreeze()
    // then reset()) races the freeze state; restore_io() with no backup trips
    // configASSERT(backupIsValid) (a Nios hard-halt). With nothing to restore,
    // just resume and resync the flag.
    if (backupIsValid)
        restore_io();
    // resume C64
    resume();

    isFrozen = false;
}

void C64::refreeze(void)
{
    if (!isFrozen)
        freeze();
}

void C64 :: start_cartridge(void *vdef)
{
    cart_def *def = (cart_def *) vdef;

    // If we are called from the overlay or telnet menu, it may be so that the C64 is not even frozen.
    // In this case, we need to stop the machine first in order to poke anything into memory
    hard_stop();

    // Now that the machine is stopped, we can clear certain VIC registers. This is required for the FC3
    // cartridge, but maybe also for others. Obviously, we may not know in what mode we are, so we
    // force Ultimax mode, so that the IO range is accessible.
    goUltimax();

    VIC_REG(32) = 0; // black border
    VIC_REG(17) = 0; // screen off

    // Only in normal mode we can access the RAM. It is important that we clear the CBM80 string here.
    // To be discussed: Should this only happen with the reboot command?
    C64_MODE = MODE_NORMAL;
    C64_POKE(0x8005, 0);
#if U64
    // Keep the $00/$01 RAM mirror truthful across a cold start too; the FPGA
    // 6510 never writes the port through to RAM (see C64::reset).
    C64_POKE(0x0000, 0x2F);
    C64_POKE(0x0001, 0x37);
#endif

    // Now, let's reset the machine and release it into run mode
    C64_MODE = C64_MODE_RESET;
    C64_CARTRIDGE_TYPE = 0; // disable our carts
    wait_ms(50);

#if U64
    // On the U64, the external carts should be turned off, otherwise the external cart will conflict with our
    // internal cart, or even override it altogether. This is only done when a custom cart definition is given.

    if (def != 0) { // special cart
        // C64_BUS_BRIDGE   = 0; // Quiet mode  (to hear the SID difference, let's not set this register now)
        C64_BUS_INTERNAL = 15; // All ON
        C64_BUS_EXTERNAL = 0; // All OFF
        // these registers will be set back to the correct value upon a reset interrupt, that calls u64_configurator.effectuate_settings()
    }
#endif

    C64_STOP_MODE = STOP_COND_FORCE;
    C64_STOP = 0;


    // The machine is running again, but still in reset.
    // start clean
    C64_CARTRIDGE_TYPE = 0;
    C64_REU_ENABLE = 0;
    C64_SAMPLER_ENABLE = 0;
    CMD_IF_SLOT_ENABLE = 0;

    init_system_roms();
    // Passing 0 to this function means that the default selected cartridge should be run
    if (def == 0) {
        bool external = false;
#if U64
        // In case of the U64, when an external cartridge is detected, we should not enable our cart
        external = ConfigureU64SystemBus();
#endif
        if (!external) {
            set_cartridge(NULL);
        }
    } else { // Cartridge specified
        set_cartridge(def);
    }
#if U64
    freezer_unmute_sids(); // restore the mixer if crt is started from menu
#endif
    C64_MODE = C64_MODE_UNRESET;

    isFrozen = false;
    keyboardScanAllowed = false;
    backupIsValid = false;
}

Screen *C64::getScreen(void)
{
    //screen->clear();
    return screen;
}

bool C64::is_accessible(void)
{
    return isFrozen;
}

bool C64::keyboard_scan_allowed(void)
{
    // The same window the user interface's own scan had, freeze() to
    // unfreeze(), minus the restore at its end. It includes the time the
    // debugger has released the machine to run to a breakpoint with the
    // menu still up: that is when a cancel key has to arrive.
    return keyboardScanAllowed && isFrozen;
}

bool C64::keyboard_scan_deferred(void)
{
    return dmaModeWindow != 0;
}

Keyboard *C64::getKeyboard(void)
{
    return keyb;
}

void C64::set_cartridge(cart_def *cart)
{
    // Know where the ROM data is located
    uint8_t *cart_mem = get_cartridge_rom_addr();

    // Just clear internal structure completely
    clear_cart_definition(&current_cart_def);
    if (!cart) {
        // disable previously started roms.
        cart_mem[5] = 0;
#ifndef RECOVERYAPP
        const char *crt = cfg->get_string(CFG_C64_CART_CRT);
        if (strlen(crt)) {
            C64_CRT :: load_crt(CARTS_DIRECTORY, crt, &current_cart_def, cart_mem);
        } else {
            // No cartridge any more, so nothing of the last one is left to
            // save: a Magic Desk Plus store lives in the memory the REU takes
            // over, and Save Cartridge would write the REU's contents as it.
            C64_CRT :: clear_crt();
            if (cfg->get_value(CFG_C64_REU_EN) == 2) { // GeoRAM
                current_cart_def.type = CART_TYPE_GEORAM;
                current_cart_def.name = "GeoRAM Cartridge";
                current_cart_def.prohibit = CART_PROHIBIT_ALL_BUT_REU;
            }
        }
#endif
    } else {
#ifndef RECOVERYAPP
        if (cart->custom_addr) {
            C64_CRT :: clear_crt(); // make sure nothing is there to save
        }
#endif
        // copy external definition
        current_cart_def = *cart;
    }
    cart_def *def = &current_cart_def;

    // Show what we are going to do
    printf("Cartridge definition:\n");
    printf("Name: %s\n", def->name);
    printf("Type: %d\n", def->type);
    printf("Custom: %p (Length: %d)\n", def->custom_addr, def->length);
    printf("Required: %4x\n", def->require);
    printf("Prohibited: %4x\n", def->prohibit);

    C64_CARTRIDGE_TYPE = (uint8_t) def->type;

    set_emulation_flags();

    if (def->custom_addr) {
        printf("Copying %d bytes from array %p to mem addr %p\n", def->length, def->custom_addr, cart_mem);
        memcpy(cart_mem, def->custom_addr, def->length);
    }

    printf("Begin of cart init: Type: %b. REU: %b. REU_SZ: %b, UCI: %b (%4x), Mode: %b, Sampler: %b\n",
            C64_CARTRIDGE_TYPE, C64_REU_ENABLE, C64_REU_SIZE, CMD_IF_SLOT_ENABLE, 0xDE00 + uint16_t(CMD_IF_SLOT_BASE * 4), C64_MODE, C64_SAMPLER_ENABLE);

    // now overwrite the register settings
    if(def->require & CART_REU) {
        // Size as in config
        C64_REU_ENABLE = 1;
    }
    if(def->require & CART_MAXREU) {
        C64_REU_SIZE = 7;
        C64_REU_ENABLE = 1;
    }
    if(def->require & CART_SAMPLER) {
        C64_SAMPLER_ENABLE = 1;
    }
    if(def->require & CART_UCI) {
        if (getFpgaCapabilities() & CAPAB_COMMAND_INTF) {
            CMD_IF_SLOT_ENABLE = 1;
            CMD_IF_SLOT_BASE = 0x47; // $df1c
        }
    }
    if(def->require & CART_UCI_DFFC) {
        if (getFpgaCapabilities() & CAPAB_COMMAND_INTF) {
            CMD_IF_SLOT_ENABLE = 1;
            CMD_IF_SLOT_BASE = 0x7F; // $dffc
        }
    }
    if(def->require & CART_UCI_DE1C) {
        if (getFpgaCapabilities() & CAPAB_COMMAND_INTF) {
            CMD_IF_SLOT_ENABLE = 1;
            CMD_IF_SLOT_BASE = 0x07; // $de1c
        }
    }
#ifndef RECOVERYAPP
    if (modem) {
        if(def->require & CART_ACIA_DE) {
            modem->reinit_acia(0xDE00);
        } else if(def->require & CART_ACIA_DF) {
            modem->reinit_acia(0xDF00);
        } else {
            modem->reinit_acia(0xFFFF); // from config
        }
    }
#endif

#if U64
    if(def->require & CART_WMIRROR) {
        EnableWriteMirroring();
    }
#endif
    if (def->require & CART_KERNAL) { // Copy kernal to kernal space
        uint8_t *src = get_cartridge_rom_addr();
        C64 :: getMachine()->enable_kernal(src);
    }

    def->disabled = 0;

    if(def->prohibit & (CART_REU | CART_MAXREU)) {
        if (C64_REU_ENABLE) {
            def->disabled |= CART_REU;
        }
        C64_REU_ENABLE = 0;
    }
    // A cartridge that requires the UCI has it at the address selected above; its prohibition
    // only rules out the other addresses (EasyFlash: required at $DE1C, prohibited at $DF1C).
    if((def->prohibit & (CART_UCI | CART_UCI_DFFC | CART_UCI_DE1C)) &&
       !(def->require & (CART_UCI | CART_UCI_DFFC | CART_UCI_DE1C))) {
        if (getFpgaCapabilities() & CAPAB_COMMAND_INTF) {
            if (CMD_IF_SLOT_ENABLE) {
                def->disabled |= CART_UCI;
            }
            CMD_IF_SLOT_ENABLE = 0;
        }
    }
    if(def->prohibit & CART_SAMPLER) {
        if (C64_SAMPLER_ENABLE) {
            def->disabled |= CART_SAMPLER;
        }
        C64_SAMPLER_ENABLE = 0;
    }

#ifndef RECOVERYAPP
    if (modem) {
        if(def->prohibit & CART_ACIA_DE) {
            if(modem->prohibit_acia(0xDE00)) {
                def->disabled |= CART_ACIA_DE;
            }
        }
        if(def->prohibit & CART_ACIA_DF) {
            if(modem->prohibit_acia(0xDF00)) {
                def->disabled |= CART_ACIA_DF;
            }
        }
    }
#endif

    // clear function RAM on the cartridge
    memset(get_cartridge_ram_addr(), 0x00, 65536);

    printf("End of cart init: Type: %b. REU: %b. REU_SZ: %b, UCI: %b (%4x), Mode: %b, Sampler: %b\n",
            C64_CARTRIDGE_TYPE, C64_REU_ENABLE, C64_REU_SIZE, CMD_IF_SLOT_ENABLE, 0xDE00 + uint16_t(CMD_IF_SLOT_BASE * 4), C64_MODE, C64_SAMPLER_ENABLE);
    if (def->disabled) {
        printf("---> Some features were disabled: %04x\n", def->disabled);
    }
}

void C64::set_colors(int background, int border)
{
    BORDER = uint8_t(border);
    BACKGROUND = uint8_t(background);
}

void C64::enable_kernal(uint8_t *rom)
{
    bool fastreset = (cfg->get_value(CFG_C64_FASTRESET) != 0);
    if (fastreset && !memcmp((void *) (rom+0x1d6c), (void *) fastresetOrg, sizeof(fastresetOrg)))
        memcpy((void *) (rom+0x1d6c), (void *) fastresetPatch, 22);

#if U64
    memcpy((void *)U64_KERNAL_BASE, rom, 8192); // as simple as that
    // Re-snapshot so a later reset heals to THIS kernal rather than the boot
    // default, and so the dirty flag is cleared for the fresh image.
    capture_pristine_rom_image();

#else
    //  mem_addr_i <= g_kernal_base(27 downto 15) & slot_addr(1 downto 0) & slot_addr(12 downto 2) & "00";
    //                                             ~~~ outer loop 'j' ~~~   ~~~ inner loop 'i' ~~~ ~~ +4 ~~
    uint8_t *src = rom;
    extern uint8_t __kernal_area;
    uint8_t *dst = (&__kernal_area) + 1;
    for (int j = 0; j < 4; j++) {
        for (int i = j; i < 8192; i+=4) {
            *(dst) = src[i];
            dst += 4;
        }
    }

    // For testing purposes, we write an ident string in the kernal replacement RAM
    char *kern = (char *)&__kernal_area;
    const char *ident = "KERNAL REPLACEMENT SHADOW RAM!\0\0\0\0";
    for(; *ident; ident += 4, kern += 4) {
        kern[    0] = ident[0];
        kern[ 8192] = ident[1];
        kern[16384] = ident[2];
        kern[24576] = ident[3];
    }

    C64_KERNAL_ENABLE = 1 | (cfg->get_value(CFG_KERNAL_SHADOW) << 2);
#endif
}

void C64::disable_kernal()
{
    C64_KERNAL_ENABLE = 0;

#if U64
    init_system_roms();
#endif
}

void C64::init_cartridge()
{
    if (!cfg)
        return;

    if (C64_STOP == 0) {
        C64_MODE = C64_MODE_RESET;
    }
    C64_KERNAL_ENABLE = 0;
    C64_CARTRIDGE_TYPE = 0;

    init_system_roms();

#if U64
    if (ConfigureU64SystemBus()) { // returns true if external cartridge is present and has preference
        printf("External Cartridge Selected. Not initializing cartridge.\n");
        wait_ms(100);
        C64_MODE = C64_MODE_UNRESET;
        C64_STOP = 0;
        return;
    }
#endif

    set_cartridge(NULL);

    // This forces the cartridge ON on U64, (in Carts V4)
    // For carts V5, we need to do this:
    C64_CARTRIDGE_KILL = 2; // Force update
    // And a second time, because if carttype WAS none, then
    // Cart enable gets cleared again in the cycle after it was set.
    C64_CARTRIDGE_KILL = 2; // Force update

    C64_MODE = C64_MODE_UNRESET;
    C64_STOP = 0;
}

bool C64::buttonPush(void)
{
    bool ret = buttonPushSeen;
    buttonPushSeen = false;

    return ret;
}

void C64::setButtonPushed(void)
{
    buttonPushSeen = true;
}

void C64::checkButton(void)
{
    static uint8_t button_prev;

    // Dont check the button if we are in stand alone mode, since we don't have a cartridge port
    if (!available) {
        return;
    }
    uint8_t buttons = ioRead8(ITU_BUTTON_REG) & ITU_BUTTONS;
    if ((buttons & ~button_prev) & ITU_BUTTON1) {
        buttonPushSeen = true;
    }
    button_prev = buttons;
}

#if U64
bool C64 :: ConfigureU64SystemBus(void)
{
    C64_BUS_BRIDGE   = bus_mode_values[cfg->get_value(CFG_BUS_MODE)];
    uint8_t internal = 0;
    uint8_t external = 0;
    bool ext_cart = ((U64_CART_DETECT & 3) != 3); // true when external cartridge is present

    switch (cfg->get_value(CFG_C64_CART_PREF)) {
    case 0: // Automatic: If external cartridge is present, switch entire bus to external
        if (ext_cart) {
            internal = 0;
            external = 15;
        } else {
            internal = 15;
            external = 0;
        }
        break;
    case 1: // Internal: Force all internal resources
        internal = 15;
        external = 0;
        ext_cart = false;
        break;
    case 2: // External: Force all external resources
        internal = 0;
        external = 15;
        break;

    case 3: // Manual: Take settings from other config items
        ext_cart = false; // let's assume there is none

        switch (cfg->get_value(CFG_BUS_SHARING_ROM)) {
        case 0: // Internal
            internal |= 0x04;
            break;
        case 1: // External
            external |= 0x04;
            break;
        case 2: // Both
            internal |= 0x04;
            external |= 0x04;
            break;
        }

        switch (cfg->get_value(CFG_BUS_SHARING_IRQ)) {
        case 0: // Internal
            internal |= 0x08;
            break;
        case 1: // External
            external |= 0x08;
            break;
        case 2: // Both
            internal |= 0x08;
            external |= 0x08;
            break;
        }

        switch (cfg->get_value(CFG_BUS_SHARING_IO1)) {
        case 0: // Internal
            internal |= 0x01;
            break;
        case 1: // External
            external |= 0x01;
            break;
        case 2: // Both
            internal |= 0x01;
            external |= 0x01;
            break;
        }

        switch (cfg->get_value(CFG_BUS_SHARING_IO2)) {
        case 0: // Internal
            internal |= 0x02;
            break;
        case 1: // External
            external |= 0x02;
            break;
        case 2: // Both
            internal |= 0x02;
            external |= 0x02;
            break;
        }
    }

    C64_BUS_INTERNAL = internal;
    C64_BUS_EXTERNAL = external;

    return ext_cart;
}

void C64 :: EnableWriteMirroring(void)
{
    C64_BUS_BRIDGE = 0x01 | bus_mode_values[cfg->get_value(CFG_BUS_MODE)];
}
#endif

int C64 :: isMP3RamDrive(int drvNo)
{
    uint8_t* reu = (uint8_t *)(REU_MEMORY_BASE);
    uint8_t RealDrvType = reu[0xbb0e + drvNo];
    if (((reu[0xbb0e] == 0x03) && (reu[0xbb0f] == 0xA9) && (reu[0xbb10] == 0x06) && (reu[0xbb11] == 0x8D)) // Geos 64
#ifndef U64
        || ((reu[0xbb0e] == 0xDF) && (reu[0xbb0f] == 0xA5) && (reu[0xbb10] == 0x07) && (reu[0xbb11] == 0x8D)) // Geos 128
#endif
       )
    {
        RealDrvType = reu[0x798e + drvNo];
        if (RealDrvType > 0x83)
            RealDrvType = 0;
    }
    
    uint8_t ramBase = reu[0x7dc7 + drvNo] ;
    int drvType = 0;
    if (RealDrvType == 0x81) drvType = 1541;
    if (RealDrvType == 0x82) drvType = 1571;
    if (RealDrvType == 0x83) drvType = 1581;
    if (RealDrvType == 0x84) drvType = DRVTYPE_MP3_DNP;
    if (RealDrvType == 0xA4) drvType = DRVTYPE_MP3_DNP;
    if (ramBase > 0x40) drvType = 0;
    return drvType;
}

int C64 :: getSizeOfMP3NativeRamdrive(int devNo)
{
    uint8_t* reu = (uint8_t *)(REU_MEMORY_BASE);
    uint8_t DskDrvBaseL = reu[0xbafe + devNo];
    uint8_t DskDrvBaseH = reu[0xbafe + 4 + devNo];
    uint16_t dskDrvBase = (((uint16_t) DskDrvBaseH) << 8) | DskDrvBaseL;
    uint8_t noTracks = reu[dskDrvBase + 0x84];
    return ((uint32_t) noTracks) << 16;
}

void C64 :: get_eeprom_data(uint8_t *buffer)
{
    volatile uint8_t *eeprom = (volatile uint8_t *)(EEPROM_BASE);
    *eeprom = 1; // clear dirty flag
    memcpy(buffer, (void *)(eeprom + 2048), 2048);
}

void C64 :: set_eeprom_data(uint8_t *buffer)
{
    volatile uint8_t *eeprom = (volatile uint8_t *)(EEPROM_BASE);
    memcpy((void *)(eeprom + 2048), buffer, 2048);
    *eeprom = 1; // clear dirty flag
}

bool C64 :: get_eeprom_dirty(void)
{
    // Reading does not clear: the flag stays set until the contents are taken, in
    // get_eeprom_data() or set_eeprom_data(). Clearing it here lost the change to
    // whoever looked at it first, which System Info does.
    volatile uint8_t *eeprom = (volatile uint8_t *)(EEPROM_BASE);
    return (*eeprom != 0);
}

void C64 :: list_crts(ConfigItem *it, IndexedList<char *>& strings)
{
#ifndef NO_FILE_ACCESS
    // Always return at least the empty string
    char *empty = new char[1];
    *empty = 0;
    strings.append(empty);

    Path p;
    p.cd(CARTS_DIRECTORY);
    IndexedList<FileInfo *>infos(16, NULL);
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->get_directory(&p, infos, NULL);
    if (fres != FR_OK) {
        return;
    }

    for(int i=0;i<infos.get_elements();i++) {
        FileInfo *inf = infos[i];
        if (strcmp(inf->extension, "CRT") == 0) {
            char *s = new char[1+strlen(inf->lfname)];
            strcpy(s, inf->lfname);
            strings.append(s);
        }
        delete inf;
    }
#endif
}

void C64 :: list_kernals(ConfigItem *it, IndexedList<char *>& strings)
{
#if !U64
    // Always return at least the empty string
    char *empty = new char[1];
    *empty = 0;
    strings.append(empty);
#endif

#ifndef NO_FILE_ACCESS
    Path p;
    p.cd(ROMS_DIRECTORY);
    IndexedList<FileInfo *>infos(16, NULL);
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->get_directory(&p, infos, NULL);
    if (fres != FR_OK) {
        return;
    }

    for(int i=0;i<infos.get_elements();i++) {
        FileInfo *inf = infos[i];
        if (inf->size == 8192) { // TODO: Check first few bytes of the file to know if it is a kernal
            char *s = new char[1+strlen(inf->lfname)];
            strcpy(s, inf->lfname);
            strings.append(s);
        }
        delete inf;
    }
#endif
}

void C64 :: list_basics(ConfigItem *it, IndexedList<char *>& strings)
{
    // Always return at least the empty string
    char *empty = new char[1];
    *empty = 0;
    strings.append(empty);

#ifndef NO_FILE_ACCESS
    Path p;
    p.cd(ROMS_DIRECTORY);
    IndexedList<FileInfo *>infos(16, NULL);
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->get_directory(&p, infos, NULL);
    if (fres != FR_OK) {
        return;
    }

    for(int i=0;i<infos.get_elements();i++) {
        FileInfo *inf = infos[i];
        if (inf->size == 8192) { // TODO: Check first few bytes of the file to know if it is a basic
            char *s = new char[1+strlen(inf->lfname)];
            strcpy(s, inf->lfname);
            strings.append(s);
        }
        delete inf;
    }
#endif
}

void C64 :: list_chars(ConfigItem *it, IndexedList<char *>& strings)
{
    // Always return at least the empty string
    char *empty = new char[1];
    *empty = 0;
    strings.append(empty);

#ifndef NO_FILE_ACCESS
    Path p;
    p.cd(ROMS_DIRECTORY);
    IndexedList<FileInfo *>infos(16, NULL);
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->get_directory(&p, infos, NULL);
    if (fres != FR_OK) {
        return;
    }

    for(int i=0;i<infos.get_elements();i++) {
        FileInfo *inf = infos[i];
        if (inf->size == 4096) {
            char *s = new char[1+strlen(inf->lfname)];
            strcpy(s, inf->lfname);
            strings.append(s);
        }
        delete inf;
    }
#endif
}

void C64 :: measure_timing(uint8_t *buffer)
{
    uint8_t *wp = buffer;

    // Not inside a freeze or an unfreeze: the stop and the resume below must not be theirs.
    lock_ownership();
    bool i_stopped_it = false;
    if(!is_stopped()) {
        stop(false);
        i_stopped_it = true;
    }

    C64_POKE(0xD011, 0x0B);
    wait_ms(20);

    volatile uint8_t *measurement = (volatile uint8_t *)(CART_TIMING_BASE);
    volatile uint32_t *screen = (volatile uint32_t *)(C64_MEMORY_BASE + 0x400);
    volatile uint32_t *vic = (volatile uint32_t *)(C64_MEMORY_BASE + 0xD000);
    uint32_t old, newval;
    for (uint8_t edge=0x08; edge <= 0x0B; edge++) {
        // Test 0
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        old = *screen;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 1
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        *screen = 0x12345678;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 2
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        newval = *screen;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 3
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        *screen = old;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 4
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        old = *vic;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 5
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        *vic = 0x98765432;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 6
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        newval = *vic;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }

        // Test 7
        C64_PHI2_EDGE_RECOVER = edge; // trigger
        *vic = old;
        for(int j=0;j<2048;j++) {
            *(wp++) = measurement[j];
        }
    }

    C64_POKE(0xD011, 0x1B);

    if (i_stopped_it) {
        resume();
    }
    unlock_ownership();
}

void C64 :: setup_config_menu(void)
{
    ConfigGroup *grp = ConfigGroupCollection :: getGroup("Memory Configuration", SORT_ORDER_CFG_MEM);
    grp->append(cfg->find_item(CFG_C64_KERNFILE));
#ifdef U64
    grp->append(cfg->find_item(CFG_C64_BASIFILE)->set_item_altname("BASIC ROM"));
    grp->append(cfg->find_item(CFG_C64_CHARFILE)->set_item_altname("Character ROM"));
#endif
    grp->append(cfg->find_item(CFG_C64_CART_CRT));
    grp->append(ConfigItem :: separator());
    grp->append(cfg->find_item(CFG_C64_REU_EN));
    grp->append(cfg->find_item(CFG_C64_REU_SIZE)->set_item_altname("Size"));
    grp->append(ConfigItem :: separator());
    grp->append(cfg->find_item(CFG_CMD_ENABLE));
    grp->append(cfg->find_item(CFG_C64_MAP_SAMP)->set_item_altname("Ultimate Audio"));
    grp->append(ConfigItem :: separator());
}
