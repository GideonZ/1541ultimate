// Copyright 2015-2019 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at

//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include <string.h>
#include "esp_types.h"
#include "esp_attr.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_err.h"
#include "malloc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/ringbuf.h"
#include "hal/uart_hal.h"
#include "hal/gpio_hal.h"
#include "hal/uart_periph.h"
#include "soc/rtc_cntl_reg.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/uart_select.h"
//#include "driver/periph_ctrl.h"
#include "sdkconfig.h"
#include "esp_rom_gpio.h"
#include "cmd_buffer.h"
#include "rpc_dispatch.h"
#include "dump_hex.h"
#include "my_uart.h"
#include "pinout.h"
#include "esp_brownout.h"
#include "hal/uart_ll.h"

#if CONFIG_IDF_TARGET_ESP32
#include "esp32/clk.h"
#elif CONFIG_IDF_TARGET_ESP32S2
#include "esp32s2/clk.h"
#elif CONFIG_IDF_TARGET_ESP32S3
//#include "esp32s3/clk.h"
#elif CONFIG_IDF_TARGET_ESP32C3
//#include "esp32c3/clk.h"
#endif

#if 0 // CONFIG_UART_ISR_IN_IRAM
#define MY_ISR_ATTR     IRAM_ATTR
#define MY_MALLOC_CAPS  (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#else
#define UART_ISR_ATTR
#define UART_MALLOC_CAPS  MALLOC_CAP_DEFAULT
#endif

#define UART_INTR_CONFIG_FLAG ((UART_INTR_RXFIFO_FULL) | (UART_INTR_RXFIFO_TOUT) | (UART_INTR_RXFIFO_OVF))

#define UART_ENTER_CRITICAL_ISR(mux)    portENTER_CRITICAL_ISR(mux)
#define UART_EXIT_CRITICAL_ISR(mux)     portEXIT_CRITICAL_ISR(mux)
#define UART_ENTER_CRITICAL(mux)    portENTER_CRITICAL(mux)
#define UART_EXIT_CRITICAL(mux)     portEXIT_CRITICAL(mux)

static const char *UART_TAG = "my_uart";
#define UART_CHECK(a, str, ret_val) \
    if (!(a)) { \
        ESP_LOGE(UART_TAG,"%s(%d): %s", __FUNCTION__, __LINE__, str); \
        return (ret_val); \
    }

#define UART_CONTEX_INIT_DEF(uart_num) {\
    .hal.dev = UART_LL_GET_HW(uart_num),\
    .spinlock = portMUX_INITIALIZER_UNLOCKED,\
    .hw_enabled = false,\
}

typedef struct {
    uart_port_t uart_num;               /*!< UART port number*/
    command_buf_context_t *buffer_context; /*!< Buffer context */

    command_buf_t *current_tx_buf;      /*!< Buffer currently being transmitted, null when none */
    int current_tx_pnt;                 /*!< Pointer in buffer being currently transmitted */

    command_buf_t *current_rx_buf;      /*!< Buffer currently being received into; null when none */
    bool rx_waiting;                    /*!< Start byte read, waiting for a free RX buffer */
    int rx_resync;                      /*!< An overflow damaged the open frame: skip everything up to the next 0xC0 */

} my_uart_obj_t;

typedef struct {
    uart_hal_context_t hal;        /*!< UART hal context*/
    portMUX_TYPE spinlock;
    bool hw_enabled;
} uart_context_t;

static my_uart_obj_t *p_uart_obj[UART_NUM_MAX] = {0};

static uart_context_t uart_context[UART_NUM_MAX] = {
    UART_CONTEX_INIT_DEF(UART_NUM_0),
    UART_CONTEX_INIT_DEF(UART_NUM_1),
#if UART_NUM_MAX > 2
    UART_CONTEX_INIT_DEF(UART_NUM_2),
#endif
};

