/*
 * fpga_jtag.c
 *
 * The TAP sequences are those of software/u64ctrl/main/jtag.c. The pins are
 * driven only for the length of a call and are inputs otherwise, so that a
 * programmer on the same header is not disturbed.
 */
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "pinout.h"
#include "fpga_jtag.h"

#define ECP5_IR_LENGTH   8
#define ECP5_READ_ID     0xE0
#define ECP5_LSC_REFRESH 0x79

// Precondition: clock is low
static void raw_tms(uint32_t data, int length)
{
    for (int i = 0; i < length; i++) {
        gpio_set_level(PIN_JTAG_TMS, data & 1);
        data >>= 1;
        gpio_set_level(PIN_JTAG_TCK, 1);
        gpio_set_level(PIN_JTAG_TCK, 0);
    }
}

static void pins_drive(void)
{
    gpio_config_t out = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << PIN_JTAG_TCK) | (1ULL << PIN_JTAG_TMS) | (1ULL << PIN_JTAG_TDI),
        .pull_down_en = 0,
        .pull_up_en = 0,
    };
    gpio_config_t in = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = (1ULL << PIN_JTAG_TDO),
        .pull_down_en = 0,
        .pull_up_en = 1,
    };
    gpio_set_level(PIN_JTAG_TCK, 0);
    gpio_set_level(PIN_JTAG_TMS, 0);
    gpio_set_level(PIN_JTAG_TDI, 0);
    gpio_config(&out);
    gpio_config(&in);
}

static void pins_release(void)
{
    gpio_config_t in = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = (1ULL << PIN_JTAG_TCK) | (1ULL << PIN_JTAG_TMS) | (1ULL << PIN_JTAG_TDI) | (1ULL << PIN_JTAG_TDO),
        .pull_down_en = 0,
        .pull_up_en = 0,
    };
    gpio_config(&in);
}

static void reset_to_idle(void)
{
    raw_tms(0x1F, 6); // 1, 1, 1, 1, 1, 0
}

// Precondition: Run-Test/Idle. Ends there.
static void instruction(uint32_t inst)
{
    raw_tms(0x03, 4); // 1, 1, 0, 0: Shift-IR
    for (int i = 0; i < ECP5_IR_LENGTH; i++) {
        gpio_set_level(PIN_JTAG_TDI, inst & 1);
        gpio_set_level(PIN_JTAG_TMS, (i == ECP5_IR_LENGTH - 1) ? 1 : 0);
        inst >>= 1;
        gpio_set_level(PIN_JTAG_TCK, 1);
        gpio_set_level(PIN_JTAG_TCK, 0);
    }
    raw_tms(0x01, 2); // 1, 0: Update-IR, Run-Test/Idle
}

uint32_t fpga_jtag_idcode(void)
{
    uint32_t idcode = 0;

    pins_drive();
    reset_to_idle();
    instruction(ECP5_READ_ID);
    raw_tms(0x01, 3); // 1, 0, 0: Shift-DR
    gpio_set_level(PIN_JTAG_TDI, 0);
    for (int i = 0; i < 32; i++) {
        if (gpio_get_level(PIN_JTAG_TDO)) {
            idcode |= (1UL << i);
        }
        gpio_set_level(PIN_JTAG_TMS, (i == 31) ? 1 : 0);
        gpio_set_level(PIN_JTAG_TCK, 1);
        gpio_set_level(PIN_JTAG_TCK, 0);
    }
    raw_tms(0x01, 2);  // 1, 0: Update-DR, Run-Test/Idle
    raw_tms(0x1F, 5);  // Test-Logic-Reset
    pins_release();
    return idcode;
}

int fpga_jtag_is_ecp5(uint32_t idcode)
{
    // Lattice (manufacturer 0x043), family LFE5U / LFE5UM / LFE5UM5G. The
    // top nibble tells them apart and the size is in bits 12 to 15.
    return (idcode & 0x0FFF0FFF) == 0x01110043;
}

void fpga_jtag_refresh(void)
{
    pins_drive();
    reset_to_idle();
    instruction(ECP5_LSC_REFRESH);
    // The device starts to load in Run-Test/Idle. It wants clocks there, and
    // some milliseconds.
    for (int i = 0; i < 100; i++) {
        gpio_set_level(PIN_JTAG_TCK, 1);
        gpio_set_level(PIN_JTAG_TCK, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    pins_release();
}
