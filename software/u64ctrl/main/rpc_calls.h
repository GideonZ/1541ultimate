/*
 * rpc_calls.h
 *
 *  Created on: Nov 7, 2021
 *      Author: gideon
 */

#ifndef SOFTWARE_WIFI_SCAN_MAIN_RPC_CALLS_H_
#define SOFTWARE_WIFI_SCAN_MAIN_RPC_CALLS_H_

#include <stdint.h>
#include "lwip/sockets.h"
#include "lwip/netdb.h"

#define DEFAULT_SCAN_LIST_SIZE 24

typedef struct {
    uint8_t command;
    uint8_t thread;
    uint16_t sequence;
} rpc_header_t;

#include "rpc_shared.h"

typedef struct {
    rpc_header_t hdr;
    int esp_err; // to be casted to esp_err_t
} rpc_espcmd_resp;

typedef struct {
    rpc_header_t hdr;
} rpc_identify_req;

typedef struct {
    rpc_header_t hdr;
    uint16_t major;
    uint16_t minor;
    char string;
} rpc_identify_resp;

typedef struct {
    rpc_header_t hdr;
    int esp_err; // to be casted to esp_err_t
    uint16_t vbus;
    uint16_t vaux;
    uint16_t v50;
    uint16_t v33;
    uint16_t v18;
    uint16_t v10;
    uint16_t vusb;
} rpc_get_voltages_resp;

typedef struct {
    rpc_header_t hdr;
    int esp_err; // to be casted to esp_err_t
    uint8_t mac[6];
} rpc_getmac_resp;

typedef struct {
    rpc_header_t hdr;
    int esp_err; // to be casted to esp_err_t
    uint8_t status;
} rpc_get_connection_resp;

typedef struct {
    rpc_header_t hdr;
    int baudrate;
    uint8_t flowctrl;
    uint8_t inversions;
} rpc_setbaud_req;

typedef struct {
    rpc_header_t hdr;
    uint8_t auth_mode; // to be casted to wifi_auth_mode_t
    char ssid[32];
    char password[64];
    // The AP picked from the scan list. Optional: a request that ends at the
    // password, or has these all zero, means any AP with the SSID.
    uint8_t bssid[6];
    uint8_t channel;
} rpc_wifi_connect_req;

typedef struct {
    rpc_header_t hdr;
    char serial[16];
} rpc_set_serial_req;

typedef struct {
    rpc_header_t hdr;
    int esp_err;
    char serial[16];
} rpc_get_serial_resp;

typedef struct {
    rpc_header_t hdr;
    uint8_t mode; // POWERON_MODE_* from power_state.h
} rpc_set_power_mode_req;

typedef struct {
    rpc_header_t hdr;
    int esp_err;
    uint8_t mode;       // POWERON_MODE_* from power_state.h
    uint8_t last_state; // 1 when the machine was on at the last power transition
} rpc_get_power_mode_resp;

typedef struct {
    rpc_header_t hdr;
    uint8_t enabled; // WAKE_ON_WIFI_* from power_state.h
} rpc_set_wake_on_wifi_req;

typedef struct {
    rpc_header_t hdr;
    int esp_err;
    uint8_t enabled; // WAKE_ON_WIFI_* from power_state.h
} rpc_get_wake_on_wifi_resp;

// The recovery server tried before the built-in ones; "" for none.
#define RPC_RECOVERY_URL_LEN 128 // including the NUL

typedef struct {
    rpc_header_t hdr;
    char url[RPC_RECOVERY_URL_LEN];
} rpc_set_recovery_url_req;

typedef struct {
    rpc_header_t hdr;
    int esp_err;
    char url[RPC_RECOVERY_URL_LEN];
} rpc_get_recovery_url_resp;

/* 42 byte AP record */
typedef struct {
    uint8_t bssid[6];            // MAC address of AP
    uint8_t ssid[33];            // SSID of AP
    uint8_t channel;             // channel of AP
    int8_t  rssi;                // signal strength of AP
    uint8_t authmode;            // authmode of AP
} ultimate_ap_record_t;

