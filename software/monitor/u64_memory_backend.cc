#include "u64_memory_backend.h"
#include "monitor_debug_u64.h"
#include "u64_machine.h"
#include "u64.h"
#include "filemanager.h"

#include <string.h>

extern uint8_t _default_kernal_65_start[8192];
extern uint8_t _default_chars_bin_start[4096];

namespace {

// S25FLxxxL_Flash::read_page fills these with 32-bit-word writes needing
// 4-byte alignment; plain byte-aligned uint8_t arrays could land unaligned
// depending on .bss layout, causing a Nios2 unaligned 32-bit store trap when
// the KERNAL ROM cache loads on monitor entry.
alignas(4) static uint8_t monitor_basic_rom[8192];
alignas(4) static uint8_t monitor_kernal_rom[8192];
alignas(4) static uint8_t monitor_char_rom[4096];

static void snapshot_u64_rom(volatile uint8_t *src, uint8_t *dst, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++) {
        dst[i] = src[i];
    }
}

static bool rom_is_all_zero(const uint8_t *data, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

}

void U64MemoryBackend :: load_monitor_char_rom_cache(C64 *machine)
{
    FRESULT fres = FR_NOT_READY;
    if (machine) {
        fres = FileManager :: getFileManager()->load_file(ROMS_DIRECTORY,
                                                          machine->get_cfg_string(CFG_C64_CHARFILE),
                                                          monitor_char_rom,
                                                          sizeof(monitor_char_rom),
                                                          NULL);
    }
    if (fres != FR_OK) {
        memcpy(monitor_char_rom, _default_chars_bin_start, sizeof(monitor_char_rom));
    }
}

static void load_monitor_basic_rom_cache(C64 *machine)
{
    if (machine) {
        FileManager :: getFileManager()->load_file(ROMS_DIRECTORY,
                                                   machine->get_cfg_string(CFG_C64_BASIFILE),
                                                   monitor_basic_rom,
                                                   sizeof(monitor_basic_rom),
                                                   NULL);
    }
}

static void load_monitor_kernal_rom_cache(C64 *machine)
{
    FRESULT fres = FR_NOT_READY;
    if (machine) {
        fres = FileManager :: getFileManager()->load_file(ROMS_DIRECTORY,
                                                          machine->get_cfg_string(CFG_C64_KERNFILE),
                                                          monitor_kernal_rom,
                                                          sizeof(monitor_kernal_rom),
                                                          NULL);
    }
    if (fres != FR_OK) {
        memcpy(monitor_kernal_rom, _default_kernal_65_start, sizeof(monitor_kernal_rom));
    }
}

void U64MemoryBackend :: load_monitor_rom_cache(C64 *machine)
{
    snapshot_u64_rom((volatile uint8_t *)U64_BASIC_BASE, monitor_basic_rom, sizeof(monitor_basic_rom));
    snapshot_u64_rom((volatile uint8_t *)U64_KERNAL_BASE, monitor_kernal_rom, sizeof(monitor_kernal_rom));

    if (rom_is_all_zero(monitor_basic_rom, sizeof(monitor_basic_rom))) {
        load_monitor_basic_rom_cache(machine);
    }
    if (rom_is_all_zero(monitor_kernal_rom, sizeof(monitor_kernal_rom))) {
        load_monitor_kernal_rom_cache(machine);
    }
    load_monitor_char_rom_cache(machine);
}

enum CpuRegionMapping {
    MAP_RAM = 0,
    MAP_BASIC,
    MAP_CHAR,
    MAP_IO,
    MAP_KERNAL,
};

static CpuRegionMapping cpu_region_mapping(uint16_t address, uint8_t cpu_port)
{
    cpu_port &= 0x07;

    if (address >= 0xA000 && address <= 0xBFFF) {
        return ((cpu_port & 0x03) == 0x03) ? MAP_BASIC : MAP_RAM;
    }
    if (address >= 0xD000 && address <= 0xDFFF) {
        if ((cpu_port & 0x03) == 0x00) {
            return MAP_RAM;
        }
        return (cpu_port & 0x04) ? MAP_IO : MAP_CHAR;
    }
    if (address >= 0xE000) {
        return (cpu_port & 0x02) ? MAP_KERNAL : MAP_RAM;
    }
    return MAP_RAM;
}

// Outside the banked windows the live bus is used, so cartridge ROM shows. Inside them
// the monitor's bank decides: DMA cannot read the 6510's port, only the RAM beneath it.
static bool uses_live_mapping_for_address(uint16_t address)
{
    return address < 0xA000 || (address >= 0xC000 && address < 0xD000);
}

bool U64MemoryBackend :: freeze_available(void) const
{
    return machine && !machine->is_accessible();
}

bool U64MemoryBackend :: read_monitor_rom_byte(uint16_t address, uint8_t cpu_port, uint8_t *value) const
{
    switch (cpu_region_mapping(address, cpu_port)) {
        case MAP_BASIC:
            *value = monitor_basic_rom[address - 0xA000];
            return true;
        case MAP_CHAR:
            *value = monitor_char_rom[address - 0xD000];
            return true;
        case MAP_KERNAL:
            *value = monitor_kernal_rom[address - 0xE000];
            return true;
        default:
            return false;
    }
}

