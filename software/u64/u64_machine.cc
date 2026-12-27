#include "u64.h"
#include "u64_machine.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>

namespace {

static uint8_t read_frozen_byte(volatile uint8_t *ram, bool freezerMenu, uint32_t address,
                                uint32_t *screen_backup, uint32_t *ram_backup)
{
    if (freezerMenu) {
        if ((address >= 1024) && (address < 2048)) {
            return ((uint8_t *)screen_backup)[address - 1024];
        }
        if ((address >= 2048) && (address < 4096)) {
            return ((uint8_t *)ram_backup)[address - 2048];
        }
    }
    return ram[address];
}

static void write_frozen_byte(volatile uint8_t *ram, bool freezerMenu, uint32_t address, uint8_t value,
                              uint32_t *screen_backup, uint32_t *ram_backup)
{
    if (freezerMenu) {
        if ((address >= 1024) && (address < 2048)) {
            ((uint8_t *)screen_backup)[address - 1024] = value;
            return;
        } else if ((address >= 2048) && (address < 4096)) {
            ((uint8_t *)ram_backup)[address - 2048] = value;
            return;
        }
    }
    ram[address] = value;
}

static void override_cpu_port(volatile uint8_t *ram, bool freezerMenu, uint8_t cpu_port,
                              uint8_t *saved_ddr, uint8_t *saved_port,
                              uint32_t *screen_backup, uint32_t *ram_backup)
{
    *saved_ddr = read_frozen_byte(ram, freezerMenu, 0x0000, screen_backup, ram_backup);
    *saved_port = read_frozen_byte(ram, freezerMenu, 0x0001, screen_backup, ram_backup);
    write_frozen_byte(ram, freezerMenu, 0x0000, (uint8_t)((*saved_ddr & 0xF8) | 0x07), screen_backup, ram_backup);
    write_frozen_byte(ram, freezerMenu, 0x0001, (uint8_t)((*saved_port & 0xF8) | (cpu_port & 0x07)), screen_backup, ram_backup);
    ram[0x0001];
    ram[0x0001];
}

static void restore_cpu_port(volatile uint8_t *ram, bool freezerMenu, uint8_t saved_ddr,
                             uint8_t saved_port, uint32_t *screen_backup, uint32_t *ram_backup)
{
    write_frozen_byte(ram, freezerMenu, 0x0000, saved_ddr, screen_backup, ram_backup);
    write_frozen_byte(ram, freezerMenu, 0x0001, saved_port, screen_backup, ram_backup);
    ram[0x0001];
    ram[0x0001];
}

static uint8_t read_visible_byte(volatile uint8_t *ram, bool freezerMenu, uint32_t address,
                                 uint32_t *screen_backup, uint32_t *ram_backup)
{
    uint8_t saved_memonly = C64_DMA_MEMONLY;

    C64_DMA_MEMONLY = 0;
    uint8_t value = read_frozen_byte(ram, freezerMenu, address, screen_backup, ram_backup);
    C64_DMA_MEMONLY = saved_memonly;
    return value;
}

static void write_visible_byte(volatile uint8_t *ram, bool freezerMenu, uint32_t address, uint8_t value,
                               uint32_t *screen_backup, uint32_t *ram_backup)
{
    uint8_t saved_memonly = C64_DMA_MEMONLY;

    C64_DMA_MEMONLY = 0;
    write_frozen_byte(ram, freezerMenu, address, value, screen_backup, ram_backup);
    C64_DMA_MEMONLY = saved_memonly;
}

static uint8_t read_cpu_mapped_byte(volatile uint8_t *ram, bool freezerMenu, uint32_t address, uint8_t cpu_port,
                                    uint32_t *screen_backup, uint32_t *ram_backup, uint32_t *color_backup)
{
    uint8_t raw = read_frozen_byte(ram, freezerMenu, address, screen_backup, ram_backup);

    if (address == 0x0000) {
        return (uint8_t)((raw & 0xF8) | 0x07);
    }
    if (address == 0x0001) {
        return (uint8_t)((raw & 0xF8) | (cpu_port & 0x07));
    }
    if (address >= 0xA000 && address <= 0xBFFF) {
        if ((cpu_port & 0x03) == 0x03) {
            return read_visible_byte(ram, freezerMenu, address, screen_backup, ram_backup);
        }
        return raw;
    }
    if (address >= 0xD000 && address <= 0xDFFF) {
        if ((cpu_port & 0x03) == 0x00) {
            return raw;
        }
        // While frozen the colour RAM holds the menu's colours; the C64's are in the backup.
        if ((cpu_port & 0x04) && freezerMenu && address >= 0xD800 && address < 0xDC00) {
            return ((uint8_t *)color_backup)[address - 0xD800];
        }
        // Character ROM or I/O both resolve through the live visible aperture.
        return read_visible_byte(ram, freezerMenu, address, screen_backup, ram_backup);
    }
    if (address >= 0xE000) {
        if (cpu_port & 0x02) {
            return read_visible_byte(ram, freezerMenu, address, screen_backup, ram_backup);
        }
        return raw;
    }
    return raw;
}

static void write_cpu_mapped_byte(volatile uint8_t *ram, bool freezerMenu, uint32_t address, uint8_t value, uint8_t cpu_port,
                                  uint32_t *screen_backup, uint32_t *ram_backup, uint32_t *color_backup)
{
    if (address >= 0xD000 && address <= 0xDFFF && (cpu_port & 0x03) != 0x00 && (cpu_port & 0x04)) {
        if (freezerMenu && address >= 0xD800 && address < 0xDC00) {
            ((uint8_t *)color_backup)[address - 0xD800] = value;
            return;
        }
        write_visible_byte(ram, freezerMenu, address, value, screen_backup, ram_backup);
        return;
    }
    write_frozen_byte(ram, freezerMenu, address, value, screen_backup, ram_backup);
}

static void copy_raw_block(volatile uint8_t *ram, bool freezerMenu, uint32_t address, uint8_t *dst, uint32_t len,
                           uint32_t *screen_backup, uint32_t *ram_backup)
{
    memcpy(dst, (const void *)(ram + address), len);

    if (freezerMenu) {
        uint32_t overlap;
        if ((address < 2048) && ((address + len) > 1024)) {
            uint32_t start = (address > 1024) ? address : 1024;
            uint32_t end = 2048;
            overlap = address + len - start;
            if (overlap > (end - start)) {
                overlap = end - start;
            }
            memcpy(dst + (start - address), ((uint8_t *)screen_backup) + (start - 1024), overlap);
        }
        if ((address < 4096) && ((address + len) > 2048)) {
            uint32_t start = (address > 2048) ? address : 2048;
            uint32_t end = 4096;
            overlap = address + len - start;
            if (overlap > (end - start)) {
                overlap = end - start;
            }
            memcpy(dst + (start - address), ((uint8_t *)ram_backup) + (start - 2048), overlap);
        }
    }
}

}

