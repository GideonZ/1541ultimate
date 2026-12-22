/*
 * wifi.h
 *
 *  Created on: Sep 2, 2018
 *      Author: gideon
 */

#ifndef WIFI_H_
#define WIFI_H_

#include "dma_uart.h"
#include "esp32.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "browsable.h"
#include "size_str.h"
//#include "network_esp32.h"
#include "wifi_cmd.h"
#include "timers.h"
#include "operation_cancellation.h"
#if U64 == 2
class ProviderManagerUart;
namespace provider_session { struct Identity; }
#endif
#include "wifi_switch.h"

// This class provides an interface to the WiFi module, to manage and program it
typedef enum {
    eWifi_Off,
    eWifi_Download,
    eWifi_NotDetected,
    eWifi_ModuleDetected,
    eWifi_AppDetected,
    eWifi_Scanning,
    eWifi_NotConnected,
    eWifi_Connected,
    eWifi_Disabled,
} WifiState_t;

class NetworkLWIP_WiFi;

// How long an event of the user waits for the radio to come on (WiFi :: sendEventWhenEnabled):
// longer than the module takes to start its radio and report it
#define WIFI_WHEN_ENABLED_MS 10000

class WiFi : public Esp32Application
{
    TaskHandle_t runModeTask;
    command_buf_context_t *packets;
    DmaUART *uart;
    NetworkLWIP_WiFi *netstack;
    static void PollProvider(TimerHandle_t timer);
    void InvalidateProvider();

    WifiState_t state;
    WifiState_t state_before_scan; // the state a scan of the AP list returns to
    volatile bool pick_cancelled;  // the user turned the radio off: a pick under way is not reported (RadioOff sets it, the task takes it)
    uint8_t event_when_enabled;    // an event of the user to send once the radio is on again (0: none)
    volatile uint32_t event_when_enabled_by; // and until when, in ticks
    // The connects from the AP list (connect_ap) and the module's answers to them, for the
    // task: written by the user interface, read by the task (WiFi :: ConnectAnswered)
    volatile uint8_t connect_attempt;  // the number of the last attempt
    volatile uint8_t connect_answered; // the attempt the module answered last
    volatile int connect_answer;       // its answer (esp_err: 0 accepted)
    volatile uint32_t connect_answer_at; // when it came, in ticks
    char    last_ap[32];
    char    moduleName[34];
    char    moduleType[24];
    uint8_t my_mac[6];
    uint32_t my_ip;
    uint32_t my_gateway;
    uint32_t my_netmask;
    wifi_switch_t radio_switch;
    volatile bool radio_setting_due; // "WiFi Enabled" is to be applied by the task (RadioOn, RadioOff)
    int8_t radio_setting_applied;    // the setting the task applied last: 1, 0, or -1 for none yet

    bool RequestEcho(void);
    void RxPacket(command_buf_t *);

    static void RunModeTaskStart(void *context);
    void RunModeThread();
    void RefreshRoot();
    void RefreshAPs();
public:
    WiFi();
    static void Init(void *obj, void *param);

    BaseType_t doRequestEcho(void);

    WifiState_t getState(void) { return state; }
    // A radio off is asked for and not confirmed yet (wifi_switch.h)
    bool RadioOffAwaited(void) { return radio_switch.awaiting_off; }
    // Whether "WiFi Enabled" as on differs from what the WiFi task applied last
    bool RadioSettingChanged(bool on) { return radio_setting_applied != (on ? 1 : 0); }
    const char *getLastAP(void) { return (state == eWifi_Connected) ? last_ap : "-"; }
    const char *getModuleName(void) { return moduleName; }
    const char *getModuleType(void) { return moduleType; }
    void  getMacAddr(uint8_t *target) { memcpy(target, my_mac, 6); }
    char *getIpAddrString(char *buf, int max) { sprintf(buf, "%d.%d.%d.%d", (my_ip >> 0) & 0xff, (my_ip >> 8) & 0xff, (my_ip >> 16) & 0xff, (my_ip >> 24) & 0xff); return buf; }

    bool sendEvent(uint8_t code);
    // After the radio is on again, within WIFI_WHEN_ENABLED_MS of the Enable that goes out
    // for it (WhenEnabledFromNow, as the Enable is sent; the user may take long to say Yes)
    void sendEventWhenEnabled(uint8_t code) { event_when_enabled = code; }
    void WhenEnabledFromNow(void) { event_when_enabled_by = xTaskGetTickCount() + pdMS_TO_TICKS(WIFI_WHEN_ENABLED_MS); }
    uint8_t ConnectStart(void);
    bool sendConnectPending(const char *ssid, uint8_t attempt);
    void ConnectAnswered(uint8_t attempt, int answer);
    void freeBuffer(command_buf_t *buf);
    int  getAccessPointItems(Browsable *parent, IndexedList<Browsable *> &list);

    // Debug
    void PrintUartStatus() { uart->PrintStatus(); }
    // User Interface functions
    void Disable(void);
    void Enable(void);
    void RadioOn(void);
    void RadioOff(void);

    // From Esp32Application
    void Init(DmaUART *uart, command_buf_context_t *packets);
    void Start();
    void Terminate();

    // Liveness only. A TLS provider still needs separate security/capability
    // and cleanup qualification before it may admit a connection.
    // The provider's state is not in this object (wifi_provider_link.h).
    bool provider_identified() const;
    OperationCancellation provider_lifetime() const;
    bool ReceiveProviderIdentity(command_buf_t *buf);
    bool ReceiveProviderControl(command_buf_t *buf);
#if U64 == 2
    bool BindProviderManager(ProviderManagerUart&); // Static lifetime; qualified source required.
    bool ProviderTransportReady(); // Application detection and initial RPCs finished.
    bool ProviderSnapshot(provider_session::Identity&, OperationCancellation&);
#endif
    static void ProviderLinkLoss(); // ISR or interrupts masked; signal only.
};

// The provider link must not add alignment to this object: wifi.cc and network_esp32.cc
// may lay it out under different #pragma pack, and a 64-bit member then moves the members
// behind it (see wifi_provider_link.h). With no member needing more than a pointer's
// alignment, every translation unit sees the same layout.
static_assert(alignof(WiFi) <= alignof(void *), "WiFi must not hold a member that pack(4) can lay out differently");

err_t wifi_tx_packet(void *driver, void *buffer, int length);
void wifi_tx_wake_init(DmaUART *uart); // the TX-done wake of wifi_tx_packet, see wifi.cc
void wifi_free(void *driver, void *buffer);

extern WiFi wifi;

class BrowsableWifiAP : public Browsable
{
    Browsable *parent;
    char ssid[32];
    int8_t dbm;
    uint8_t auth;
    uint8_t bssid[6];
    uint8_t channel;
public:
    BrowsableWifiAP(Browsable *parent, char *ssid, int8_t dbm, uint8_t auth, const uint8_t *bssid, uint8_t channel) {
        this->parent = parent;
        strncpy(this->ssid, ssid, 32);
        this->dbm = dbm;
        this->auth = auth;
        memcpy(this->bssid, bssid, 6);
        this->channel = channel;
    }

    void getDisplayString(char *buffer, int width, UserInterface *ui) {
        sprintf(buffer, "%#s%5d", 31, ssid, dbm);
    }

    void fetch_context_items(IndexedList<Action *>&items);
	IndexedList<Browsable *> *getSubItems(int &error) { error = -1; return &children; }
    static SubsysResultCode_e connect_ap(SubsysCommand *cmd);
};

#endif /* WIFI_H_ */