bool U64MemoryBackend :: known_live_cpu_port(uint8_t *out) const
{
    if (!observed_live_cpu_port_valid) {
        return false;
    }
    if (out) {
        *out = observed_live_cpu_port & 0x07;
    }
    return true;
}

void U64MemoryBackend :: begin_session(void)
{
    // Do NOT freeze the C64 by default — per-access DMA stops handle the
    // brief pauses required to read/write memory. The user can opt in via
    // the monitor's Z (freeze) toggle, which calls set_frozen(true).
    stopped_machine_for_session = false;
    load_monitor_rom_cache(machine);
}

void U64MemoryBackend :: end_session(void)
{
    if (machine && stopped_machine_for_session) {
        machine->end_stopped_session(stopped_machine_for_session);
        stopped_machine_for_session = false;
    }
}

void U64MemoryBackend :: set_frozen(bool on)
{
    if (!machine) {
        return;
    }

    if (on && !stopped_machine_for_session) {
        stopped_machine_for_session = machine->begin_stopped_session();
        load_monitor_rom_cache(machine);
    } else if (!on && stopped_machine_for_session) {
        machine->end_stopped_session(stopped_machine_for_session);
        stopped_machine_for_session = false;
    }
}

bool U64MemoryBackend :: reset_machine(void)
{
    if (!machine) {
        return false;
    }
    clear_observed_live_cpu_port();
    if (stopped_machine_for_session) {
        machine->end_stopped_session(stopped_machine_for_session);
        stopped_machine_for_session = false;
    }
    if (machine->is_accessible()) {
        machine->unfreeze();
    }
    machine->reset();
    load_monitor_rom_cache(machine);
    return true;
}

uint8_t U64MemoryBackend :: read(uint16_t address)
{
    if (!machine) {
        return 0;
    }

    uint8_t cpu_port = get_monitor_cpu_port();
    uint8_t rom_value = 0;

    if (read_monitor_rom_byte(address, cpu_port, &rom_value)) {
        return rom_value;
    }
    if (machine->is_accessible() || !uses_live_mapping_for_address(address)) {
        return machine->peek_cpu(address, cpu_port);
    }
    return machine->peek(address);
}

void U64MemoryBackend :: write(uint16_t address, uint8_t value)
{
    if (!machine) {
        return;
    }

    uint8_t cpu_port = get_monitor_cpu_port();

    if (machine->is_accessible() || !uses_live_mapping_for_address(address)) {
        machine->poke_cpu(address, value, cpu_port);
        return;
    }
    machine->poke(address, value);
}

void U64MemoryBackend :: read_block(uint16_t address, uint8_t *dst, uint16_t len)
{
    while (len) {
        *dst++ = read(address++);
        len--;
    }
}

uint8_t U64MemoryBackend :: get_live_cpu_port(void)
{
    // Live cpu_port priority: (1) the port captured at the last debug stop;
    // (2) when frozen, the monitor's view bank (the freezer's own map is in
    // place); (3) else the bank the C64's memory map shows.
    if (observed_live_cpu_port_valid) {
        return observed_live_cpu_port & 0x07;
    }
    if (machine && machine->is_accessible()) {
        return get_monitor_cpu_port();
    }
    return machine ? machine->get_cpu_port() : 0;
}

void U64MemoryBackend :: set_observed_live_cpu_port(uint8_t cpu_port)
{
    observed_live_cpu_port = cpu_port & 0x07;
    observed_live_cpu_port_valid = true;
}

void U64MemoryBackend :: clear_observed_live_cpu_port(void)
{
    observed_live_cpu_port_valid = false;
}

uint8_t U64MemoryBackend :: get_live_vic_bank(void)
{
    if (!machine) {
        return 0;
    }

    // A held menu has made the bank pins inputs (init_io), so a live $DD00
    // reads bank 0; the program's value is in the freeze backup.
    uint8_t dd00 = machine->is_accessible() ? machine->get_frozen_cia2_porta()
                                            : machine->peek_cpu(0xDD00, 0x07);
    return (uint8_t)(3 - (dd00 & 0x03));
}

void U64MemoryBackend :: set_live_vic_bank(uint8_t vic_bank)
{
    if (machine && machine->is_accessible()) {
        // restore_io() writes the backup to $DD00 when the menu lets go.
        uint8_t porta = machine->get_frozen_cia2_porta();
        machine->set_frozen_cia2_porta((uint8_t)((porta & 0xFC) | (uint8_t)(3 - (vic_bank & 0x03))));
        return;
    }
    MemoryBackend :: set_live_vic_bank(vic_bank);
}

uint8_t U64MemoryBackend :: monitor_poll_hz(void) const
{
    return (C64_VIDEOFORMAT & VIDEO_FMT_60_HZ) ? 60 : 50;
}

DebugSession *U64MemoryBackend :: create_debug_session(void)
{
    return create_u64_debug_session(this);
}
