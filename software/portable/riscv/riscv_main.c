/*
 * nios_main.c
 *
 *  Created on: May 6, 2016
 *      Author: gideon
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include "mdio.h"
#include "dump_hex.h"
#include "iomap.h"
#include "itu.h"
#include "profiler.h"
#include "usb_nano.h"

#if OS
#include "FreeRTOS.h"
#include "task.h"
#endif

void print_tasks(void);

typedef uint8_t (*irq_function_t)(void *context);

typedef struct{
    irq_function_t handler;
    void *context;
} IrqHandler_t;

#define HIGH_IRQS 7
static IrqHandler_t high_irqs[HIGH_IRQS];

void install_high_irq(int irqNr, irq_function_t func, void *context)
{
    if (irqNr < HIGH_IRQS) {
        high_irqs[irqNr].handler = func;
        high_irqs[irqNr].context = context;
        ioWrite8(ITU_IRQ_HIGH_EN, ioRead8(ITU_IRQ_HIGH_EN) | (1 << irqNr));
    }
}

void deinstall_high_irq(int irqNr)
{
    if (irqNr < HIGH_IRQS) {
        ioWrite8(ITU_IRQ_HIGH_EN, ioRead8(ITU_IRQ_HIGH_EN) & ~(1 << irqNr));
        high_irqs[irqNr].handler = NULL;
        high_irqs[irqNr].context = NULL;
    }
}

void ResetInterruptHandlerCmdIf(void) __attribute__ ((weak));
void ResetInterruptHandlerU64(void) __attribute__ ((weak));
void RmiiRxInterruptHandler(void) __attribute__ ((weak));
uint8_t command_interface_irq(void) __attribute__ ((weak));
uint8_t tape_recorder_irq(void) __attribute__ ((weak));
uint8_t usb_irq(void) __attribute__ ((weak));

uint8_t command_interface_irq(void) {
    return 0;
}

void RmiiRxInterruptHandler() {

}

void ResetInterruptHandlerCmdIf()
{
}

void ResetInterruptHandlerU64()
{
}

extern void *freertos_risc_v_trap_handler;

#if OS
void freertos_risc_v_application_interrupt_handler(void)
{
	static uint8_t pending;
	/* Which interrupts are pending? */
	pending = ioRead8(ITU_IRQ_ACTIVE);
	ioWrite8(ITU_IRQ_CLEAR, pending);

	BaseType_t do_switch = pdFALSE;

	if (pending & 0x80) {
        ResetInterruptHandlerCmdIf();
	    ResetInterruptHandlerU64();
	    do_switch = pdTRUE;
	}
	if (pending & 0x20) {
		RmiiRxInterruptHandler();
		do_switch = pdTRUE;
	}
	if (pending & 0x10) {
		do_switch |= command_interface_irq();
	}
	if (pending & 0x08) {
		do_switch |= tape_recorder_irq();
	}
	if (pending & 0x04) {
		do_switch |= usb_irq();
	}

//    if (pending & 0x02) {
//	    do_switch |= uart_irq();
//	}

	if (pending & 0x01) {
		do_switch |= xTaskIncrementTick();
	}

	uint8_t h = ioRead8(ITU_IRQ_HIGH_ACT);
	for(int i=0;(h != 0) && (i < HIGH_IRQS); i++, h>>=1) {
	    if (h & 1) {
	        if (high_irqs[i].handler) {
	            // Run handler with context parameter if installed
	            do_switch |= high_irqs[i].handler(high_irqs[i].context);
	        } else {
	            // Turn off interrupt if no handler was installed
	            ioWrite8(ITU_IRQ_HIGH_EN, ioRead8(ITU_IRQ_HIGH_EN) & ~(1 << i));
	        }
	    }
	}

	if (do_switch != pdFALSE) {
		vTaskSwitchContext();
	}
}
#endif

void ultimate_main(void *context);
void custom_hardware_init() __attribute__ ((weak));
int  main(int argc, char *argv[]) __attribute__ ((weak));

void custom_hardware_init()
{
    printf("\nNo custom hardware init\n");
}

#include "dump_hex.h"

#ifndef CLOCK_FREQ
#define CLOCK_FREQ 50000000
#endif

