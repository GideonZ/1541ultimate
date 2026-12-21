/* Wifi modem for the Ultimate 64-II

   This file sets up the the WiFi modem task. It will scan for WiFi networks and
   communicate the APs through the UART to the Ultimate 64-II, which will display
   the networks on the screen. All network traffic is forwarded to the Ultimate 64-II.
*/

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_system.h"
#include "my_uart.h"
#include "dump_hex.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "esp_vfs_eventfd.h"
#include "../lwip/esp_netif_lwip_internal.h"
#include "driver/gpio.h"
#include "soc/io_mux_reg.h"

#include "sntp.h"
#include "rpc_calls.h"
#include "rpc_dispatch.h"
#include "wifi_modem.h"
#include "pinout.h"
#include "power_state.h"
#include "button_handler.h"
#include "wol_magic.h"
#include "recovery.h"
#include "wifi_radio.h"

#define NET_CMD_BUFSIZE 512

static const char *TAG = "raw_bridge";

/* Reconnecting after the link drops.
 *
 * WIFI_EVENT_STA_DISCONNECTED only records that we are no longer associated;
 * nothing here used to act on it, and the connector task below idled in
 * Disconnected until the Ultimate asked it to do something. An access point
 * rebooting, or deauthenticating a client it considers idle, therefore took
 * the machine off the network until it was power cycled. The same applies at
 * startup: if no known AP answers, StoredAPs falls through to Disconnected and
 * stays there, so a device booted while its AP is down never connects.
 *
 * Retries start soon enough to ride out a brief outage and back off to a
 * minute so a genuinely absent AP is not hammered. */
#define WIFI_RETRY_MIN_MS  5000
#define WIFI_RETRY_MAX_MS 60000

/* How long the connector waits for the event of its own esp_wifi_disconnect().
 * The call returns ESP_OK also when the station has already left the AP, and
 * then no event comes. */
#define WIFI_DISCONNECT_WAIT_MS 3000

/* "WiFi Enabled" whose write to the NVS failed (power_set_wifi_enabled): -1 for none, else
 * the value. The connector writes it again while it idles, every WIFI_STORE_RETRY_MS, up to
 * WIFI_STORE_TRIES writes in all; a newer Enable or Disable replaces it. */
#define WIFI_STORE_RETRY_MS 2000
#define WIFI_STORE_TRIES    5
static int store_pending = -1;
static int store_tries;

/* Set when the *user* asked to disconnect, so that request is not undone a few
 * seconds later. esp_wifi_disconnect() produces the same event as a dropped
 * link, so intent is the only thing that tells the two apart.
 *
 * Only an incoming request clears it -- see handle_connect_command() -- and
 * never the retry ladder, which reaches attempt_connect() through
 * wifi_connect_to_scanned() and wifi_connect_to_stored(). Clearing it down
 * there would let a retry that is already under way erase a disconnect the
 * user asked for a moment later.
 *
 * Written by the dispatcher task, read by the connector task, so volatile:
 * the read below sits in a loop that the compiler would otherwise be free to
 * hoist it out of. */
static volatile bool user_disconnected = false;

void wifi_note_user_disconnect(void)
{
    user_disconnected = true;
}

// Allocate some buffers to work with
command_buf_context_t work_buffers;

// do not put it on the stack
wifi_ap_record_t ap_info[DEFAULT_SCAN_LIST_SIZE];
uint16_t ap_count = 0;
uint16_t connected_g = 0;
uint16_t disabled_g = 0;
bool self_restart_g = false; // the module restarted on its own (a crash, a watchdog, a brownout)

esp_netif_t *my_sta_netif = NULL;
netif_input_fn default_input;
netif_output_fn default_output;

SemaphoreHandle_t connect_semaphore;
QueueHandle_t connect_commands;
QueueHandle_t connect_events;
ConnectCommand_t last_connect;

typedef enum {
    LastAP, Scanning, ScannedAPs, StoredAPs, Connected, Disconnected, Disabled,
} ConnectState_t;
static const char *states[] = { "LastAP", "Scanning", "ScannedAPs", "StoredAPs", "Connected", "Disconnected", "Disabled" }; 

// typedef err_t (*netif_input_fn)(struct pbuf *p, struct netif *inp);

static err_t hacked_recv(struct pbuf *p, struct netif *inp)
{
    static uint16_t seq = 0;
    command_buf_t *reply;
    if ((memcmp(p->payload, inp->hwaddr, 6) == 0) || 
        (memcmp(p->payload, "\xff\xff\xff\xff\xff\xff", 6) == 0)) {

        // gpio_set_level(IO_ESP_LED, 0); // ON!

        if (my_uart_get_buffer(UART_NUM_1, &reply, 100)) {
            rpc_rx_pkt *pkt = (rpc_rx_pkt *)reply->data;
            pkt->hdr.command = EVENT_RECV_PACKET;
            pkt->hdr.thread = 0xFF;
            pkt->hdr.sequence = seq++;
            pkt->len = p->len;
            memcpy(&pkt->data, p->payload, p->len);
            reply->size = sizeof(rpc_rx_pkt) + p->len - 1;
            pbuf_free(p);
            my_uart_transmit_packet(UART_NUM_1, reply);
            return ERR_OK;
        } else {
            ESP_LOGW(TAG, "No buffer to send packet.");
            pbuf_free(p); // dropped, and reported as handled
            return ERR_OK;
        }
    } else { // dropped, wrong mac and no broadcast
        pbuf_free(p);
        return ERR_OK;
    }
}

static err_t hacked_tx(struct netif *netif, struct pbuf *pbuf, const struct ip4_addr *addy)
{
    //pbuf_free(pbuf);
    return ERR_OK;
}