typedef struct {
    uint8_t num_records;
    uint8_t reserved;
    ultimate_ap_record_t aps[DEFAULT_SCAN_LIST_SIZE];
} ultimate_ap_records_t;

typedef struct {
    rpc_header_t hdr;
    int esp_err;
    ultimate_ap_records_t rec;
} rpc_scan_resp;

typedef struct {
    rpc_header_t hdr;
    u16_t len;
    char data;
} rpc_rx_pkt;

typedef struct {
    rpc_header_t hdr;
    char timezone[128];
} rpc_get_time_req;

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t weekday;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} esp_datetime_t;

typedef struct {
    rpc_header_t hdr;
    int esp_err;
    esp_datetime_t datetime;
} rpc_get_time_resp;

//----------------------------------
// send raw packet
typedef struct {
    rpc_header_t hdr;
    uint32_t length;
    char data;
} rpc_send_eth_req;

typedef struct { // this response might be deprecated soon
    rpc_header_t hdr;
} rpc_send_eth_resp;

// Events
typedef struct {
    rpc_header_t hdr;
    uint32_t ip;       // to be casted to [esp_]ip4_addr_t
    uint32_t netmask;  // to be casted to [esp_]ip4_addr_t
    uint32_t gw;       // to be casted to [esp_]ip4_addr_t
    uint8_t changed;
} event_pkt_got_ip;

typedef struct {
    rpc_header_t hdr;
    uint8_t ssid[32];
} event_pkt_connected;

// EVENT_DISCONNECTED may carry the reason (wifi_event_sta_disconnected_t.reason)
// after the header. 0 and a bare header both mean that it is not known.
typedef struct {
    rpc_header_t hdr;
    uint8_t reason;
} event_pkt_disconnected;

//----------------------------------
#include "rpc_tls.h" // CMD_TLS_* opcodes and the TLS session layouts, software/wifi/tls

#define CMD_ECHO              0x01
#define CMD_IDENTIFY          0x02
#define CMD_SET_BAUD          0x03
#define CMD_WIFI_SCAN         0x04
#define CMD_WIFI_CONNECT      0x05
#define CMD_WIFI_DISCONNECT   0x06
#define CMD_WIFI_GETMAC       0x07
#define CMD_SEND_PACKET       0x08
#define CMD_MODEM_ON          0x09
#define CMD_MODEM_OFF         0x0A
#define CMD_WIFI_IS_CONNECTED 0x0B
#define CMD_GET_VOLTAGES      0x0C
#define CMD_WIFI_ENABLE       0x0D
#define CMD_WIFI_DISABLE      0x0E
#define CMD_MACHINE_OFF       0x0F
#define CMD_GET_TIME          0x10
#define CMD_CLEAR_APS         0x11
#define CMD_WIFI_AUTOCONNECT  0x12
#define CMD_MACHINE_REBOOT    0x13
#define CMD_SET_SERIAL        0x14
#define CMD_GET_SERIAL        0x15
#define CMD_SET_POWER_MODE    0x16
#define CMD_GET_POWER_MODE    0x17
#define CMD_SET_WAKE_ON_WIFI  0x18
#define CMD_GET_WAKE_ON_WIFI  0x19
#define CMD_SET_RECOVERY_URL  0x1A
#define CMD_GET_RECOVERY_URL  0x1B
// 0x20 is CMD_GET_RANDOM, in rpc_shared.h
// CMD_TLS_OPEN .. CMD_TLS_SET_CA (0x30-0x35): rpc_tls.h

#define EVENT_CONNECTED     0x40
#define EVENT_GOTIP         0x41
#define EVENT_DISCONNECTED  0x42
#define EVENT_RECV_PACKET   0x43
#define EVENT_RESCAN        0x44
#define EVENT_KEEPALIVE     0x45
#define EVENT_DISABLED      0x46
#define EVENT_RESTARTED     0x47 // the module restarted on its own and started its radio

#define EVENT_BUTTON        0x80
#define EVENT_FREEZE        0x81
#define EVENT_MENU          0x82
#define EVENT_RESET         0x83

#define EVENT_JOYSTICK      0x90


#endif /* SOFTWARE_WIFI_SCAN_MAIN_RPC_CALLS_H_ */