bool U64Machine :: before_memory_access(bool memOnly, bool *stopped_it) {
    bool freezerMenu = isFrozen;
    bool wasStopped = is_stopped();

    if (stopped_it) {
        *stopped_it = (!freezerMenu && !wasStopped);
    }
    if (!freezerMenu && !wasStopped) {
        stop(false);
    }
    portENTER_CRITICAL();
    C64_DMA_MEMONLY = memOnly ? 1 : 0;
    return freezerMenu;
}

void U64Machine :: after_memory_access(uint8_t *pb, bool freezerMenu, bool stopped_it) {
    C64_DMA_MEMONLY = 0;
    portEXIT_CRITICAL();
    if (!freezerMenu && stopped_it) {
        resume();
    } else if (pb && freezerMenu) {
        // if we were in freezer menu, the backup of the 1K-4K RAM should be used to restore memory
        memcpy(pb + 1024, screen_backup, 1024);
        memcpy(pb + 2048, ram_backup, 2048);
    }
}

// clear_ram and get_all_memory move all 64K through the C64 memory window, about 68 ms, with the
// C64 stopped. They do it with the scheduler suspended rather than in a critical section: no other
// task can touch the window or C64_DMA_MEMONLY meanwhile, which is the exclusion the critical
// section gave, and interrupts are still served. With the C64 stopped, nothing it does can raise the
// one interrupt that uses the window (U64Config::unlock_irq, raised by the C64's unlock write).
void U64Machine :: get_all_memory(uint8_t *pb)
{
    // RAM only: through the bus a frozen machine shows the freezer's Ultimax cart, a running one its ROMs and I/O.
    bool freezerMenu = isFrozen;
    bool stopped_it = (!freezerMenu && !is_stopped());
    if (stopped_it) {
        stop(false);
    }
    vTaskSuspendAll();
    C64_DMA_MEMONLY = 1;
    memcpy(pb, (uint8_t *)C64_MEMORY_BASE, 65536);
    C64_DMA_MEMONLY = 0;
    xTaskResumeAll();
    if (stopped_it) {
        resume();
    } else if (freezerMenu) {
        // if we were in freezer menu, the backup of the 1K-4K RAM should be used to restore memory
        memcpy(pb + 1024, screen_backup, 1024);
        memcpy(pb + 2048, ram_backup, 2048);
    }
}

