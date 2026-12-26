/*
 * A context switch requested in an interrupt pass has to happen at the end of that pass.
 * The test runs the RISC-V or the Nios II dispatcher with the UCI interrupt handler of
 * command_intf.cc.
 */
#include "command_intf.h"

#include <stdio.h>

// --- what the dispatcher calls (riscv_irq_dispatcher.cpp, nios_irq_dispatcher.cpp) --

#define ITU_IRQ_ACTIVE_REG 0x05

static uint8_t itu_active;
static int switches;

extern "C" {
void run_interrupt_pass(void);
uint8_t itu_model_read(int reg) { return (reg == ITU_IRQ_ACTIVE_REG) ? itu_active : 0; }
void itu_model_write(int, uint8_t) { }
void vTaskSwitchContext(void) { switches++; }
BaseType_t xTaskIncrementTick(void) { return pdFALSE; }
// Stand-ins for the other handlers; their switch request comes from the dispatcher.
void RmiiRxInterruptHandler(void) { }
void ResetInterruptHandlerU64(void) { }
uint8_t tape_recorder_irq(void) { return 0; }
uint8_t usb_irq(void) { return 0; }
BaseType_t command_interface_irq(void);
void outbyte(int c) { putchar(c); }
}

// --- the command interface registers, which the handler only passes on --------------

static uint8_t memory[0x1000];
uint8_t *uci_model_memory(void) { return memory; }
uint8_t uci_model_read(int) { return 0; }
void uci_model_write(int, uint8_t) { }

// --- the cases ------------------------------------------------------------------------

#define PEND_RESET 0x80
#define PEND_RMII  0x20
#define PEND_UCI   0x10

static int failures = 0;

static void expect(const char *name, long value, long wanted)
{
    if (value != wanted) {
        failures++;
        printf("FAIL %s: got %ld, expected %ld\n", name, value, wanted);
    }
}

static void expect_switches(const char *name, uint8_t pending, bool uci_wakes, int wanted)
{
    uint8_t item;
    while (xQueueReceive(cmd_if.queue, &item, 0) == pdTRUE) {
    }
    host_rtos_isr_wakes() = uci_wakes;
    itu_active = pending;
    switches = 0;
    run_interrupt_pass();
    expect(name, switches, wanted);
}

int main()
{
    host_rtos_isr_wakes() = false;
    expect("handler, no task woken", command_interface_irq(), pdFALSE);
    host_rtos_isr_wakes() = true;
    expect("handler, task woken", command_interface_irq(), pdTRUE);

    expect_switches("UCI alone, no task woken", PEND_UCI, false, 0);
    expect_switches("UCI alone, task woken", PEND_UCI, true, 1);
    expect_switches("reset, then UCI that wakes nothing", PEND_RESET | PEND_UCI, false, 1);
    expect_switches("Ethernet, then UCI that wakes nothing", PEND_RMII | PEND_UCI, false, 1);

    printf("irq switch (%s): %d failures\n", DISPATCHER, failures);
    return failures ? 1 : 0;
}