/* Wake on Wi-Fi.
 *
 * While the machine is off, the only thing on the network is this module, on
 * its own lwIP. Frames arrive through netif->input, the slot hacked_recv holds
 * while the machine is on, so that is where a magic packet is watched for. The
 * frame is always handed on to the stack that was there, which keeps the
 * association, the DHCP lease and SNTP alive and answers the ARP a unicast
 * magic packet needs.
 *
 * Only Wi-Fi can do this: the wired PHY sits in the FPGA power domain, which is
 * down with the machine.
 *
 * Written from the button handler's task, read in the frame path, so volatile. */
static volatile bool wake_armed = false;

/* The last known machine state, so a netif whose input slot was reset can be
 * watched again without the button handler saying so twice. */
static volatile int wake_machine_on = 1;

static err_t wake_watch_recv(struct pbuf *p, struct netif *inp)
{
    if (wake_armed) {
        // Static: 256 bytes is too much for the receive task's stack, and
        // netif->input is called from that one task, so one buffer is enough.
        static uint8_t frame[WOL_SCAN_BYTES];
        // pbuf_copy_partial() flattens a chain and clamps to what is there.
        const uint16_t got = pbuf_copy_partial(p, frame, sizeof(frame), 0);
        if (wol_is_magic_packet(frame, got, inp->hwaddr)) {
            ESP_LOGI(TAG, "Magic packet received; switching the machine on.");
            // Disarmed only once the event is queued: the post does not
            // block, and wake tools repeat the packet, so a failed post is
            // exactly when staying armed saves the wake.
            if (extern_button_event(BUTTON_ON) == pdTRUE) {
                wake_armed = false;
            } else {
                ESP_LOGW(TAG, "Could not post the wake; staying armed for the next packet.");
            }
        }
    }
    if (!default_input) {
        pbuf_free(p);
        return ERR_OK;
    }
    return default_input(p, inp);
}

/* Called on every power transition and once at startup, with the state the
 * machine is now in. Reads the setting each time. */
void wake_on_wifi_update(int machine_on)
{
    wake_machine_on = machine_on;
    if (!my_sta_netif) {
        return;
    }
    struct netif *lw = ((struct esp_netif_obj *)my_sta_netif)->lwip_netif;
    if (!lw) {
        return;
    }

    // No watching before wifi_init() has recorded default_input. The decision
    // lives in power_state.c, where a host build can reach it.
    if (power_should_watch_for_wake(machine_on, default_input != NULL)) {
        wake_armed = true;
        lw->input = wake_watch_recv;
        ESP_LOGI(TAG, "Wake on Wi-Fi armed.");
        return;
    }

    wake_armed = false;
    // Only our own watcher is removed: while the machine is on, that slot
    // belongs to the application's hacked_recv.
    if (lw->input == wake_watch_recv) {
        lw->input = default_input;
    }
}


static void got_ip_event_handler(void *esp_netif, esp_event_base_t base, int32_t event_id, void *data)
{
    const ip_event_got_ip_t *event = (const ip_event_got_ip_t *) data;

    ESP_LOGI(TAG, "Got ip: " IPSTR ", mask: " IPSTR ", gw: " IPSTR,
             IP2STR(&event->ip_info.ip),
             IP2STR(&event->ip_info.netmask),
             IP2STR(&event->ip_info.gw));

    obtain_time();
    print_time();

    ESP_LOGI(TAG, "Time obtained; now reporting to ultimate that we got an IP.");

    command_buf_t *reply;
    if (my_uart_get_buffer(UART_NUM_1, &reply, 100)) {
        event_pkt_got_ip *ev = (event_pkt_got_ip *)reply->data;
        ev->hdr.command = EVENT_GOTIP;
        ev->hdr.thread = 0xFF;
        ev->hdr.sequence = 0;
        ev->ip = event->ip_info.ip.addr;
        ev->netmask = event->ip_info.netmask.addr;
        ev->gw = event->ip_info.gw.addr;
        ev->changed = event->ip_changed;
        reply->size = sizeof(event_pkt_got_ip);
        my_uart_transmit_packet(UART_NUM_1, reply);
    } else {
        ESP_LOGW(TAG, "No buffer to send event.");
    }
}

// reason: what EVENT_DISCONNECTED says (0: unknown, as for a disconnect this module makes up)
static void send_event(uint8_t evcode, uint8_t reason)
{
    command_buf_t *reply;
    if (my_uart_get_buffer(UART_NUM_1, &reply, 100)) {
        rpc_header_t *ev = (rpc_header_t *)reply->data;
        ev->command = evcode;
        ev->thread = 0xFF;
        ev->sequence = 0;
        reply->size = sizeof(rpc_header_t);
        if (evcode == EVENT_CONNECTED) {
            event_pkt_connected *ev2 = (event_pkt_connected *)reply->data;
            memcpy(ev2->ssid, last_connect.ssid, 32);
            reply->size = sizeof(event_pkt_connected);
        } else if (evcode == EVENT_DISCONNECTED) {
            ((event_pkt_disconnected *)reply->data)->reason = reason;
            reply->size = sizeof(event_pkt_disconnected);
        }
        ESP_LOGI(TAG, "Sending event %d to ultimate", evcode);
        if(my_uart_transmit_packet(UART_NUM_1, reply) == pdFALSE) {
            ESP_LOGW(TAG, "Failed to send event to ultimate");
        }
    } else {
        ESP_LOGW(TAG, "No buffer to send event.");
    }
}

void wifi_send_connected_event(void)
{
    if(connected_g) {
        send_event(EVENT_CONNECTED, 0);
    } else if(disabled_g) {
        send_event(EVENT_DISABLED, 0);
    }
}

// Records the netif's own input and output slots once lwIP has attached it, which the first
// radio start does: a module that boots Disabled has no such slots until an Enable, so this is
// also called at STA_START. Never records one of our own hooks.
void wifi_record_netif_defaults(void)
{
    if (!my_sta_netif) {
        return;
    }
    struct netif *lw = ((struct esp_netif_obj *)my_sta_netif)->lwip_netif;
    if (lw && lw->input && (lw->input != hacked_recv) && (lw->input != wake_watch_recv)) {
        default_input = lw->input;
        default_output = lw->output;
    }
}

