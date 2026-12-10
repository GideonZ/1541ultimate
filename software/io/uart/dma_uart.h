/*
 * dma_uart.h
 *
 *  Created on: Sep 3, 2023
 *      Author: gideon
 */

#ifndef DMAUART_H_
#define DMAUART_H_

#include <stdint.h>
#include <stdio.h>
#include "FreeRTOS.h"
#include "queue.h"
#include "itu.h"

extern "C" {
    #include "cmd_buffer.h"
}

typedef struct _dma_uart_t
{
    uint8_t rate_l;
    uint8_t rate_h;
    union {
        uint8_t ictrl;
        uint8_t status;
    };
    uint8_t flowctrl;
    uint8_t *tx_addr;
    uint16_t length;
    uint8_t tx_push;
    uint8_t rx_pop;
    uint8_t *rx_addr;
} dma_uart_t;

#define DMAUART_HWFLOWCTRL  0x01
#define DMAUART_LOOPBACK    0x02
#define DMAUART_SLIPENABLE  0x04
#define DMAUART_MOD_BOOT    0x10
#define DMAUART_MOD_ENABLE  0x20
#define DMAUART_RESET       0x80

#define DMAUART_CLR_OVERFLOW 0x08 // clear overflow status

typedef BaseType_t (*isr_receive_callback_t)(command_buf_context_t *context, command_buf_t *b, BaseType_t *w);
// Called in the ISR or with interrupts masked. Must only signal invalidation.
typedef void (*uart_loss_callback_t)();
// Called from the interrupt each time a transmitted buffer has been freed; sets *w to pdTRUE
// when it woke a task of higher priority. Must be ISR-safe.
typedef void (*isr_tx_free_callback_t)(command_buf_context_t *context, BaseType_t *w);

class DmaUART
{
    volatile dma_uart_t *uart;
    int my_irq;
    void *rxSemaphore;
    bool slipMode;
    isr_receive_callback_t isr_rx_callback;
    uart_loss_callback_t loss_callback;
    void NotifyLoss(); // Caller holds task critical section.
    isr_tx_free_callback_t isr_tx_free_callback;
    // slip administration
    command_buf_context_t *packets;
    command_buf_t *current_tx_buf;

    BaseType_t RxInterrupt();
    QueueHandle_t rx_bufs;
public:
    static uint8_t DmaUartInterrupt(void *context);
    bool txDebug;

    DmaUART(void *registers, int irq, void *sem, command_buf_context_t *pkts)
    {
        uart = (volatile dma_uart_t *) registers;
        my_irq = irq;
        packets = pkts;
        rxSemaphore = sem;
        slipMode = false;
        txDebug = false;
        current_tx_buf = NULL;
        uint16_t rate = (((uint16_t)uart->rate_h) << 8) | uart->rate_l;
        uart->flowctrl = DMAUART_RESET;
        // printf("DmaUART initialized. Start rate: %d bps\n", CLOCK_FREQ / (rate + 1));
        uart->flowctrl = DMAUART_RESET;
        rx_bufs = xQueueCreate(NUM_RX_BUFFERS, sizeof(command_buf_t *));
        loss_callback = NULL;
        isr_tx_free_callback = NULL;
        isr_rx_callback = cmd_buffer_received_isr;
        install_high_irq(irq, DmaUART :: DmaUartInterrupt, this);
    }

    void SoftReset(void) {
        portENTER_CRITICAL();
        NotifyLoss();
        uart->flowctrl = DMAUART_RESET;
        uart->status = DMAUART_CLR_OVERFLOW;
        portEXIT_CRITICAL();
    }
    void ModuleCtrl(uint8_t mode);
    void EnableSlip(bool enabled);
    void EnableLoopback(bool enable);
    void FlowControl(bool enable);
    void EnableIRQ(bool);
    void ClearRxBuffer(void);
    void SetBaudRate(int bps);
    void SetReceiveCallback(isr_receive_callback_t cb);
    void SetLossCallback(uart_loss_callback_t cb) {
        portENTER_CRITICAL(); NotifyLoss(); loss_callback = cb; portEXIT_CRITICAL();
    }
    void ResetReceiveCallback(void); // also removes the TX free callback
    void SetTxFreeCallback(isr_tx_free_callback_t cb);

    void PrintStatus(void) {
        printf("UART status: %b\n", uart->status);
        printf("Packets in Rxbufs: %d\n", uxQueueMessagesWaiting(rx_bufs));
        printf("Packets in Tx Free queue: %d\n", uxQueueMessagesWaiting(packets->freeTxQueue));
        printf("Packets in Rx Free queue: %d\n", uxQueueMessagesWaiting(packets->freeRxQueue));
        printf("Packets in Tx queue: %d\n", uxQueueMessagesWaiting(packets->transmitQueue));
        printf("Packets in Received queue: %d\n", uxQueueMessagesWaiting(packets->receivedQueue));
    }

//    void ReEnableBufferIRQ(void);

    // never blocking
    int Read(uint8_t *buffer, int bufferSize);

    int GetRxCount();
    BaseType_t SendSlipPacket(const uint8_t *buffer, int length);
    BaseType_t TransmitPacket(command_buf_t *buf, uint16_t *ms = NULL);
    // Bounded timer-service submission. Consumes/frees the buffer on failure,
    // just like TransmitPacket, but never waits for transmit queue capacity.
    BaseType_t TryTransmitPacket(command_buf_t *buf);
    BaseType_t ReceivePacket(command_buf_t **buf, TickType_t ticks);
    BaseType_t FreeBuffer(command_buf_t *buf);
    BaseType_t GetBuffer(command_buf_t **buf, TickType_t ticks);
    // Never waits, and refuses unless more than 'reserve' TX buffers are free (the reserve is
    // for requests that must get through)
    BaseType_t GetBufferKeeping(command_buf_t **buf, UBaseType_t reserve);
};

#endif /* DMAUART_H_ */