int main(int argc, char *argv[])
{
    puts("-- Custom Hardware Init --");
    custom_hardware_init();

#if OS
    puts("-- Start Scheduler --");
    xTaskCreate(ultimate_main, "U-II Main", configMINIMAL_STACK_SIZE, NULL, PRIO_MAIN, NULL);

    // Finally start the scheduler.
    vTaskStartScheduler();

    // Should not get here as the processor is now under control of the
    // scheduler!
#endif
}

void vPortSetupTimerInterrupt( void )
{
	__asm__("csrw mtvec, %0" :: "r" (freertos_risc_v_trap_handler));

	uint32_t freq = CLOCK_FREQ;
	freq >>= 8;
	freq /= 200; // 200 Hz is actually a lot, no need
	freq -= 1;

	ioWrite8(ITU_IRQ_HIGH_EN, 0);
	ioWrite8(ITU_IRQ_TIMER_EN, 0);
	ioWrite8(ITU_IRQ_DISABLE, 0xFF);
	ioWrite8(ITU_IRQ_CLEAR, 0xFF);
	ioWrite8(ITU_IRQ_TIMER_HI, (uint8_t)(freq >> 8));
	ioWrite8(ITU_IRQ_TIMER_LO, (uint8_t)(freq & 0xFF));
	ioWrite8(ITU_IRQ_TIMER_EN, 1);
	ioWrite8(ITU_IRQ_ENABLE, 0x01); // timer only : other modules shall enable their own interrupt
	ioWrite8(ITU_IRQ_GLOBAL, 0x01); // Enable interrupts globally
}

void C_exception_handler(uint32_t cause, uint32_t addr, uint32_t status, uint32_t value)
{
	printf("\n** GURU MEDITATION:\n   Address: %08x\n   Cause:   %08x\n   Value:   %08x\n", addr, cause, value);
    print_tasks();
	while(1)
		;
}

void _exit(int exit_status)
{
    // jump to crt0's shutdown code
    asm volatile ("la t0, __crt0_main_exit \n"
                  "jr t0                   \n");

    while(1); // will never be reached
}

extern char __heap_start[];
extern char __heap_end[];
static char *brk = &__heap_start[0];

int _brk(void *addr)
{
    brk = addr;
    return 0;
}

void *_sbrk(ptrdiff_t incr)
{
    char *old_brk = brk;

    if (&__heap_start[0] == &__heap_end[0]) {
        return NULL;
    }

    if ((brk += incr) < &__heap_end[0]) {
        brk += incr;
    } else {
        brk = &__heap_end[0];
    }
    return old_brk;
}

int isatty(int);
int _isatty(int fd)
{
    return isatty(fd);
}

#include <wctype.h>
int iswspace(wint_t c)
{
    return (c == ' ') || ((c >= '\t') && (c <= '\r'));
}

/*
//
// kill() is used by newlib in order to send signals to processes. Since there
// is only a single process in the HAL, the only valid values for pid are
// either the current process id, or the broadcast values, i.e. pid must be
// less than or equal to zero.
//

int _kill(int pid, int sig)
{
    int status = 0;

    if (pid <= 0) {
        switch (sig) {
        case 0:

            // The null signal is used to check that a pid is valid.

            break;

        case SIGABRT:
        case SIGALRM:
        case SIGFPE:
        case SIGILL:
        case SIGKILL:
        case SIGPIPE:
        case SIGQUIT:
        case SIGSEGV:
        case SIGTERM:
        case SIGUSR1:
        case SIGUSR2:
        case SIGBUS:
        case SIGPOLL:
        case SIGPROF:
        case SIGSYS:
        case SIGTRAP:
        case SIGVTALRM:
        case SIGXCPU:
        case SIGXFSZ:

            //
            // The Posix standard defines the default behaviour for all these signals
            // as being eqivalent to a call to _exit(). No mechanism is provided to
            // change this behaviour.
            //

            _exit(0);
        case SIGCHLD:
        case SIGURG:

            //
            // The Posix standard defines these signals to be ignored by default. No
            // mechanism is provided to change this behaviour.
            //

            break;
        default:

            // Tried to send an unsupported signal

            status = EINVAL;
        }
    }

    else if (pid > 0) {
        // Attempted to signal a non-existant process 

        status = ESRCH;
    }

    if (status) {
        errno = status;
        return -1;
    }

    return 0;
}

int _getpid(void)
{
  return 0;
}
*/