static void wifi_event_handler(void *esp_netif, esp_event_base_t base, int32_t event_id, void *data)
{
    ESP_LOGW(TAG, "WiFi Event %ld, data %p", event_id, data);
    ConnectEvent_t cev;

    uint8_t evcode = 0;
    uint8_t disc_reason = 0;
    switch(event_id) {
        case WIFI_EVENT_STA_START:
            wifi_record_netif_defaults();
            // Attaching the lwIP netif resets netif->input, so a machine that
            // is off is watched again from here. One that is on is left alone:
            // that slot then belongs to the application's own hook.
            if (!wake_machine_on) {
                wake_on_wifi_update(0);
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            evcode = EVENT_DISCONNECTED;
            disc_reason = data ? ((const wifi_event_sta_disconnected_t *)data)->reason : 0;
            cev.event_code = evcode;
            xQueueSend(connect_events, &cev, 10);
            xSemaphoreGive(connect_semaphore);
            connected_g = 0;
            break;
        case WIFI_EVENT_STA_CONNECTED:
            evcode = EVENT_CONNECTED;
            cev.event_code = evcode;
            xQueueSend(connect_events, &cev, 10);
            xSemaphoreGive(connect_semaphore);
            connected_g = 1;
            break;
        default:
            break;
    }
    if (evcode) {
        send_event(evcode, disc_reason);
    }
}
    
void enable_hook()
{
    struct netif *lw = ((struct esp_netif_obj *)my_sta_netif)->lwip_netif;
    if (lw) {
        lw->input = hacked_recv;
        lw->output = hacked_tx;
    }
}

void disable_hook()
{
    struct netif *lw = ((struct esp_netif_obj *)my_sta_netif)->lwip_netif;
    // No defaults yet: the radio has not been started since a Disabled boot, so the netif
    // still holds its own slots (or none)
    if (lw && default_input && default_output) {
        lw->input = default_input;
        lw->output = default_output;
    }
}

esp_err_t wifi_clear_aps(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_all(handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

// The radio at boot: started unless the Ultimate's setting, which this module keeps a copy
// of, is Disabled. Then it is not started at all, so a disabled unit never transmits after
// mains-in, before the Ultimate is running. The Ultimate tells its setting when it finds the
// module, and that wins.
esp_err_t wifi_start_at_boot(void)
{
    if (!power_get_wifi_enabled()) {
        ESP_LOGI(TAG, "WiFi is stored as Disabled: not starting the radio.");
        disabled_g = 1;
        return ESP_OK;
    }
    return radio_start();
}

// Initialize Wi-Fi as sta
static void wifi_init()
{
    ESP_ERROR_CHECK(esp_netif_init());

    ESP_ERROR_CHECK(esp_event_loop_create_default());
    my_sta_netif = esp_netif_create_default_wifi_sta();
    assert(my_sta_netif);
    
    configure_sntp_servers();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(wifi_start_at_boot());

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        &got_ip_event_handler,
                                                        NULL,
                                                        NULL));

    wifi_record_netif_defaults();
}

uint8_t wifi_get_connection()
{
    return (uint8_t)connected_g;
}

// Initialize Wi-Fi issue scan command
esp_err_t wifi_scan(ultimate_ap_records_t *ult_records)
{
    if (ult_records) {
        ult_records->reserved = 0;
        ult_records->num_records = 0;
    }

    esp_err_t err;

    uint16_t number = DEFAULT_SCAN_LIST_SIZE;
    memset(ap_info, 0, sizeof(ap_info));
    ap_count = 0;

    err = esp_wifi_scan_start(NULL, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to start scan: %d", err);
        return err;
    }
    err = esp_wifi_scan_get_ap_num(&ap_count);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to get AP count: %d", err);
        return err;
    }
    err = esp_wifi_scan_get_ap_records(&number, ap_info);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to get AP records: %d", err);
        return err;
    }

    ESP_LOGI(TAG, "Total APs scanned = %u", ap_count);
    if (ap_count > DEFAULT_SCAN_LIST_SIZE) {
    	ap_count = DEFAULT_SCAN_LIST_SIZE;
    }

    if (ult_records) {
        for (int i = 0; i < ap_count; i++) {
            memcpy(ult_records->aps[i].bssid, ap_info[i].bssid, 6);
            memcpy(ult_records->aps[i].ssid, ap_info[i].ssid, 33);
            ult_records->aps[i].channel = ap_info[i].primary;
            ult_records->aps[i].rssi = ap_info[i].rssi;
            ult_records->aps[i].authmode = ap_info[i].authmode;
        }

        ult_records->num_records = (uint8_t)ap_count;
    } else {
        ESP_LOGW(TAG, "No buffer to send scan results.");
        for (int i = 0; i < ap_count; i++) {
            ESP_LOGI(TAG, "SSID: %s, RSSI: %d, AUTH: %d", ap_info[i].ssid, ap_info[i].rssi, ap_info[i].authmode);
        }
    }
    return ESP_OK;
}

static esp_err_t store_password(nvs_handle_t handle, char *key, const char *password, uint8_t auth_mode)
{
    key[0] = 'p'; // password pa, pb, pc, pd, ...
    esp_err_t err = nvs_set_str(handle, key, password);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to store password: %d", err);
        return err;
    }
    key[0] = 'm'; // authmode ma, mb, mc, md, ...
    err = nvs_set_u8(handle, key, auth_mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to store authmode: %d", err);
        return err;
    }
    err = nvs_commit(handle);
    return err;
}

