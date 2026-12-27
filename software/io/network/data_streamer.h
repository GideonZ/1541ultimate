#ifndef DATA_STREAMER_H
#define DATA_STREAMER_H

#include "netif/etharp.h"
#include "lwip/inet.h"
#include "lwip/tcpip.h"
#include "lwip/pbuf.h"
#include <lwip/stats.h>
#include "menu.h"
#include "subsys.h"
#include "config.h"
#include "FreeRTOS.h"
#include "FreeRTOSConfig.h"
#include "task.h"
#include "timers.h"
#include "semphr.h"
#include "stream_setup.h"
#include "wifi_streamer.h"

extern "C" {
#include "arch/sys_arch.h"
}


typedef struct {
    int      stream_id;
    uint32_t source_ip;         // address of the interface when the stream started
    uint32_t dest_ip;
    int      dest_port;
    uint8_t  dest_mac[6];
    uint8_t  enable;
} stream_config_t;

// A video or audio stream through the Wi-Fi interface.
typedef struct {
    stream_config_t dest;       // enable is set while the stream runs
    int      mode;              // options of the start, STREAM_MODE_*
    uint8_t  header[42];
} wifi_stream_t;

class NetworkInterface;

class DataStreamer : public ObjectWithMenu
{
    ConfigStore *cfg;

    struct {
        Action *startVic;
        Action *stopVic;
        Action *startAud;
        Action *stopAud;
        Action *startWifiVic;
        Action *stopWifiVic;
        Action *startWifiAud;
        Action *stopWifiAud;
        Action *startDbg;
        Action *stopDbg;
    } myActions;

    uint8_t  my_mac[6];
    uint32_t my_ip;
    volatile bool palette_stream_requested;
    volatile bool wifi_palette_requested;
    TaskHandle_t palette_task_handle;
    int palette_socket[PALETTE_LINKS];
    uint32_t palette_socket_dest_ip[PALETTE_LINKS];
    int palette_socket_dest_port[PALETTE_LINKS];

    stream_config_t streams[4];
    TimerHandle_t timers[4];
    const char *debug_bus_mode; // name of the mode the debug stream started with

    wifi_stream_t wifi_streams[2];  // video, audio
    SemaphoreHandle_t wifi_lock;
    TaskHandle_t wifi_task_handle;

    static void S_timer(TimerHandle_t a);
    static void S_palette_task(void *context);
    static void S_wifi_task(void *context);
    static void S_network_changed(void);
    SubsysResultCode_e startStream(SubsysCommand *cmd);
    SubsysResultCode_e stopStream(SubsysCommand *cmd);
    SubsysResultCode_e resolveDestination(SubsysCommand *cmd, int streamID, int setting, NetworkInterface *intf,
                                          const uint32_t ip[3], bool singleHost, stream_config_t &next);
    SubsysResultCode_e startWifiStream(SubsysCommand *cmd, int streamID);
    void clearWifiStream(int streamID);
    wstr_result_t stopWifiStream(int streamID);
    void wifiTask();
    void notifyWifiTask(uint32_t events);
    static NetworkInterface *wifiInterface();

    void calculate_udp_headers(int id);
    void stopWiredStream(int streamID);
    void send_udp_packet(NetworkInterface *intf, uint32_t ip, uint16_t port);
    bool openPaletteSocket(int link);
    void closePaletteSocket(int link);
    bool sendVicPalette();
    void sendVicPaletteOn(int link, uint32_t dest_ip, int dest_port);
    void paletteTask();
    void wakePaletteTask();
public:
    DataStreamer();
    virtual ~DataStreamer();

    static SubsysResultCode_e S_startStream(SubsysCommand *cmd);
    static SubsysResultCode_e S_stopStream(SubsysCommand *cmd);

    // Fills in the running streams, in the order in which they are reported, and returns their number.
    int  runningStreams(stream_info_t list[STREAM_INFO_MAX]);

    void vicPaletteChanged();
    void videoStandardChanged();

    // from ObjectWithMenu
    void create_task_items(void);
    void update_task_items(bool writablePath);

};

extern DataStreamer *dataStreamer;

#endif
