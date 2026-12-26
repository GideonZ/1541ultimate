// Boot ROM of the Ultimate 64 (Cyclone V) with the RiscV core. It calibrates the DDR2 memory,
// and starts the application from flash.

#include "u2p.h"
#include "itu.h"
#include "iomap.h"

#define W25Q_ContinuousArrayRead_LowFrequency       0x03

#define SPI_FLASH_DATA     *((volatile uint8_t *)(FLASH_BASE + 0x00))
#define SPI_FLASH_DATA_32  *((volatile uint32_t*)(FLASH_BASE + 0x00))
#define SPI_FLASH_CTRL     *((volatile uint8_t *)(FLASH_BASE + 0x08))

#define SPI_FORCE_SS 0x01

#define APPL_FLASH_ADDR 0x290000
#define MAX_APPL_SIZE   0x170000

// First instruction of crt0.S: csrrci zero, mstatus, 8. The flash may still have an application
// for the Nios II, at the same address.
#define CRT0_FIRST_INSTRUCTION 0x30047073

void ddr2_calibrate(void);
void hexword(uint32_t val);

void outbyte(int c)
{
    // Wait for space in FIFO
    while (ioRead8(UART_FLAGS) & UART_TxFifoFull)
        ;
    ioWrite8(UART_DATA, c);
}

void my_puts(const char *str)
{
    while(*str) {
        outbyte(*(str++));
    }
}

int main()
{
    my_puts("\r\nU64 RiscV\r\n");
    ddr2_calibrate();

    SPI_FLASH_CTRL = SPI_FORCE_SS; // drive CSn low
    SPI_FLASH_DATA = W25Q_ContinuousArrayRead_LowFrequency;
    SPI_FLASH_DATA = (uint8_t)(APPL_FLASH_ADDR >> 16);
    SPI_FLASH_DATA = (uint8_t)(APPL_FLASH_ADDR >> 8);
    SPI_FLASH_DATA = (uint8_t)(APPL_FLASH_ADDR);

    uint32_t *dest       = (uint32_t *)SPI_FLASH_DATA_32;
    int      length      = (int)SPI_FLASH_DATA_32;
    uint32_t run_address = SPI_FLASH_DATA_32;

    hexword((uint32_t)dest);
    hexword(length);
    hexword(run_address);

    if ((length > 0) && (length <= MAX_APPL_SIZE)) {
        while(length > 0) {
            *(dest++) = SPI_FLASH_DATA_32;
            length -= 4;
        }
        SPI_FLASH_CTRL = 0; // reset SPI chip select to idle

        if (*(volatile uint32_t *)run_address == CRT0_FIRST_INSTRUCTION) {
            my_puts("Running\r\n");
            ((void (*)(void))run_address)();
        }
        my_puts("Not a RiscV application");
    } else {
        SPI_FLASH_CTRL = 0;
        my_puts("Flash empty");
    }

    my_puts("; waiting for debugger.\r\n");
    while(1) {
        __asm__("nop");
    }
    return 0;
}