esp_err_t wifi_store_ap(ConnectCommand_t *cmd)
{
    const char *ssid = (const char *)cmd->ssid;
    const char *password = cmd->pw;
    const uint8_t auth_mode = cmd->auth_mode;

    nvs_handle_t handle;
    esp_err_t err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return err;
    }
    int stored = 0;
    char key[4] = {0};

    for(int i=0; i<16; i++) {
        key[0] = 's';
        key[1] = 'a' + i;
        key[2] = '0'; // SSID sa, sb, sc, sd, ...
        size_t len = 33;
        char ssid_buf[33];
        // see if the ssid has been stored already
        err = nvs_get_str(handle, key, ssid_buf, &len);
        if (err != ESP_OK) { // nope, it doesn't exist
            ESP_LOGI(TAG, "SSID does not exist yet: %d", err);
            err = nvs_set_str(handle, key, ssid);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Failed to store SSID: %d", err);
                return err;
            }
            err = store_password(handle, key, password, auth_mode);
            cmd->list_index = i;
            stored = 1;
            break;
        } else {
            if (strcmp(ssid_buf, ssid) == 0) {
                ESP_LOGI(TAG, "SSID %s already stored, overwriting...", ssid);
                err = store_password(handle, key, password, auth_mode);
                cmd->list_index = i;
                stored = 1;
                break;
            }
        }
    }
    if (!stored) {
        ESP_LOGE(TAG, "No more space to store SSID %s", ssid);
        key[0] = 's';
        key[1] = 'a'; // overwrite first (oldest?) entry
        err = nvs_set_str(handle, key, ssid);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to store SSID: %d", err);
            return err;
        }
        cmd->list_index = 0;
        err = store_password(handle, key, password, auth_mode);
    }
    nvs_close(handle);
    return err;
}

esp_err_t wifi_set_last_ap(int index)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return err;
    }
    err = nvs_set_i8(handle, "last", (int8_t)index);
    nvs_close(handle);
    return err;
}

esp_err_t attempt_connect(const char *ssid, const char *passwd, uint8_t authmode, const uint8_t *bssid, uint8_t channel)
{
    if (connected_g) {
        esp_err_t err = esp_wifi_disconnect();
        ESP_LOGW(TAG, "Connect request, but was connected. Waiting now for disconnect event.");
        ConnectEvent_t ev;
        if (err == ESP_OK) {
            if (xQueueReceive(connect_events, &ev, pdMS_TO_TICKS(WIFI_DISCONNECT_WAIT_MS)) != pdTRUE) {
                ESP_LOGW(TAG, "No disconnect event; connecting anyway.");
            } else if (ev.event_code != EVENT_DISCONNECTED) {
                ESP_LOGE(TAG, "Would have expected disconnect event, %d", ev.event_code);
            } else if (ev.event_code != EVENT_CONNECTED) {
                ESP_LOGI(TAG, "Properly disconnected.");
            } else {
                ESP_LOGE(TAG, "Unreachable code");
            }
        } else {
            ESP_LOGE(TAG, "Failed to disconnect: %d", err);
        }
    }

    wifi_config_t wifi_config_auto;
    memset(&wifi_config_auto, 0, sizeof(wifi_config_t));

    if (authmode > 7) {
        ESP_LOGW(TAG, "Auth mode incorrect %d; changed to 7.", authmode);
        authmode = 7;
    }
    wifi_config_auto.sta.threshold.authmode = authmode;
    memcpy(&wifi_config_auto.sta.ssid, ssid, 32);
    memcpy(&wifi_config_auto.sta.password, passwd, 64);
    wifi_config_auto.sta.pmf_cfg.capable = true;
    wifi_config_auto.sta.pmf_cfg.required = false;
    // One network often has several access points under the same SSID. The
    // default fast scan joins the first of them it hears, going up from
    // channel 1, however far away that one is. Scan all channels and take the
    // one with the strongest signal; the others stay as fallbacks.
    wifi_config_auto.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi_config_auto.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    // Unless the user picked one of them from the list: then only that one,
    // with its channel scanned first.
    if (bssid && memcmp(bssid, "\0\0\0\0\0\0", 6)) {
        wifi_config_auto.sta.bssid_set = true;
        memcpy(wifi_config_auto.sta.bssid, bssid, 6);
        if ((channel >= 1) && (channel <= 13)) {
            wifi_config_auto.sta.channel = channel;
        }
    }

    // The outcome of this attempt is the next event: drop any that came before it, such
    // as a link drop not handled yet or a disconnect that came after the wait above
    xQueueReset(connect_events);
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config_auto);
    if (err == ESP_OK) {
        err = esp_wifi_connect();
    }
    ESP_LOGI(TAG, "Connecting to %s, with password %s, mode %d -> Err = %d", ssid, passwd, authmode, err);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to connect: %d", err);
    }
    return err;
}

void wifi_list_aps(void)
{
    nvs_handle_t handle;
    esp_err_t err = ESP_OK;
    char key[4] = {0};
    char ssid_entry[36];
    char pw_entry[68];
    size_t len;
    err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return;
    }
    for(int16_t i=0;i<16;i++) {
        key[0] = 's';
        key[1] = 'a' + i;
        key[2] = '0'; // SSID sa0, sb0, sc0, sd0, ...
        len = 36;
        err = nvs_get_str(handle, key, ssid_entry, &len);
        if (err == ESP_OK) {
            key[0] = 'p';
            len = 68;
            err = nvs_get_str(handle, key, pw_entry, &len);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Stored AP %d: '%s' '%s'", i, ssid_entry, pw_entry);
            } else {
                ESP_LOGI(TAG, "Stored AP %d: Failed to get password: %d", i, err);
            }
        } else {
            ESP_LOGI(TAG, "Stored AP %d: Failed to get SSID: %d", i, err);
        }
    }
    nvs_close(handle);
}

