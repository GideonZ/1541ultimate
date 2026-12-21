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
void start_dispatch(QueueHandle_t queue);
void send_button_event(uint8_t button);
void send_keepalive();

#define IDENT_STRING "ESP32 WiFi Bridge V1.39"
#define IDENT_MAJOR   1
// 1.39: merge of master (1.36) with the TLS branch (1.31 to 1.38); above both so the updater installs it.
// 1.38: CMD_GET_RANDOM no longer checks the random source a second time after the draw; the entropy gate
// it holds already keeps the radio from changing. A refused TLS version is reported as the ServerHello
// carried it.
// 1.37: the recovery's root list drops the roots NSS master has deleted, no longer trusts
// for websites or distrusts for every certificate still valid (Buypass Class 2 and 3,
// QuoVadis Root CA 1 and 3 G3, Certigna Root CA, Izenpe.com).
// 1.36: serves the TLS client sessions of software/wifi/tls (CMD_TLS_*, 0x30-0x35), built with
// the mbedTLS options the engine needs (TLS 1.3, certificate dates, client only, no renegotiation).
//       Every random draw of the TLS task holds the entropy gate for that draw (tls_rng_gate), so a radio
//       start or stop cannot switch the source off in the middle of one, and a voltage read with the radio on
//       holds the gate shared; a draw with no source ends the handshake as NO ENTROPY. The recovery does not
//       check certificate dates while the clock is unknown (SNTP not run and time() before 2024).
// 1.32: CMD_GET_RANDOM, served with the radio off too, from the SAR ADC source; starts and
// stops the radio through the code it shares with the U64 module.
// 1.31: built with ESP-IDF 6.1.1; the recovery code uses PSA Crypto (mbedTLS 4).
// 1.36: "WiFi Enabled" is kept in the module's NVS: a stored Disabled leaves the radio off at
// boot, and the Ultimate's Enable and Disable update the copy. A Disable during a recovery
// is answered ESP_ERR_INVALID_STATE: the radio stays on, the setting is stored. A failed
// write of the copy is retried while the connector idles. A radio start clears the Disabled
// flag before it sends EVENT_DISCONNECTED. An Enable is written also when the copy cannot be
// read. After a restart of its own (a crash, a watchdog, a brownout) that starts the
// radio, the module sends EVENT_RESTARTED first, so that an Ultimate with WiFi Disabled asks
// for the radio off again.
// 1.30: the recovery's root list drops the roots NSS master has deleted, no longer trusts
// for websites or distrusts for every certificate still valid (Buypass Class 2 and 3,
// QuoVadis Root CA 1 and 3 G3, Certigna Root CA, Izenpe.com).
// 1.29: the idle connector handles every queued command and event before it waits, so a
// Disable behind an Enable is not left queued; the wait for its own disconnect is bounded
// (3 s); events from before a radio stop are dropped; a CMD_WIFI_CONNECT must hold the
// whole password.
// 1.22: a Disable or Autoconnect during the AP list walks is no longer lost, Enable
// reconnects after a Disconnect, a Scan while Disabled is refused and a Connect leaves
// Disabled. Joins the strongest access point of an SSID, or the one the Ultimate picked
// when it sends its BSSID. EVENT_DISCONNECTED carries the reason the station gave.
// 1.21: a recovery trusts Mozilla's root list of 2026-10-20 (software/u64ctrl/ca), which
// no longer holds the emSign roots G3, C1 and C3, instead of the one in ESP-IDF 5.3.1.
// 1.20: terminates 32-character SSIDs and 64-character passwords, and reads
// them back from NVS whole.
// 1.19: a recovery also tries the my_hotspot access point after the stored ones.
// 1.18: recovers the firmware over Wi-Fi when the switch is held down for three
// seconds while off, and stores the recovery server the menu sets.
// 1.14: wakes the machine on a magic packet, and stores whether it should.
// 1.13: the module stores the power on behavior after a loss of input power.
// 1.12: the connector retries after a dropped link instead of idling in
// Disconnected forever. The Ultimate's updater only reflashes the module
// when this is higher than what the module reports, so a module change that
// does not bump it is silently never installed, and an older release never
// replaces a newer module.
#define IDENT_MINOR   39
#define MULTITHREADED 0
#define DISPATCHER_STACK 3072

#endif /* SOFTWARE_WIFI_SCAN_MAIN_RPC_DISPATCH_H_ */
