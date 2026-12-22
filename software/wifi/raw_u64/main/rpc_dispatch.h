/*
 * rpc_dispatch.h
 *
 *  Created on: Nov 10, 2021
 *      Author: gideon
 */

#ifndef SOFTWARE_WIFI_SCAN_MAIN_RPC_DISPATCH_H_
#define SOFTWARE_WIFI_SCAN_MAIN_RPC_DISPATCH_H_

#ifndef RECOVERYAPP
    #include "freertos/FreeRTOS.h"
    #include "freertos/queue.h"
    #include "freertos/task.h"
#endif
#include "cmd_buffer.h" // For the constant NUM_BUFFERS

typedef struct {
    TaskHandle_t task;
    QueueHandle_t queue;
} dispatcher_t;

void create_dispatchers(int stacksize, command_buf_context_t *bufs);
void dispatch(void *ct);
void dispatch_command(command_buf_t *buf);
void start_dispatch(QueueHandle_t queue);
void send_button_event(uint8_t button);
void send_keepalive();

#define IDENT_STRING "ESP32 WiFi Bridge V1.32"
#define IDENT_MAJOR   1
// 1.32: master's changes (1.23 and 1.24, below) together with this PR's (1.20 to 1.30, below): the module
//       differs from every earlier build, so that the updater installs it.
// 1.30: the TLS engine no longer passes a NULL pointer with length 0 to memchr and memcpy (undefined behaviour).
// 1.29: the TLS client offers its key-exchange groups as X25519, P-384, P-256, P-521 (P-384 ahead of P-256).
// 1.27: CMD_GET_RANDOM no longer checks the random source a second time after the draw; the entropy gate
//       it holds already keeps the radio from changing.
// 1.26: the TLS root list (software/u64ctrl/ca) drops the roots NSS master has deleted, no longer trusts
//       for websites or distrusts for every certificate still valid (Buypass Class 2 and 3, QuoVadis Root CA 1
//       and 3 G3, Certigna Root CA, Izenpe.com).
// 1.25: every random draw of the TLS task holds the entropy gate for that draw (tls_rng_gate), so a radio
//       start or stop or a read of the voltages cannot switch the random source off in the middle of one;
//       a draw with no source ends the handshake as NO ENTROPY.
// 1.24: the module sends the frames it has queued into the UART's TX FIFO itself, as many as fit, instead
// of one per TX interrupt, so that replies queued together do not wait for the next frame to be sent.
// 1.23: a bytes-lost overflow of the UART RX FIFO throws away the frame it hit and skips to the next frame
// instead of delivering a cut or glued frame to the dispatcher.
// 1.22: TLS client sessions (CMD_TLS_*) on their own task, and the Mozilla root list of
//       software/u64ctrl/ca as the certificate bundle.
// 1.21: CMD_GET_RANDOM, served with the radio off too, from the SAR ADC source.
// 1.20: built with ESP-IDF 6.1.1.
// 1.18: the idle connector handles every queued command and event before it waits, so a
// Disable behind an Enable is not left queued; the wait for its own disconnect is bounded
// (3 s); events from before a radio stop are dropped; a CMD_WIFI_CONNECT must hold the
// whole password.
// 1.8: turns its radio off and on when asked (CMD_WIFI_DISABLE / CMD_WIFI_ENABLE) and
// starts with it off until the Ultimate sends Enable or Autoconnect (or, without the
// switch, asks for the connection state); after a restart of its own it puts the radio
// back as it was and sends EVENT_RESTARTED. Joins the strongest access point of an
// SSID, or the one the Ultimate picked when it sends its BSSID. EVENT_DISCONNECTED
// carries the reason the station gave.
// 1.7: terminates 32-character SSIDs and 64-character passwords, and reads
// them back from NVS whole.
// 1.6: the connector retries after a dropped link instead of idling in
// Disconnected forever. The Ultimate's updater only reflashes the module
// when this differs from what the module reports, so a module change that
// does not bump it is silently never installed.
#define IDENT_MINOR   32
#define MULTITHREADED 0
#define DISPATCHER_STACK 3072 // TLS runs on its own task, so this stays small

#endif /* SOFTWARE_WIFI_SCAN_MAIN_RPC_DISPATCH_H_ */