esp_err_t wifi_find_password(const uint8_t *ssid, char *pw, size_t maxlen, int16_t *list_idx)
{
    nvs_handle_t handle;
    esp_err_t err = ESP_OK;
    char key[4] = {0};
    char ssid_entry[36];
    size_t len;
    err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return err;
    }
    *list_idx = -1;
    for(int16_t i=0;i<16;i++) {
        key[0] = 's';
        key[1] = 'a' + i;
        key[2] = '0'; // SSID sa0, sb0, sc0, sd0, ...
        len = 36;
        err = nvs_get_str(handle, key, ssid_entry, &len);
        if (err != ESP_OK) { // entry doesn't exist
            err = ESP_ERR_NOT_FOUND;
        } else if (strcmp((const char *)ssid, ssid_entry) == 0) {
            key[0] = 'p';
            len = maxlen;
            err = nvs_get_str(handle, key, pw, &len);
            if (err == ESP_OK) {
                *list_idx = i;
                break;
            }
        }
    }

    nvs_close(handle);
    return err;
}

esp_err_t wifi_connect_to_scanned(int index)
{
    esp_err_t err;

    // now look up password
    err = ESP_OK;
    if (ap_info[index].authmode) {
        err = wifi_find_password(ap_info[index].ssid, last_connect.pw, sizeof(last_connect.pw), &last_connect.list_index);
    } else {
        // no authentication required. But make sure the user has configured this AP.
        err = wifi_find_password(ap_info[index].ssid, last_connect.pw, sizeof(last_connect.pw), &last_connect.list_index);
        if ((err == ESP_OK) && (last_connect.pw[0] != 0)) {
            // AP is known and configured, however, with a password. Do not allow to connect.
            err = ESP_ERR_NOT_FOUND;
        }
    }
    if (err == ESP_OK) { // known AP found
        strncpy(last_connect.ssid, (const char *)(ap_info[index].ssid), 32);
        last_connect.ssid[32] = 0;
        last_connect.auth_mode = ap_info[index].authmode;
        return attempt_connect(last_connect.ssid, last_connect.pw, last_connect.auth_mode, NULL, 0);
    }
    return err;
}

esp_err_t wifi_connect_to_stored(int index)
{
    nvs_handle_t handle;
    esp_err_t err = ESP_OK;
    
    if (index >= 16) {
        return ESP_ERR_NOT_FOUND;
    }

    err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return err;
    }

    char key[4] = {0};
    key[0] = 's';
    key[1] = 'a' + index;
    key[2] = '0'; // SSID sa, sb, sc, sd, ...

    size_t len = sizeof(last_connect.ssid);
    err = nvs_get_str(handle, key, last_connect.ssid, &len);
    if (err == ESP_OK) {
        key[0] = 'p'; // password pa, pb, pc, pd, ...
        len = sizeof(last_connect.pw);
        err = nvs_get_str(handle, key, last_connect.pw, &len);
        if (err == ESP_OK) {
            key[0] = 'm'; // authmode ma, mb, mc, md, ...
            err = nvs_get_u8(handle, key, &last_connect.auth_mode);
            if (err == ESP_OK) {
                last_connect.list_index = index;
                last_connect.buf = NULL;
                err = attempt_connect(last_connect.ssid, last_connect.pw, last_connect.auth_mode, NULL, 0);
            }
        }
    }
    nvs_close(handle);
    return err;
}

// Not stored and never made the last AP: it is only for the recovery.
esp_err_t wifi_connect_to_hotspot(void)
{
    memset(&last_connect, 0, sizeof(last_connect));
    strncpy(last_connect.ssid, recovery_hotspot_ssid, sizeof(last_connect.ssid));
    strncpy(last_connect.pw, recovery_hotspot_password, sizeof(last_connect.pw));
    last_connect.auth_mode = WIFI_AUTH_WPA2_PSK;
    last_connect.list_index = -1;
    return attempt_connect(last_connect.ssid, last_connect.pw, last_connect.auth_mode, NULL, 0);
}

esp_err_t wifi_connect_to_last()
{
    nvs_handle_t handle;
    esp_err_t err = ESP_OK;
    
    err = nvs_open("recent_aps", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS: %d", err);
        return err;
    }
    int8_t idx = -1;
    err = nvs_get_i8(handle, "last", &idx);
    nvs_close(handle);
    if ((err == ESP_OK) && (idx >= 0)) {
        ESP_LOGI(TAG, "Connecting To Last: %d", idx);
        err = wifi_connect_to_stored(idx);
    } else {
        ESP_LOGW(TAG, "Last AP not set.");
    }
    return err;
}

// Walks the ladder now, instead of when the retry timer next runs out.
void wifi_autoconnect(void)
{
    ConnectCommand_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.command = CMD_WIFI_AUTOCONNECT;
    if (xQueueSend(connect_commands, &cmd, 1000) == pdTRUE) {
        xSemaphoreGive(connect_semaphore);
    }
}

// Stores "WiFi Enabled" (0 or 1) for the next boot; see store_pending. A value that has
// just failed is logged once, not at each retry.
static void store_wifi_enabled(int enabled)
{
    if (store_pending != enabled) {
        store_tries = 0;
    }
    store_pending = enabled;
    if (power_set_wifi_enabled(enabled) == ESP_OK) {
        store_pending = -1;
    } else if (++store_tries >= WIFI_STORE_TRIES) {
        ESP_LOGE(TAG, "Could not store WiFi %s; giving up.", enabled ? "Enabled" : "Disabled");
        store_pending = -1;
    } else if (store_tries == 1) {
        ESP_LOGW(TAG, "Could not store WiFi %s; trying again.", enabled ? "Enabled" : "Disabled");
    }
}

