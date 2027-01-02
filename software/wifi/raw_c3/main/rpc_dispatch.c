/*
 * rpc_dispatch.c
 *
 *  Created on: Nov 9, 2021
 *      Author: gideon
 */


#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "driver/uart.h"
#include "rpc_calls.h"
#include <stddef.h>
#include "rpc_dispatch.h"
#include "my_uart.h"
#include "driver/gpio.h"
#include "pinout.h"
#include "wifi_modem.h"
#include "sntp.h"
#include "fpga_jtag.h"

// not officially supported
#include "../lwip/esp_netif_lwip_internal.h"
#include "esp_netif_net_stack.h"

#define UART_CHAN UART_NUM_1

static const char *TAG = "dispatch";

void cmd_echo(command_buf_t *buf)
{
    my_uart_transmit_packet(UART_CHAN, buf);
}

void cmd_identify(command_buf_t *buf)
{
    rpc_identify_resp *resp = (rpc_identify_resp *)buf->data;
    wifi_note_identify(); // an Ultimate application starts (wifi_modem.c, off_asked)
    resp->major = IDENT_MAJOR;
    resp->minor = IDENT_MINOR;
    strcpy(&resp->string, IDENT_STRING);
    buf->size = sizeof(rpc_identify_resp) + strlen(&resp->string);
    my_uart_transmit_packet(UART_CHAN, buf);
}