void hex(uint8_t h)
{
    static const uint8_t hexchars[] = "0123456789ABCDEF";
    WRITE_PERI_REG(UART_FIFO_AHB_REG(0), hexchars[h >> 4]);
    WRITE_PERI_REG(UART_FIFO_AHB_REG(0), hexchars[h & 15]);
}

void hexp(void *p)
{
    uint32_t v = (uint32_t)p;
    hex(v >> 24);
    hex(v >> 16);
    hex(v >> 8);
    hex(v >> 0);
}


// Reads the RX FIFO into buffers. Called with the UART's lock held, from the RX interrupt and by whoever returns a buffer
// that reception waits for. Without a free buffer for the next frame the RX interrupts stay off and the bytes stay in the
// FIFO, so that RTS stops the sender. No interrupt is certain to end that wait: the RX status is acknowledged, and for
// TXFIFO_EMPTY see my_uart_tx_fill. Bounded (one FIFO).
static void UART_ISR_ATTR my_uart_rx_drain(my_uart_obj_t *p_uart, uint8_t uart_num, portBASE_TYPE *woken)
{
    // Let's see how many bytes there are in the FIFO
    int rx_fifo_len = (int)uart_hal_get_rxfifo_len(&(uart_context[uart_num].hal));
    // An overflow shows in the raw status only: its interrupt is not enabled (my_uart_init), so the status above
    // masks it. Seen here, at the RX interrupt that the full FIFO brings. Bytes were lost at an unknown place in the
    // stream: the FIFO is emptied and not read (it is not known to hold an unbroken run), the frame that is open is
    // damaged and thrown away, and everything up to the next 0xC0 is skipped (the end of the damaged frame, or the
    // start of the next one). A waiting start byte is discarded too: without an open frame the next 0xC0 opens one.
    if (uart_hal_get_intraw_mask(&(uart_context[uart_num].hal)) & UART_INTR_RXFIFO_OVF) {
        uart_hal_clr_intsts_mask(&(uart_context[uart_num].hal), UART_INTR_RXFIFO_OVF);
        uart_hal_rxfifo_rst(&(uart_context[uart_num].hal));
        p_uart->rx_waiting = false;
        rx_fifo_len = 0;
        if (p_uart->current_rx_buf) {
            p_uart->current_rx_buf->size = 0;
            p_uart->current_rx_buf->slipEscape = 0;
            p_uart->rx_resync = 1;
        }
    }
    uint32_t fifo_addr = (uart_num == UART_NUM_0) ? UART_FIFO_REG(0) : (uart_num == UART_NUM_1) ? UART_FIFO_REG(1) : UART_FIFO_REG(2);

    // Copy data into buffer, decoding SLIP packet on the fly
    // Use the buffer that we already have open, if any
    command_buf_t *buf = p_uart->current_rx_buf;

#if UART_DEBUG_IRQ
    WRITE_PERI_REG(UART_FIFO_AHB_REG(0), 'R');
    hex(rx_fifo_len);
#endif
    while(rx_fifo_len > 0 || p_uart->rx_waiting) {
        uint8_t store, data;
        if (p_uart->rx_waiting) {
            data = 0xC0;
        } else {
            data = READ_PERI_REG(fifo_addr);
            rx_fifo_len--;
        }
        store = 1;

        if (data == 0xC0) {
            store = 0;
            if (p_uart->rx_resync) {
                // The end of the damaged frame, or the start of the next: in sync again, and the buffer
                // stays open and empty (a second 0xC0 right after it finds it empty)
                p_uart->rx_resync = 0;
            } else if (!buf) {
                if (cmd_buffer_get_free_isr(p_uart->buffer_context, &buf, woken) == pdTRUE) {
                    p_uart->rx_waiting = false;
                    buf->size = 0; // reset pointer
                    buf->slipEscape = 0;
                    p_uart->current_rx_buf = buf;
                } else {
                    p_uart->rx_waiting = true; // the start is read, the rest stays in the FIFO
                    break;
                }
            } else {
                if (buf->size) {
                    if (buf->object) { // Is there a dispatcher associated with the buffer? Use it.
                        dispatcher_t *dispatcher = (dispatcher_t *)buf->object;
#if UART_DEBUG_IRQ
                        WRITE_PERI_REG(UART_FIFO_AHB_REG(0), ']');
                        hex(buf->bufnr);
                        WRITE_PERI_REG(UART_FIFO_AHB_REG(0), ':');
                        hexp(dispatcher);
                        WRITE_PERI_REG(UART_FIFO_AHB_REG(0), '\'');
                        hexp(dispatcher->queue);
#endif
                        xQueueSendFromISR(dispatcher->queue, &buf, woken);
                    } else {
#if UART_DEBUG_IRQ
                        WRITE_PERI_REG(UART_FIFO_AHB_REG(0), '>');
                        hex(buf->bufnr);
#endif
                        cmd_buffer_received_isr(p_uart->buffer_context, buf, woken);
                    }
                    p_uart->current_rx_buf = NULL;
                    buf = NULL;
                    // let the next IRQ get a new buffer.
                } else {
                    // Do nothing, apparently we were out of sync
                }
            }
        } else if(buf && p_uart->rx_resync) {
            // The rest of a damaged frame: skipped
        } else if(buf) {
            switch (data) {
            case 0xDB:
                store = 0;
                buf->slipEscape = 1;
                break;

            case 0xDC:
                if (buf->slipEscape) {
                    data = 0xC0;
                }
                buf->slipEscape = 0;
                break;

            case 0xDD:
                if (buf->slipEscape) {
                    data = 0xDB;
                }
                buf->slipEscape = 0;
                break;

            default:
                buf->slipEscape = 0;
                break;
            }

            if (store) {
                if (buf->size < CMD_BUF_SIZE) {
                    buf->data[buf->size++] = data;
                } else {
                    buf->dropped++;
                }
            }
        } else {
            // Data that we can't store anywhere else
            // sneakily return it to UART0 for debug
            WRITE_PERI_REG(UART_FIFO_AHB_REG(0), data);
        }
    }
    WRITE_PERI_REG(UART_FIFO_AHB_REG(0), '{');
    if (!p_uart->rx_waiting) {
        uart_hal_ena_intr_mask(&(uart_context[uart_num].hal), UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_FULL);
    }
    WRITE_PERI_REG(UART_FIFO_AHB_REG(0), '}');
}

