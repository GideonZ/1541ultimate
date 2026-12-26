// The interrupt dispatcher of riscv_main.c, against the interrupt controller model in
// irq_switch_test.cpp. Its own translation unit, so that the test and command_intf.cc
// override its weak default handlers, as they do on the device.
#include "FreeRTOS.h"

#define OS 1
#define ITU_IRQ_CLEAR     0x04
#define ITU_IRQ_ACTIVE    0x05
#define ITU_IRQ_HIGH_EN   0x27
#define ITU_IRQ_HIGH_ACT  0x28

extern "C" {
uint8_t itu_model_read(int reg);
void itu_model_write(int reg, uint8_t value);
BaseType_t xTaskIncrementTick(void);
void vTaskSwitchContext(void);
void *freertos_risc_v_trap_handler;

#define ioRead8(reg)        itu_model_read(reg)
#define ioWrite8(reg, val)  itu_model_write(reg, val)
#include "riscvIrqDispatcher.inc"

void run_interrupt_pass(void)
{
    freertos_risc_v_application_interrupt_handler();
}
}