// A recovery's Autoconnect (or a Connect) starts the radio from Disabled and leaves the
// stored setting alone: the radio then stays on until the next boot, which goes by the
// setting again. A recovery has to reach the network, whatever the setting says.
esp_err_t enable_wifi_if_needed(ConnectState_t state)
{
    if (state == Disabled) {
        ESP_LOGI(TAG, "Starting WiFi.");
        xQueueReset(connect_events); // nothing from before the start applies
        esp_err_t err = radio_start();
        if (err == ESP_OK) {
            // Cleared first: a connection query the dispatcher answers in between must not
            // send EVENT_DISABLED after the EVENT_DISCONNECTED of the start
            disabled_g = 0;
            send_event(EVENT_DISCONNECTED, 0);
        } else {
            ESP_LOGW(TAG, "Failed to start WiFi: %d", err);
        }
        return err;
    }
    return ESP_OK;
}

int handle_connect_command(ConnectCommand_t *cmd, ConnectState_t *state)
{
    ConnectEvent_t connect_event;
    command_buf_t *buf = cmd->buf;
    esp_err_t err;

    switch(cmd->command) {
        case CMD_WIFI_DISABLE:
            // The setting is kept first: it is what the next boot goes by, whatever the radio does now
            store_wifi_enabled(0);
            if (recovery_running()) {
                // A recovery downloads through this radio, and the firmware it replaces may
                // still be running and pushing its setting: only the copy changes
                ESP_LOGI(TAG, "Recovery is running: WiFi stays on, the setting is stored.");
                break;
            }
            if (*state == Disabled) {
                // The radio is off already (stored as Disabled at boot): confirm it
                send_event(EVENT_DISABLED, 0);
                disabled_g = 1;
                return 1;
            }
            if (*state == Connected) {
                ESP_LOGI(TAG, "Disconnecting from WiFi.");
                err = esp_wifi_disconnect();
                if (err == ESP_OK) {
                    // Off the AP, whether or not its event comes; should the stop below
                    // fail, the connector retries from Disconnected
                    xQueueReceive(connect_events, &connect_event, pdMS_TO_TICKS(WIFI_DISCONNECT_WAIT_MS));
                    *state = Disconnected;
                }
            }
            ESP_LOGI(TAG, "Stopping WiFi.");
            err = radio_stop();
            if (err == ESP_OK) {
                // What the radio reported before it stopped does not apply to the next
                // start. The event of the stop itself can come after this, so every
                // radio start clears the queue again.
                xQueueReset(connect_events);
                send_event(EVENT_DISABLED, 0);
                *state = Disabled;
                disabled_g = 1;
                return 1;
            } else {
                ESP_LOGW(TAG, "Failed to stop WiFi: %d", err);
            }
            break;
        case CMD_WIFI_ENABLE:
            store_wifi_enabled(1);
            if (*state == Disabled) {
                // Like a connect request, an Enable means the user wants to be on the
                // network again, so a Disconnect from before the Disable is spent
                user_disconnected = false;
                ESP_LOGI(TAG, "Starting WiFi.");
                xQueueReset(connect_events); // nothing from before the start applies
                err = radio_start();
                if (err == ESP_OK) {
                    disabled_g = 0; // before the event, as in enable_wifi_if_needed
                    send_event(EVENT_DISCONNECTED, 0);
                    *state = LastAP;
                    return 1;
                } else {
                    ESP_LOGW(TAG, "Failed to start WiFi: %d", err);
                }
            } else {
                ESP_LOGI(TAG, "WiFi is on already (state %s).", states[*state]);
            }
            break;
        case CMD_WIFI_SCAN:
            {
                rpc_scan_resp *resp = (rpc_scan_resp *)buf->data;
                if (*state == Disabled) {
                    // Disabled means the radio is off; a scan does not turn it on, Enable does
                    resp->esp_err = ESP_ERR_INVALID_STATE;
                    resp->rec.num_records = 0;
                } else {
                    resp->esp_err = wifi_scan(&resp->rec);
                }
                buf->size = sizeof(resp->hdr) + sizeof(resp->esp_err) + 2 + (resp->rec.num_records * sizeof(ultimate_ap_record_t));
                my_uart_transmit_packet(UART_NUM_1, buf);
            }
            break;
        // A request to connect -- from the menu or from the Ultimate at boot --
        // means the user wants to be on the network, so any earlier explicit
        // disconnect is spent. Scanning is not such a request and leaves it be.
        case CMD_WIFI_AUTOCONNECT:
            user_disconnected = false;
            err = enable_wifi_if_needed(*state);
            if (err == ESP_OK) {
                *state = LastAP;
            }
            return 1;
        case CMD_WIFI_CONNECT:
            user_disconnected = false;
            err = enable_wifi_if_needed(*state);
            if (err == ESP_OK) {
                // The radio is on: whatever the attempt gives, the connector goes on from
                // here and retries, as after a dropped link, not idle in Connected or
                // Disabled
                *state = Disconnected;
            }
            {
                last_connect = *cmd;
                last_connect.list_index = -1;
                rpc_espcmd_resp *resp = (rpc_espcmd_resp *)buf->data;
                if (err == ESP_OK) {
                    err = attempt_connect(last_connect.ssid, last_connect.pw, last_connect.auth_mode, last_connect.bssid, last_connect.channel);
                }
                resp->esp_err = err;
                my_uart_transmit_packet(UART_NUM_1, cmd->buf);

                if (err == ESP_OK) { // connect attempt was accepted by esp
                    xQueueReceive(connect_events, &connect_event, portMAX_DELAY);
                    ESP_LOGI(TAG, "Connect Event %d when waiting connection to %s", connect_event.event_code, last_connect.ssid);
                    if (connect_event.event_code == EVENT_CONNECTED) {
                        err = wifi_store_ap(cmd);
                        if (err == ESP_OK) {
                            wifi_set_last_ap(cmd->list_index);
                        }
                        *state = Connected;
                        return 1;
                    }
                }
            }
            break;
        default:
            ESP_LOGW(TAG, "unknown external connect command %d", cmd->command);
    }
    return 0; // not connected
}