// Sends what fits of the queued frames into the TX FIFO, as many as there is room for, and says whether any is left.
// Called with the UART's lock held, from the TX interrupt and from my_uart_transmit_packet, so that no frame has to wait
// for an interrupt to start it. Seen on a C64U: the module kept 11 replies queued and released one per frame it
// received. The TXFIFO_EMPTY interrupt did not come when it was enabled with the FIFO already below its threshold (the
// reset value 96: my_uart_init's 10 is applied only when the interrupt is in the enable mask, which it is not), and
// the handler's own enable does not raise it either. What is left here fits no more, the FIFO is then above the
// threshold, and the interrupt comes when it drains below it. Bounded (one FIFO), no printf, no allocation.
static bool UART_ISR_ATTR my_uart_tx_fill(my_uart_obj_t *p_uart, uint8_t uart_num, portBASE_TYPE *woken)
{
    uint32_t fifo_addr = (uart_num == UART_NUM_0) ? UART_FIFO_AHB_REG(0) : (uart_num == UART_NUM_1) ? UART_FIFO_AHB_REG(1) : UART_FIFO_AHB_REG(2);
    while (1) {
        if (! p_uart->current_tx_buf) { // no buffer available; let's try to get one, if there is room to start it
            if (uart_hal_get_txfifo_len(&(uart_context[uart_num].hal)) < 4) {
                return uxQueueMessagesWaitingFromISR(p_uart->buffer_context->transmitQueue) != 0;
            }
            if (cmd_buffer_get_tx_isr(p_uart->buffer_context, &(p_uart->current_tx_buf), woken) != pdTRUE) {
                return false;
            }
            p_uart->current_tx_pnt = -1; // first transmit 0xC0
        }
        // We KNOW that there is room for a char (checked above, or the interrupt would not have triggered)
        if (p_uart->current_tx_pnt < 0) {
            WRITE_PERI_REG(fifo_addr, 0xC0);
            p_uart->current_tx_pnt = 0;
        }
        // check how much space there is in the TXFIFO, and copy at most this number of bytes into it
        // from the current buffer, encode it using the SLIP protocol on the fly.
        uint16_t fill_len = uart_hal_get_txfifo_len(&(uart_context[uart_num].hal));
        int remain = p_uart->current_tx_buf->size - p_uart->current_tx_pnt;
        uint8_t *pnt = p_uart->current_tx_buf->data + p_uart->current_tx_pnt;

        while ((remain > 0) && (fill_len > 2)) { // at least 3 chars will fit (one escaped char, data + end char)
            if (*pnt == 0xC0) {
                WRITE_PERI_REG(fifo_addr, 0xDB);
                WRITE_PERI_REG(fifo_addr, 0xDC);
                fill_len-=2;
            } else if (*pnt == 0xDB) {
                WRITE_PERI_REG(fifo_addr, 0xDB);
                WRITE_PERI_REG(fifo_addr, 0xDD);
                fill_len-=2;
            } else {
                WRITE_PERI_REG(fifo_addr, *pnt);
                fill_len--;
            }
            pnt++;
            remain--;
        }
        p_uart->current_tx_pnt = p_uart->current_tx_buf->size - remain;
        if (remain != 0) {
            return true; // the FIFO is full
        }
        WRITE_PERI_REG(fifo_addr, 0xC0); // close!
        cmd_buffer_free_isr(p_uart->buffer_context, p_uart->current_tx_buf, woken); // free buffer!
        p_uart->current_tx_buf = NULL; // currently not transmitting
        if (p_uart->rx_waiting) { // a reply is sent from an RX buffer
            my_uart_rx_drain(p_uart, uart_num, woken);
        }
    }
}