void U64Machine :: read_block(uint16_t address, uint8_t *dst, uint32_t len)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(isFrozen, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;

    copy_raw_block(ram, freezerMenu, address, dst, len, screen_backup, ram_backup);

    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: read_cpu_block(uint16_t address, uint8_t *dst, uint32_t len, uint8_t cpu_port)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(true, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;
    uint8_t saved_ddr = 0;
    uint8_t saved_port = 0;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;
    override_cpu_port(ram, freezerMenu, cpu_port, &saved_ddr, &saved_port,
                      screen_backup, ram_backup);
    for (uint32_t offset = 0; offset < len; offset++) {
        dst[offset] = read_cpu_mapped_byte(ram, freezerMenu,
                                           (uint16_t)(address + offset),
                                           cpu_port, screen_backup,
                                           ram_backup, color_backup);
    }
    restore_cpu_port(ram, freezerMenu, saved_ddr, saved_port, screen_backup,
                     ram_backup);
    C64_SERVE_CONTROL = saved_serve;
    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: read_visible_block(uint16_t address, uint8_t *dst, uint32_t len)
{
    bool freezerMenu = isFrozen;
    bool wasStopped = is_stopped();
    uint8_t saved_memonly = C64_DMA_MEMONLY;
    if (!freezerMenu && !wasStopped) {
        stop(false);
    }
    portENTER_CRITICAL();
    C64_DMA_MEMONLY = 0;
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;

    for (uint32_t offset = 0; offset < len; offset++) {
        uint32_t current = address + offset;
        uint8_t byte = ram[current];

        if (freezerMenu) {
            byte = read_frozen_byte(ram, true, current, screen_backup, ram_backup);
        }
        dst[offset] = byte;
    }

    C64_SERVE_CONTROL = saved_serve;
    C64_DMA_MEMONLY = saved_memonly;
    portEXIT_CRITICAL();

    if (!freezerMenu && !wasStopped) {
        resume();
    }
}

// C64_DMA_MEMONLY also applies to a write that is still on its way to the C64's bus. The probes below
// therefore read the window after a write or a switch, so that the next step finds it finished.
static uint8_t read_through_cpu_map(volatile uint8_t *ram, uint16_t address)
{
    C64_DMA_MEMONLY = 0;
    ram[address];
    uint8_t value = ram[address];
    C64_DMA_MEMONLY = 1;
    ram[address];
    return value;
}

static void write_and_wait(volatile uint8_t *ram, uint16_t address, uint8_t value)
{
    ram[address] = value;
    ram[address];
}

// True if the CPU reads RAM at address: its view follows a change of the RAM, which is put back.
static bool cpu_reads_ram(volatile uint8_t *ram, uint16_t address)
{
    uint8_t saved = ram[address];
    uint8_t changed = (uint8_t)~read_through_cpu_map(ram, address);
    write_and_wait(ram, address, changed);
    bool follows = (read_through_cpu_map(ram, address) == changed);
    write_and_wait(ram, address, saved);
    return follows;
}

// True if a CPU write to the colour RAM address lands in I/O. It writes back what the CPU reads
// there, so the colour RAM keeps its value; the RAM underneath is put back.
static bool cpu_writes_io(volatile uint8_t *ram, uint16_t address)
{
    uint8_t saved = ram[address];
    uint8_t value = read_through_cpu_map(ram, address);
    write_and_wait(ram, address, (uint8_t)~value);
    C64_DMA_MEMONLY = 0;
    ram[address];
    write_and_wait(ram, address, value);
    C64_DMA_MEMONLY = 1;
    ram[address];
    bool io = (ram[address] != value);
    write_and_wait(ram, address, saved);
    return io;
}

// The RAM under $00/$01 does not hold the 6510's port: a CPU write there stores the VIC-II's byte.
// The memory map does follow the port, so the bank is read from that, without running code on the
// 6510. Banks 0 and 4 map the same memory; both answer 4. A cartridge that maps ROM at $A000 hides
// LORAM: its banks 2 and 6 answer 3 and 7. An Ultimax cartridge hides the port; the answer is 7.
// The VIC-II keeps running, so the bytes changed lie outside every bitmap and visible screen cell.
uint8_t U64Machine :: get_cpu_port(void)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(true, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;
    uint8_t port = 0x04;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;
    if (!cpu_reads_ram(ram, 0xDBE8)) {
        port = cpu_writes_io(ram, 0xDBE8) ? 0x04 : 0x00;
        if (cpu_reads_ram(ram, 0xFFF8)) {
            port |= 0x01;
        } else {
            port |= cpu_reads_ram(ram, 0xBFF8) ? 0x02 : 0x03;
        }
    }
    C64_SERVE_CONTROL = saved_serve;

    after_memory_access(0, freezerMenu, stopped_it);
    return port;
}

uint8_t U64Machine :: peek(uint16_t address) 
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(isFrozen, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t byte = read_frozen_byte(ram, freezerMenu, address, screen_backup, ram_backup);

    after_memory_access(0, freezerMenu, stopped_it);
    return byte;
}

uint8_t U64Machine :: peek_raw(uint16_t address)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(true, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;
    uint8_t byte = read_frozen_byte(ram, freezerMenu, address, screen_backup, ram_backup);
    C64_SERVE_CONTROL = saved_serve;

    after_memory_access(0, freezerMenu, stopped_it);
    return byte;
}

uint8_t U64Machine :: peek_cpu(uint16_t address, uint8_t cpu_port)
{
    uint8_t byte = 0;
    read_cpu_block(address, &byte, 1, cpu_port);
    return byte;
}

uint8_t U64Machine :: peek_visible(uint16_t address)
{
    bool freezerMenu = isFrozen;
    bool wasStopped = is_stopped();
    uint8_t saved_memonly = C64_DMA_MEMONLY;
    if (!freezerMenu && !wasStopped) {
        stop(false);
    }
    portENTER_CRITICAL();
    C64_DMA_MEMONLY = 0;
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;

    uint8_t byte = ram[address];

    if (freezerMenu) {
        byte = read_frozen_byte(ram, true, address, screen_backup, ram_backup);
    }

    C64_SERVE_CONTROL = saved_serve;
    C64_DMA_MEMONLY = saved_memonly;
    portEXIT_CRITICAL();

    if (!freezerMenu && !wasStopped) {
        resume();
    }
    return byte;
}

void U64Machine :: poke(uint16_t address, uint8_t byte)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(isFrozen, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;

    write_frozen_byte(ram, freezerMenu, address, byte, screen_backup, ram_backup);

    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: poke_raw(uint16_t address, uint8_t byte)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(true, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;
    write_frozen_byte(ram, freezerMenu, address, byte, screen_backup, ram_backup);
    C64_SERVE_CONTROL = saved_serve;

    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: poke_cpu_rom(volatile uint8_t *image_ptr, uint8_t byte)
{
    if (!image_ptr) {
        return;
    }
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(true, &stopped_it);
    uint8_t saved_serve = C64_SERVE_CONTROL;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;
    *image_ptr = byte;
    C64_SERVE_CONTROL = saved_serve;

    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: poke_cpu(uint16_t address, uint8_t byte, uint8_t cpu_port)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(true, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;
    uint8_t saved_serve = C64_SERVE_CONTROL;

    C64_SERVE_CONTROL = saved_serve | SERVE_WHILE_STOPPED;
    write_cpu_mapped_byte(ram, freezerMenu, address, byte, cpu_port, screen_backup, ram_backup, color_backup);
    C64_SERVE_CONTROL = saved_serve;
    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: poke_visible(uint16_t address, uint8_t byte)
{
    bool stopped_it = false;
    bool freezerMenu = before_memory_access(false, &stopped_it);
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;

    write_frozen_byte(ram, freezerMenu, address, byte, screen_backup, ram_backup);

    // Flush read, as dma_transfer_frozen documents: a write does not stall on
    // the bus, so without this it can still be on its way out when
    // after_memory_access puts the mode back, and is then lost.
    (void)ram[address];

    after_memory_access(0, freezerMenu, stopped_it);
}

void U64Machine :: clear_ram()
{
#ifndef RECOVERYAPP
    // Clear RAM from $0000 to $FFFF
    extern const uint8_t _raminit_bin_start[65536];
    volatile uint8_t *ram = (volatile uint8_t *)C64_MEMORY_BASE;

    bool freezerMenu = isFrozen;
    if (!freezerMenu) {
        stop(false);
    }
    vTaskSuspendAll(); // see get_all_memory
    C64_DMA_MEMONLY = 1;
    memcpy((uint8_t*)ram, _raminit_bin_start, 65536);
    C64_DMA_MEMONLY = 0;
    xTaskResumeAll();
    if (!freezerMenu) {
        resume();
    } else { // if we were in freezer menu, the backup of the 1K-4K RAM should be used
        // restore memory
        memcpy(screen_backup, _raminit_bin_start + 1024, 1024);
        memcpy(ram_backup, _raminit_bin_start + 2048, 2048);
    }
#endif
}