// The connector's first state: Disabled, with the radio off, when wifi_start_at_boot() did not
// start it; otherwise the walk to the last AP. After a restart of the module's own (a crash, a
// watchdog, a brownout) nobody tells the Ultimate that its radio went off and on again, and
// the module's copy may be stale: the Ultimate is told first, so that one with "WiFi Enabled"
// Disabled asks for the radio off again.
ConnectState_t connector_boot_state(void)
{
    if (disabled_g) {
        return Disabled;
    }
    if (self_restart_g) {
        send_event(EVENT_RESTARTED, 0);
    }
    return LastAP;
}

void connect_thread(void *a)
{
    ConnectEvent_t connect_event;
    ConnectCommand_t connect_command;
    ConnectState_t state = connector_boot_state();
    ConnectState_t prev = state;
    int retry_delay_ms = WIFI_RETRY_MIN_MS;
    TickType_t idle_wait;
    bool store_wait;
    esp_err_t err;

    while(1) {
        // A disconnect the user asked for can arrive while the ladder is
        // already walking, and the ladder cannot notice: every state below
        // blocks on connect_events until its current attempt resolves. Testing
        // the flag only where the retry timer is armed is therefore not
        // enough -- an attempt that was already in flight goes on to succeed
        // and puts the link back up seconds after the user asked for it down.
        //
        // So check here, between states, which is the one point the ladder
        // passes through with nothing in flight. An attempt that landed in the
        // meantime has to be undone rather than prevented; it had already been
        // accepted by the time the request arrived. Disabled is left alone:
        // the radio is off, so there is nothing to undo or to retry.
        if (user_disconnected && (state != Disconnected) && (state != Disabled)) {
            if (connected_g) {
                ESP_LOGI(TAG, "Disconnect requested while reconnecting; undoing.");
                esp_wifi_disconnect();
            }
            state = Disconnected;
        }

        switch (state) {
            case LastAP:
                err = wifi_connect_to_last();
                if (err == ESP_OK) {
                    xQueueReceive(connect_events, &connect_event, portMAX_DELAY);
                    if (connect_event.event_code == EVENT_CONNECTED) {
                        state = Connected;
                    } else {
                        state = Scanning;
                    }
                } else {
                    state = Scanning;
                }
                break;
            case Scanning:
                wifi_scan(NULL);
                state = ScannedAPs;
                break;
            case ScannedAPs:
                wifi_list_aps();
                for (int i=0; i < ap_count; i++) {
                    if (xQueueReceive(connect_commands, &connect_command, 0) == pdTRUE) {
                        if (handle_connect_command(&connect_command, &state)) {
                            break;
                        }
                    }
                    err = wifi_connect_to_scanned(i);
                    if (err == ESP_OK) {
                        xQueueReceive(connect_events, &connect_event, portMAX_DELAY);
                        if (connect_event.event_code == EVENT_CONNECTED) {
                            if (last_connect.list_index >= 0) {
                                wifi_set_last_ap(last_connect.list_index);
                            }
                            state = Connected;
                            break;
                        }
                    }
                }
                // A command handled in the walk has set the state already: a Disable
                // or an Autoconnect must not be overwritten here
                if (state == ScannedAPs) {
                    state = StoredAPs;
                }
                break;

            case StoredAPs:
                for (int i=0; i < 16; i++) {
                    if (xQueueReceive(connect_commands, &connect_command, 0) == pdTRUE) {
                        if (handle_connect_command(&connect_command, &state)) {
                            break;
                        }
                    }
                    err = wifi_connect_to_stored(i);
                    if (err == ESP_OK) {
                        xQueueReceive(connect_events, &connect_event, portMAX_DELAY);
                        if (connect_event.event_code == EVENT_CONNECTED) {
                            wifi_set_last_ap(i);
                            state = Connected;
                            break;
                        }
                    }
                }
                if ((state == StoredAPs) && recovery_running()) {
                    err = wifi_connect_to_hotspot();
                    if (err == ESP_OK) {
                        xQueueReceive(connect_events, &connect_event, portMAX_DELAY);
                        if (connect_event.event_code == EVENT_CONNECTED) {
                            state = Connected;
                        }
                    }
                }
                if (state == StoredAPs) {
                    state = Disconnected;
                }
                break;
            break;
            case Disconnected:
            case Connected:
                // In this state we are just idling, so both commands can come in as well as
                // events. Although - can we really get an event? In any case, polling both is silly
                // so we just only poll when the semaphore is set. It could happen that the semaphore
                // is set and there is nothing in the queue, because the semaphore was set before and
                // we didn't take it. However, in this case we simply check two queues and are back in
                // the waiting state afterwards; no harm done.
                //
                // Connected waits indefinitely, because something else has to
                // happen first. Disconnected does not: nothing is coming unless
                // we go and ask, so the wait is bounded and a timeout means it
                // is time to try again. Disabled has its own case below and is
                // left alone -- the radio is off, so there is nothing to retry.
                if (state == Connected) {
                    retry_delay_ms = WIFI_RETRY_MIN_MS;
                }
                // A wake leaves one token, however many commands and events were
                // queued with it, and each pass below takes one of each. So the
                // connector waits only with both queues empty; otherwise a command
                // (a Disable behind an Enable that changed nothing) stays queued until
                // something else wakes it.
                // A write of the setting that failed is retried here, and the wait
                // without a bound is not taken while it is due.
                if (store_pending >= 0) {
                    store_wifi_enabled(store_pending);
                }
                idle_wait = (state == Connected) || user_disconnected ? portMAX_DELAY : pdMS_TO_TICKS(retry_delay_ms);
                store_wait = (store_pending >= 0) && (idle_wait == portMAX_DELAY);
                if (uxQueueMessagesWaiting(connect_commands) || uxQueueMessagesWaiting(connect_events)) {
                    xSemaphoreTake(connect_semaphore, 0); // the token for them, if it is there
                } else if (xSemaphoreTake(connect_semaphore,
                                          store_wait ? pdMS_TO_TICKS(WIFI_STORE_RETRY_MS) : idle_wait) == pdFALSE) {
                    if (store_wait) {
                        break; // the write is retried on the next pass
                    }
                    ESP_LOGI(TAG, "Still disconnected after %d ms; trying again.", retry_delay_ms);
                    retry_delay_ms *= 2;
                    if (retry_delay_ms > WIFI_RETRY_MAX_MS) {
                        retry_delay_ms = WIFI_RETRY_MAX_MS;
                    }
                    state = LastAP;
                    break;
                }
                if (xQueueReceive(connect_commands, &connect_command, 0) == pdTRUE) {
                    if (handle_connect_command(&connect_command, &state)) {
                        break;
                    }
                }
                if (xQueueReceive(connect_events, &connect_event, 0) == pdTRUE) {
                    if (connect_event.event_code == EVENT_CONNECTED) {
                        state = Connected;
                        break;
                    } else if (connect_event.event_code == EVENT_DISCONNECTED) {
                        state = Disconnected;
                        break;
                    }
                }
                break;

            case Disabled:
                // The only way to wake up the WiFi again is to send a connect command. A
                // write of the setting that failed is retried meanwhile.
                if (store_pending >= 0) {
                    store_wifi_enabled(store_pending);
                }
                if (xQueueReceive(connect_commands, &connect_command,
                                  (store_pending >= 0) ? pdMS_TO_TICKS(WIFI_STORE_RETRY_MS) : portMAX_DELAY) == pdTRUE) {
                    handle_connect_command(&connect_command, &state);
                }
                break;

            default:
                state = LastAP;                        
        }
        if(prev != state) {
            ESP_LOGI(TAG, "State Change '%s' -> '%s'", states[prev], states[state]);
        }
        prev = state;
    }
}