// User ISR handler for UART
void UART_ISR_ATTR my_uart_intr_handler(void *param)
{
    my_uart_obj_t *p_uart = (my_uart_obj_t *) param;
    uint8_t uart_num = p_uart->uart_num;
    uint32_t uart_intr_status = 0;

    portBASE_TYPE HPTaskAwoken = pdFALSE;

    while (1) {
        // The `continue statement` may cause the interrupt to loop infinitely
        // we exit the interrupt here
        uart_intr_status = uart_hal_get_intsts_mask(&(uart_context[uart_num].hal));
        //Exit form while loop
        if (uart_intr_status == 0) {
            break;
        }
        if (uart_intr_status & UART_INTR_TXFIFO_EMPTY) {
            // turn off tx interrupt temporarily
            UART_ENTER_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
            uart_hal_disable_intr_mask(&(uart_context[uart_num].hal), UART_INTR_TXFIFO_EMPTY);
            uart_hal_clr_intsts_mask(&(uart_context[uart_num].hal), UART_INTR_TXFIFO_EMPTY);
            // as many frames as fit; the interrupt is wanted again only for what did not fit
            if (my_uart_tx_fill(p_uart, uart_num, &HPTaskAwoken)) {
                uart_hal_ena_intr_mask(&(uart_context[uart_num].hal), UART_INTR_TXFIFO_EMPTY);
            }
            UART_EXIT_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
        } // end of transmit code


        if (uart_intr_status & (UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_FULL)) {
            UART_ENTER_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
            // Turn off Interrupts temporarily
            uart_hal_disable_intr_mask(&(uart_context[uart_num].hal), (UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_FULL));
            // Acknowledge the interrupt
            uart_hal_clr_intsts_mask(&(uart_context[uart_num].hal), (UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_FULL));
            my_uart_rx_drain(p_uart, uart_num, &HPTaskAwoken);
            UART_EXIT_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
        } // end of receive code

        if (uart_intr_status & UART_INTR_RXFIFO_OVF) {
            // When fifo overflows, we reset the fifo.
            UART_ENTER_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
            uart_hal_rxfifo_rst(&(uart_context[uart_num].hal));
            UART_EXIT_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
            uart_hal_clr_intsts_mask(&(uart_context[uart_num].hal), UART_INTR_RXFIFO_OVF);
        }
    }
    if (HPTaskAwoken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
//    WRITE_PERI_REG(debug_uart, '=');
}

BaseType_t my_uart_transmit_packet(uint8_t uart_num, command_buf_t *buf)
{
#if UART_DEBUG_TX
    static int count = 0;
    printf("Transmit packet %d:\n", ++count);
    dump_hex_relative(buf->data, buf->size);
#endif

    my_uart_obj_t *obj = p_uart_obj[uart_num];
    if (cmd_buffer_transmit(obj->buffer_context, buf) == pdTRUE) {
        // Send it now, as far as the FIFO has room: waiting for the TX interrupt to start the frame is what left 11 replies
        // queued on a C64U (see my_uart_tx_fill). The interrupt is enabled for what does not fit.
        portBASE_TYPE woken = pdFALSE;
        UART_ENTER_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
        if (my_uart_tx_fill(obj, uart_num, &woken)) {
            uart_hal_ena_intr_mask(&(uart_context[uart_num].hal), UART_INTR_TXFIFO_EMPTY);
        }
        UART_EXIT_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
        if (woken == pdTRUE) {
            taskYIELD();
        }
        return pdTRUE;
    }
    my_uart_free_buffer(uart_num, buf);
    return pdFALSE;
}

BaseType_t my_uart_receive_packet(uint8_t uart_num, command_buf_t **buf, TickType_t ticks)
{
    my_uart_obj_t *obj = p_uart_obj[uart_num];
    return cmd_buffer_received(obj->buffer_context, buf, ticks);
}

BaseType_t my_uart_free_buffer(uint8_t uart_num, command_buf_t *buf)
{
    my_uart_obj_t *obj = p_uart_obj[uart_num];
    BaseType_t ret = cmd_buffer_free(obj->buffer_context, buf);

    portBASE_TYPE woken = pdFALSE;
    UART_ENTER_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
    if (obj->rx_waiting) {
        my_uart_rx_drain(obj, uart_num, &woken);
    }
    UART_EXIT_CRITICAL_ISR(&(uart_context[uart_num].spinlock));
    if (woken == pdTRUE) {
        taskYIELD();
    }

    return ret;
}

BaseType_t my_uart_get_buffer(uint8_t uart_num, command_buf_t **buf, TickType_t ticks)
{
    my_uart_obj_t *obj = p_uart_obj[uart_num];
    BaseType_t ret = cmd_buffer_get(obj->buffer_context, buf, ticks);
    // Initialize
    if (ret == pdTRUE) {
        (*buf)->size = 0;
        (*buf)->dropped = 0;
    }
    // ESP_LOGI(UART_TAG, "Cmd Buffer Get: %d: %p->%p (context=%p)", ret, buf, *buf, obj->buffer_context);
    return ret;
}

#include "esp_check.h"
esp_err_t uart_isr_register(uart_port_t uart_num, void (*fn)(void *), void *arg, int intr_alloc_flags, intr_handle_t *handle)
{
    int ret;
    ESP_RETURN_ON_FALSE((uart_num < UART_NUM_MAX), ESP_FAIL, UART_TAG, "uart_num error");
    UART_ENTER_CRITICAL(&(uart_context[uart_num].spinlock));
    ret = esp_intr_alloc(uart_periph_signal[uart_num].irq, intr_alloc_flags, fn, arg, handle);
    UART_EXIT_CRITICAL(&(uart_context[uart_num].spinlock));
    return ret;
}

void my_uart_connect_pins(void)
{
    // ESP-IDF 5.3.1's uart_set_pin() put a pull-up on RX and CTS before connecting them, replacing
    // the pull-downs left by check_fpga() and the power-off path; ESP-IDF 6 never touches pulls, so
    // do it here, ahead of the routing, as 5.3.1 did. While the machine is off RX and CTS stay routed
    // to UART1 and pulled down; a boot that stays off has the pull-ups on for about 100 ms, until
    // regulator_enable(0), the same as on 5.3.1.
    ESP_ERROR_CHECK( gpio_set_pull_mode(IO_UART_RXD, GPIO_PULLUP_ONLY) );
    ESP_ERROR_CHECK( gpio_set_pull_mode(IO_UART_CTS, GPIO_PULLUP_ONLY) );
    ESP_ERROR_CHECK( uart_set_pin(UART_NUM_1, IO_UART_TXD, IO_UART_RXD, IO_UART_RTS, IO_UART_CTS) );
}

// ESP-IDF 6's brownout interrupt waits for every enabled UART's transmitter to drain before it resets
// (5.3.1 reset at once). With CTS held high by its pull-up, because the FPGA lost power with the
// machine, bytes in the UART1 FIFO would never leave and the wait would last until the interrupt
// watchdog. Runs in the brownout ISR, ahead of that wait: stop honouring CTS so the FIFO drains.
static IRAM_ATTR void uart1_brownout_callback(void)
{
    uart_ll_set_hw_flow_ctrl(UART_LL_GET_HW(UART_NUM_1), UART_HW_FLOWCTRL_DISABLE, 0);
}

esp_err_t my_uart_init(command_buf_context_t *buffers, uint8_t uart_num)
{
    UART_CHECK((uart_num < UART_NUM_MAX), "uart_num error", ESP_FAIL);

    my_uart_obj_t *obj = heap_caps_calloc(1, sizeof(my_uart_obj_t), UART_MALLOC_CAPS);
    p_uart_obj[uart_num] = obj;

    obj->uart_num = uart_num;
    obj->buffer_context = buffers;

    // Enable the UART and reset it
    //periph_module_enable(uart_periph_signal[uart_num].module);
    //periph_module_reset(uart_periph_signal[uart_num].module);

    const uart_intr_config_t interrupt_config = {
            .intr_enable_mask  = UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_FULL,
            .rx_timeout_thresh = 2,
            .txfifo_empty_intr_thresh = 64,
            .rxfifo_full_thresh = 64,
    };

    const uart_config_t uart_config = {
        .baud_rate = UART_BAUDRATE_INIT,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_INIT,
        .rx_flow_ctrl_thresh = 122,
    };

    // Not worth stopping the boot over: without it a brownout resets after the interrupt watchdog.
    esp_err_t bo = esp_brownout_register_callback(uart1_brownout_callback);
    if (bo != ESP_OK) {
        ESP_LOGW(UART_TAG, "brownout callback not registered: %s", esp_err_to_name(bo));
    }

    // Configure UART parameters
    esp_err_t ret = uart_param_config(uart_num, &uart_config);
    if (ret == ESP_OK) {
        // Register the interrupt routine
        // ret = esp_intr_alloc(uart_periph_signal[uart_num].irq, 0, my_uart_intr_handler, obj, NULL);
        ret = uart_isr_register(uart_num, my_uart_intr_handler, obj, 0, NULL);
        if (ret == ESP_OK) {
            // Configure the interrupt parameters and enables
            ret = uart_intr_config(uart_num, &interrupt_config);
        }
    }
    return ret;
}