void cmd_getmac(command_buf_t *buf)
{
    rpc_getmac_resp *resp = (rpc_getmac_resp *)buf->data;
    resp->esp_err = esp_wifi_get_mac(WIFI_IF_STA, resp->mac);
    buf->size = sizeof(rpc_getmac_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
}

void cmd_setbaud(command_buf_t *buf)
{
    rpc_setbaud_req *req = (rpc_setbaud_req *)buf->data;
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;

    esp_err_t err = uart_set_baudrate(UART_CHAN, req->baudrate);
    if (err == ESP_OK) {
        err = uart_set_hw_flow_ctrl(UART_CHAN, req->flowctrl ? UART_HW_FLOWCTRL_CTS_RTS : UART_HW_FLOWCTRL_DISABLE, 122);
    }
    if (err == ESP_OK) {
        err = uart_set_line_inverse(UART_CHAN, req->inversions);
    }

#if 1 || UART_DEBUG
    ESP_LOGI(TAG, "Baud Rate set to %d -> Err = %d", req->baudrate, err);
#endif
    vTaskDelay(1000 / portTICK_PERIOD_MS); // Wait one second

    resp->esp_err = err;
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
}

void cmd_scan(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    ConnectCommand_t cmd;
    cmd.buf = buf;
    cmd.command = CMD_WIFI_SCAN;

    if (xQueueSend(connect_commands, &cmd, 1000) == pdFALSE) {
        resp->esp_err = ESP_ERR_NO_MEM;
    my_uart_transmit_packet(UART_CHAN, buf);
        return;
    }
    xSemaphoreGive(connect_semaphore);
    // command is now in the queue, so the connect handler will process it further
}

void cmd_wifi_connect(command_buf_t *buf)
{
    rpc_wifi_connect_req *param = (rpc_wifi_connect_req *)buf->data;
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;

    // The request holds the password whole; the BSSID and channel after it are optional
    if (buf->size < (int)(offsetof(rpc_wifi_connect_req, password) + sizeof(param->password))) {
        resp->esp_err = ESP_ERR_INVALID_ARG;
    my_uart_transmit_packet(UART_CHAN, buf);
        return;
}

    // Without the BSSID and channel, or with them all zero: any AP with the SSID
    int with_bssid = (buf->size >= (int)sizeof(rpc_wifi_connect_req));
    buf->size = sizeof(rpc_espcmd_resp);
    ConnectCommand_t ev;
    ev.buf = buf;
    ev.command = CMD_WIFI_CONNECT;
    ev.auth_mode = param->auth_mode;
    memcpy(&ev.ssid, param->ssid, 32);
    ev.ssid[32] = 0;
    memcpy(&ev.pw, param->password, 64);
    ev.pw[64] = 0;
    memset(ev.bssid, 0, 6);
    ev.channel = 0;
    if (with_bssid) {
        memcpy(ev.bssid, param->bssid, 6);
        ev.channel = param->channel;
    }

    if (xQueueSend(connect_commands, &ev, 1000) == pdFALSE) {
        resp->esp_err = ESP_ERR_NO_MEM;
    my_uart_transmit_packet(UART_CHAN, buf);
        return;
}
    xSemaphoreGive(connect_semaphore);
    // command is now in the queue, so the connect handler will process it further
}

void cmd_wifi_autoconnect(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;

    buf->size = sizeof(rpc_espcmd_resp);
    ConnectCommand_t ev;
    ev.buf = buf;
    ev.command = CMD_WIFI_AUTOCONNECT;

    if (xQueueSend(connect_commands, &ev, 1000) == pdFALSE) {
        resp->esp_err = ESP_ERR_NO_MEM;
    my_uart_transmit_packet(UART_CHAN, buf);
        return;
    } else {
        resp->esp_err = ESP_OK;
    my_uart_transmit_packet(UART_CHAN, buf);
}
    xSemaphoreGive(connect_semaphore);
    // command is now in the queue, so the connect handler will process it further
}

void cmd_wifi_disconnect(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    ESP_LOGI(TAG, "Disconnecting from WiFi.");
    // Asked for, so the connector must not undo it on its retry timer.
    wifi_note_user_disconnect();
    resp->esp_err = esp_wifi_disconnect();
    ESP_LOGI(TAG, "Disconnected from WiFi, sending response. (%d)", resp->esp_err);
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
}

extern esp_netif_t *my_sta_netif;

void cmd_send_eth_packet(command_buf_t *buf)
{
    rpc_send_eth_req *param = (rpc_send_eth_req *)buf->data;
    // Allow nine ticks of retries per run of failed transmissions so commands
    // can still run during prolonged radio stalls.
    static TickType_t retries_left = pdMS_TO_TICKS(90);
    esp_err_t err;
    while ((err = esp_netif_transmit(my_sta_netif, &param->data, param->length)) == ESP_ERR_NO_MEM && retries_left) {
        retries_left--;
        vTaskDelay(1);
    }
    if (err == ESP_OK) {
        retries_left = pdMS_TO_TICKS(90);
    }
    my_uart_free_buffer(UART_CHAN, buf);
}

void cmd_off(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    resp->esp_err = ESP_OK;
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
    vTaskDelay(1000 / portTICK_PERIOD_MS);
}

void cmd_modem_on(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    resp->esp_err = ESP_OK;
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
    enable_hook();
}

void cmd_modem_off(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    resp->esp_err = ESP_OK;
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
    disable_hook();
}

void cmd_wifi_endisable(command_buf_t *buf)
{
    rpc_header_t *hdr = (rpc_header_t *)buf->data;
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;

    buf->size = sizeof(rpc_espcmd_resp);
    ConnectCommand_t ev;
    ev.buf = buf;
    ev.command = hdr->command;

    if (xQueueSend(connect_commands, &ev, 1000) == pdFALSE) {
        resp->esp_err = ESP_ERR_NO_MEM;
        my_uart_transmit_packet(UART_CHAN, buf);
        return;
    } else {
        resp->esp_err = ESP_OK;
        my_uart_transmit_packet(UART_CHAN, buf);
    }
    xSemaphoreGive(connect_semaphore);
    // command is now in the queue, so the connect handler will process it further
}

void cmd_get_connection(command_buf_t *buf)
{
    rpc_get_connection_resp *resp = (rpc_get_connection_resp *)buf->data;
    resp->esp_err = ESP_OK;
    resp->status = wifi_get_connection();
    buf->size = sizeof(rpc_get_connection_resp);
    my_uart_transmit_packet(UART_CHAN, buf);

    // if the radio is off, say so, so that a WiFi application that starts now shows it
    wifi_report_disabled();
}

void cmd_get_time(command_buf_t *buf)
{
    rpc_get_time_req *param = (rpc_get_time_req *)buf->data;
    rpc_get_time_resp *resp = (rpc_get_time_resp *)buf->data;
    sntp_get_time(param->timezone, &resp->datetime);
    resp->esp_err = ESP_OK;
    buf->size = sizeof(rpc_get_time_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
}

void cmd_clear_aps(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    buf->size = sizeof(rpc_espcmd_resp);
    resp->esp_err = wifi_clear_aps();
    my_uart_transmit_packet(UART_CHAN, buf);
}

void cmd_get_fpga_id(command_buf_t *buf)
{
    rpc_fpga_id_resp *resp = (rpc_fpga_id_resp *)buf->data;
    resp->idcode = fpga_jtag_idcode();
    resp->esp_err = fpga_jtag_is_ecp5(resp->idcode) ? ESP_OK : ESP_ERR_NOT_FOUND;
    buf->size = sizeof(rpc_fpga_id_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
}

// Restarts the cartridge: its FPGA loads itself again from the flash, and with
// it the firmware. Only when the FPGA is seen on the JTAG pins; otherwise the
// answer says so and nothing happens.
void cmd_machine_reboot(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    uint32_t idcode = fpga_jtag_idcode();
    int found = fpga_jtag_is_ecp5(idcode);
    ESP_LOGI(TAG, "Restart of the cartridge asked for; FPGA ID %08lx", (unsigned long)idcode);
    resp->esp_err = found ? ESP_OK : ESP_ERR_NOT_FOUND;
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
    if (found) {
        vTaskDelay(pdMS_TO_TICKS(100)); // the answer leaves first
        fpga_jtag_refresh();
    }
}

void cmd_not_implemented(command_buf_t *buf)
{
    rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
    resp->esp_err = ESP_ERR_NOT_SUPPORTED;
    buf->size = sizeof(rpc_espcmd_resp);
    my_uart_transmit_packet(UART_CHAN, buf);
}

void send_keepalive()
{
    command_buf_t *reply;
    if (my_uart_get_buffer(UART_NUM_1, &reply, 100)) {
        rpc_header_t *hdr = (rpc_header_t *)reply->data;
        hdr->command = EVENT_KEEPALIVE;
        hdr->thread = 0xFF;
        hdr->sequence = 0;
        reply->size = sizeof(rpc_header_t);
        my_uart_transmit_packet(UART_NUM_1, reply);
    } else {
        ESP_LOGW(TAG, "No buffer to keepalive.");
    }
}

// The frame is too short for what its command reads (no check of this kind existed: a short or damaged frame was run
// as it was, from the stale rest of its buffer: a baud rate, flow control and line polarity from nothing; a Wi-Fi SSID
// and password; a packet length for the air). The smallest frame each command can be answered from; the Ultimate
// sends the whole request structure of each, except CMD_SEND_PACKET, which is 8 bytes and its data.
static bool rpc_request_too_short(const command_buf_t *buf)
{
    const rpc_header_t *hdr = (const rpc_header_t *)buf->data;
    int size = buf->size;
    if (size < (int)sizeof(rpc_header_t)) {
        return true;
    }
    switch (hdr->command) {
    case CMD_SET_BAUD:
        return size < (int)sizeof(rpc_setbaud_req);
    case CMD_WIFI_CONNECT:
        // as cmd_wifi_connect has it: the password whole; the BSSID and the channel after it are optional
        return size < (int)(offsetof(rpc_wifi_connect_req, password) + sizeof(((rpc_wifi_connect_req *)0)->password));
    case CMD_SEND_PACKET: {
        const rpc_send_eth_req *p = (const rpc_send_eth_req *)buf->data;
        int head = (int)offsetof(rpc_send_eth_req, data);
        return (size < head) || (p->length > (uint32_t)(size - head));
    }
    case CMD_GET_TIME:
        return size < (int)sizeof(rpc_get_time_req);
#ifdef CMD_SET_SERIAL
    case CMD_SET_SERIAL:
        return size < (int)sizeof(rpc_set_serial_req);
    case CMD_SET_POWER_MODE:
        return size < (int)sizeof(rpc_set_power_mode_req);
    case CMD_SET_WAKE_ON_WIFI:
        return size < (int)sizeof(rpc_set_wake_on_wifi_req);
    case CMD_SET_RECOVERY_URL:
        return size < (int)sizeof(rpc_set_recovery_url_req);
#endif
    default:
        return false; // the header is all the other commands (and the unknown ones) read
    }
}

static uint32_t rpc_short_requests; // frames answered ESP_ERR_INVALID_ARG or dropped for their size

void dispatch(void *ct)
{
    QueueHandle_t queue = (QueueHandle_t)ct;
    command_buf_t *pbuffer;
    rpc_header_t *hdr;

    int led = 0;
    printf("Dispatcher Start. Queue = %p\n", queue);
    while(1) {
        pbuffer = NULL;
        BaseType_t received = xQueueReceive(queue, &pbuffer, 2000 / portTICK_PERIOD_MS);
        led = 1 - led;
        gpio_set_level(IO_ESP_LED, led);
        if (received == pdFALSE) {
            continue;
        }
#if UART_DEBUG_RX
        printf("Received buffer %d with %d bytes.\n", pbuffer->bufnr, pbuffer->size);
#endif
        hdr = (rpc_header_t *)(pbuffer->data);
        if (rpc_request_too_short(pbuffer)) {
            rpc_short_requests++;
            ESP_LOGW(TAG, "Request %02x of %d bytes is too short (%u so far).", hdr->command, pbuffer->size, (unsigned)rpc_short_requests);
            if (pbuffer->size >= (int)sizeof(rpc_header_t)) { // it has a tag to answer to
                rpc_espcmd_resp *resp = (rpc_espcmd_resp *)pbuffer->data;
                resp->esp_err = ESP_ERR_INVALID_ARG;
                pbuffer->size = sizeof(rpc_espcmd_resp);
                my_uart_transmit_packet(UART_CHAN, pbuffer);
            } else {
                my_uart_free_buffer(UART_CHAN, pbuffer);
            }
            continue;
        }
        switch(hdr->command) {
        case CMD_SEND_PACKET:
            cmd_send_eth_packet(pbuffer);
            break;
        case CMD_ECHO:
            cmd_echo(pbuffer);
            break;
        case CMD_IDENTIFY:
            cmd_identify(pbuffer);
            break;
        case CMD_SET_BAUD:
            cmd_setbaud(pbuffer);
            break;
        case CMD_WIFI_SCAN:
            cmd_scan(pbuffer);
            break;
        case CMD_WIFI_CONNECT:
            cmd_wifi_connect(pbuffer);
            break;
        case CMD_WIFI_DISCONNECT:
            cmd_wifi_disconnect(pbuffer);
            break;
        case CMD_WIFI_AUTOCONNECT:
            cmd_wifi_autoconnect(pbuffer);
            break;
        case CMD_WIFI_GETMAC:
            cmd_getmac(pbuffer);
            break;
            break;
        case CMD_MODEM_ON:
            cmd_modem_on(pbuffer);
            break;
        case CMD_MODEM_OFF:
            cmd_modem_off(pbuffer);
            break;
        case CMD_WIFI_DISABLE:
        case CMD_WIFI_ENABLE:
            cmd_wifi_endisable(pbuffer);
            break;
        case CMD_WIFI_IS_CONNECTED:
            cmd_get_connection(pbuffer);
            break;
        case CMD_GET_TIME:
            cmd_get_time(pbuffer);
            break;
        case CMD_CLEAR_APS:
            cmd_clear_aps(pbuffer);
            break;
        case CMD_GET_FPGA_ID:
            cmd_get_fpga_id(pbuffer);
            break;
        case CMD_MACHINE_REBOOT:
            cmd_machine_reboot(pbuffer);
            break;
        default:
            cmd_not_implemented(pbuffer);
            break;
        }
    }
}

void start_dispatch(QueueHandle_t queue)
{
    xTaskCreate( dispatch, "Dispatch Task", DISPATCHER_STACK, queue, tskIDLE_PRIORITY + 1, NULL );
}

#if MULTITHREADED
void create_dispatchers(int stacksize, command_buf_context_t *bufs)
{
    static dispatcher_t dispatchers[NUM_BUFFERS];
    for (int i=0; i < NUM_BUFFERS; i++) {
        dispatchers[i].queue = xQueueCreate(1, sizeof(command_buf_t*));
        xTaskCreate( dispatch, "Dispatch Task", stacksize, dispatchers[i].queue, tskIDLE_PRIORITY + 1, &(dispatchers[i].task) );
        bufs->bufs[i].object = &dispatchers[i];
    }
}
#endif