static void start_connector()
{
    connect_events = xQueueCreate(4, sizeof(ConnectEvent_t));
    connect_commands = xQueueCreate(4, sizeof(ConnectCommand_t));
    connect_semaphore = xSemaphoreCreateBinary();

    xTaskCreate(connect_thread, "Connector", 4096, NULL, tskIDLE_PRIORITY + 1, NULL);
}

static SemaphoreHandle_t uart_init_done;
static esp_err_t uart_init_result;

// esp_intr_alloc() binds the interrupt to the core it is called on. The UART ISR must not share
// core 0 with the WiFi task, so the init runs on core 1.
static void uart_init_task(void *a)
{
    uart_init_result = my_uart_init(&work_buffers, UART_NUM_1);
    xSemaphoreGive(uart_init_done);
    vTaskDelete(NULL);
}

void setup_modem()
{
	// Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK( ret );

    ESP_LOGI(TAG, IDENT_STRING);
    ESP_LOGI(TAG, "disconnect UART 1 pins...");
    ESP_ERROR_CHECK( uart_set_pin(UART_NUM_1, -1, -1, -1, -1));

    ESP_LOGI(TAG, "cmd_buffer_init...");
    // Initialize the single copy transport buffers, and attach dispatchers to each buffer
    cmd_buffer_init(&work_buffers);

    // Initialize Dispatchers and attach them to the buffers
#if MULTITHREADED
    create_dispatchers(DISPATCHER_STACK, &work_buffers);
#endif
    ESP_LOGI(TAG, "my_uart_init...");
    // Now install the driver for UART1.  We use our own buffer mechanism and interrupt routine
    uart_init_done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(uart_init_done ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(uart_init_task, "uart_init", 3072, NULL, tskIDLE_PRIORITY + 2, NULL, 1) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    xSemaphoreTake(uart_init_done, portMAX_DELAY);
    ESP_ERROR_CHECK(uart_init_result);

    // A restart that neither a power-up nor the Ultimate caused
    esp_reset_reason_t why = esp_reset_reason();
    self_restart_g = (why == ESP_RST_PANIC) || (why == ESP_RST_INT_WDT) || (why == ESP_RST_TASK_WDT) ||
                     (why == ESP_RST_WDT) || (why == ESP_RST_BROWNOUT);

    ESP_LOGI(TAG, "wifi_init...");
    wifi_init();
    radio_entropy_init();
    // The first read of the voltages, so that a later one that cannot get the ADC has
    // values to give
    uint16_t seed_voltages[7];
    if (read_adc_channels(seed_voltages) != ESP_OK) {
        ESP_LOGW(TAG, "No first read of the voltages");
    }

    ESP_LOGI(TAG, "dispatch... switching UART pins!");
    vTaskDelay(100 / portTICK_PERIOD_MS);
    ESP_ERROR_CHECK( uart_set_pin(UART_NUM_0, 0, -1, -1, -1));
    my_uart_connect_pins();
    // The connector may send an event from its first state on (EVENT_RESTARTED), so it starts
    // once the UART is on its pins; the dispatcher, which queues commands for it, after it
    ESP_LOGI(TAG, "start wifi connector...");
    start_connector();
    start_dispatch(work_buffers.receivedQueue);
}

void show_buffer_status()
{
    ESP_LOGI(TAG, "Packets in Tx Free queue: %d", uxQueueMessagesWaiting(work_buffers.freeTxQueue));
    ESP_LOGI(TAG, "Packets in Rx Free queue: %d", uxQueueMessagesWaiting(work_buffers.freeRxQueue));
    ESP_LOGI(TAG, "Packets in Tx queue: %d", uxQueueMessagesWaiting(work_buffers.transmitQueue));
    ESP_LOGI(TAG, "Packets in Received queue: %d", uxQueueMessagesWaiting(work_buffers.receivedQueue));
}
