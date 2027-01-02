#include "data_streamer.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "profiler.h"
#include "u64.h"
#include "network_interface.h"
#include "socket.h"
#include "netdb.h"
#include "u64_config.h"
#include "userinterface.h"
#include "profiler.h"
#include "init_function.h"
#include "wifi_streamer.h"

extern "C" {
#include "dump_hex.h"
#include "itu.h"
}

// Events of the Wi-Fi stream task
#define WIFI_EVENT_NETWORK   0x01  // an interface changed its state or address
#define WIFI_EVENT_STANDARD  0x02  // the video standard changed

WifiStreamer *wifiStreamer = NULL;

uint16_t WifiStreamerRegisters :: milliseconds()
{
    return getMsTimer();
}

void WifiStreamerRegisters :: pause()
{
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        vTaskDelay(1);
    }
}

// Stop FPGA writes to old heap buffers before the application constructors allocate memory.
// Also called before the updater starts, which flashes the module over the same serial line.
void __attribute__((constructor(101))) stop_wifi_stream()
{
    if (getFpgaCapabilities() & CAPAB_WIFI_STREAM) {
        WifiStreamerRegisters regs((volatile uint8_t *)WIFI_STREAMER_BASE);
        WifiStreamer :: stop_hardware(&regs);
    }
}

#define CFG_STREAM_DEST0    0xD0
#define CFG_STREAM_DEST1    0xD1
#define CFG_STREAM_DEST2    0xD2
#define CFG_STREAM_DEST3    0xD3
#define CFG_STREAM_BUSMODE  0xD4
#define CFG_WIFI_DEST0      0xD5
#define CFG_WIFI_DEST1      0xD6
#define CFG_WIFI_CHANNELS   0xD7
#define CFG_WIFI_RATE       0xD8

static const char *modes[] = { "6510 Only", "VIC Only", "6510 & VIC", "1541 Only", "6510 & 1541", "6510 w/IEC", "6510 & VIC w/IEC" };
static const uint8_t modeBytes[] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x09, 0x0B, 0x00 };
// In the order that stream_wifi_sound_mode() counts them.
static const char *wifi_channels[] = { "Auto", "Stereo", "Mono" };
static const char *wifi_rates[] = { "48 kHz", "24 kHz" };

struct t_cfg_definition stream_cfg[] = {
    { CFG_STREAM_DEST0,         CFG_TYPE_STRING, "Stream VIC to",     "%s", NULL,  0, 36, (int)"239.0.1.64:11000" },
    { CFG_STREAM_DEST1,         CFG_TYPE_STRING, "Stream Audio to",   "%s", NULL,  0, 36, (int)"239.0.1.65:11001" },
    { CFG_STREAM_DEST2,         CFG_TYPE_STRING, "Stream Debug to",   "%s", NULL,  0, 36, (int)"239.0.1.66:11002" },
    { CFG_STREAM_BUSMODE,       CFG_TYPE_ENUM,   "Debug Stream Mode", "%s", modes, 0, 6,  0 },
    //    { CFG_STREAM_DEST3,         CFG_TYPE_STRING, "Stream IEC to",     "%s", NULL,  0, 36, (int)"239.0.1.67:11003" },
    { CFG_WIFI_DEST0,           CFG_TYPE_STRING, "WiFi Stream VIC to",     "%s", NULL,          0, 36, (int)"" },
    { CFG_WIFI_DEST1,           CFG_TYPE_STRING, "WiFi Stream Audio to",   "%s", NULL,          0, 36, (int)"" },
    { CFG_WIFI_CHANNELS,        CFG_TYPE_ENUM,   "WiFi Audio Channels",    "%s", wifi_channels, 0, 2,  0 },
    { CFG_WIFI_RATE,            CFG_TYPE_ENUM,   "WiFi Audio Sample Rate", "%s", wifi_rates,    0, 1,  0 },

    { CFG_TYPE_END,             CFG_TYPE_END,  "",                             "",   NULL,  0,  0, 0 } };


DataStreamer :: DataStreamer()
{
    my_ip = 0;
    palette_stream_requested = false;
    wifi_palette_requested = false;
    palette_task_handle = NULL;
    for (int link = 0; link < PALETTE_LINKS; link++) {
        palette_socket[link] = -1;
        palette_socket_dest_ip[link] = 0;
        palette_socket_dest_port[link] = 0;
    }
    memset(streams, 0, 4*sizeof(stream_config_t));
    memset(wifi_streams, 0, sizeof(wifi_streams));
    debug_bus_mode = modes[0];
    wifi_lock = NULL;
    wifi_task_handle = NULL;

    cfg = ConfigManager :: getConfigManager()->register_store(0x44617461, "Data Streams", stream_cfg, NULL);
    cfg->set_sort_order(SORT_ORDER_CFG_STREAMS);
    cfg->effectuate();

    for (int i=0; i < 4; i++) {
        timers[i] = xTimerCreate("StreamTimer", 100, pdFALSE, (void *)i, DataStreamer :: S_timer);
    }
    if (xTaskCreate(DataStreamer :: S_palette_task, "VIC Palette", configMINIMAL_STACK_SIZE,
                    this, PRIO_NETSERVICE, &palette_task_handle) != pdPASS) {
        palette_task_handle = NULL;
        puts("Could not create VIC palette stream task");
    }

    if (getFpgaCapabilities() & CAPAB_WIFI_STREAM) {
        wifiStreamer = new WifiStreamer(new WifiStreamerRegisters((volatile uint8_t *)WIFI_STREAMER_BASE));
        if (!wifiStreamer->init()) {
            puts("WiFi stream block still holds a buffer");
        }
        wifi_lock = xSemaphoreCreateMutex();
        if (!wifi_lock || xTaskCreate(DataStreamer :: S_wifi_task, "WiFi Streams", configMINIMAL_STACK_SIZE,
                        this, PRIO_NETSERVICE, &wifi_task_handle) != pdPASS) {
            wifi_task_handle = NULL;
            puts("Could not create WiFi stream task");
        }
        NetworkInterface :: state_observer = DataStreamer :: S_network_changed;
    } else {
        cfg->disable(CFG_WIFI_DEST0);
        cfg->disable(CFG_WIFI_DEST1);
        cfg->disable(CFG_WIFI_CHANNELS);
        cfg->disable(CFG_WIFI_RATE);
    }
}

// This should never be called
DataStreamer :: ~DataStreamer()
{
    for (int link = 0; link < PALETTE_LINKS; link++) {
        closePaletteSocket(link);
    }
}

DataStreamer *dataStreamer;
static void init(void *_a, void *_b)
{
    dataStreamer = new DataStreamer();
}
InitFunction datastreamer_init_func("Data Streamer", init, NULL, NULL, 70);


SubsysResultCode_e DataStreamer :: S_startStream(SubsysCommand *cmd)
{
    DataStreamer *str = (DataStreamer *)cmd->functionID;
    return str->startStream(cmd);
}

SubsysResultCode_e DataStreamer :: S_stopStream(SubsysCommand *cmd)
{
    DataStreamer *str = (DataStreamer *)cmd->functionID;
    return str->stopStream(cmd);
}

void DataStreamer :: S_timer(TimerHandle_t a)
{
    int streamID = (int)pvTimerGetTimerID(a);
    printf("S_timer %p %d\n", a, streamID);
    if ((streamID >= 0) && (streamID <= 3)) {
        dataStreamer->stopWiredStream(streamID);
    }
}

void DataStreamer :: stopWiredStream(int streamID)
{
    streams[streamID].enable = 0;
    if (streamID == STREAM_ID_VIDEO) {
        palette_stream_requested = false;
        wakePaletteTask();
    }
    calculate_udp_headers(streamID);
}

void DataStreamer :: S_palette_task(void *context)
{
    ((DataStreamer *)context)->paletteTask();
}

void DataStreamer :: S_wifi_task(void *context)
{
    ((DataStreamer *)context)->wifiTask();
}

void DataStreamer :: S_network_changed(void)
{
    if (dataStreamer) {
        dataStreamer->notifyWifiTask(WIFI_EVENT_NETWORK);
    }
}

void DataStreamer :: notifyWifiTask(uint32_t events)
{
    if (wifi_task_handle) {
        xTaskNotify(wifi_task_handle, events, eSetBits);
    }
}

void DataStreamer :: videoStandardChanged()
{
    notifyWifiTask(WIFI_EVENT_STANDARD);
}

NetworkInterface *DataStreamer :: wifiInterface()
{
    for (int i = 0; i < NetworkInterface :: getNumberOfInterfaces(); i++) {
        NetworkInterface *intf = NetworkInterface :: getInterface(i);
        if (intf && intf->is_wireless()) {
            return intf;
        }
    }
    return NULL;
}

SubsysResultCode_e DataStreamer :: startStream(SubsysCommand *cmd)
{
    if (cmd->mode & STREAM_MODE_WIFI) {
        return startWifiStream(cmd, cmd->mode & 0xFF);
    }
    if(NetworkInterface :: getNumberOfInterfaces() < 1) {
        if (cmd->user_interface) cmd->user_interface->popup("No Network Interface", BUTTON_OK);
        return SSRET_NO_NETWORK;
    }
    NetworkInterface *intf = NetworkInterface :: getInterface(0);

    if (!intf) {
        return SSRET_NO_NETWORK; // shouldn't happen
    }

    int streamID = cmd->mode & 0xFF;
    if ((streamID < 0) || (streamID > 3)) {
        if (cmd->user_interface) cmd->user_interface->popup("Invalid Stream ID", BUTTON_OK);
        return SSRET_INVALID_PARAMETER;
    }
    const bool palette = (streamID == 0) && (cmd->mode & STREAM_MODE_PALETTE);
    stream_config_t *stream = &streams[streamID];
    // Resolve into a copy. Until this start succeeds, the running stream and
    // the palette task keep the destination they have.
    stream_config_t next = *stream;

    union {
        uint32_t ipaddr32[3];
        uint8_t ipaddr[12];
    } ip;

    uint8_t source_mac[6];
    intf->getIpAddr(ip.ipaddr);
    intf->getMacAddr(source_mac);
    const uint32_t source_ip = ip.ipaddr32[0];

    // The FPGA stream generators send only through interface 0, the wired port, so WiFi cannot stand in.
    if (!(intf->is_link_up()) || (source_ip == 0)) {
        if (cmd->user_interface) cmd->user_interface->popup("No (valid) link", BUTTON_OK);
        return SSRET_NO_ETHERNET_LINK;
    }

/*
    printf("** Interface is up with valid IP. %08X (MAC: %b:%b:%b:%b:%b:%b)\n", my_ip,
            my_mac[0], my_mac[1], my_mac[2], my_mac[3], my_mac[4], my_mac[5]);
*/

    SubsysResultCode_e resolved = resolveDestination(cmd, streamID, CFG_STREAM_DEST0 + streamID, intf,
                                                     ip.ipaddr32, false, next);
    if (resolved != SSRET_OK) {
        return resolved;
    }
    // All of it resolved, so commit it in one step: the palette task reads
    // the destination, the enable and the opt-in together.
    next.source_ip = source_ip;
    next.enable = 1;
    if (timers[streamID]) {
        xTimerStop(timers[streamID], 50); // the time limit of an earlier start must not end this one
    }
    // Video and debug share hardware, so the start of one ends the other.
    const int replaced = (streamID == STREAM_ID_VIDEO) ? STREAM_ID_DEBUG : (streamID == STREAM_ID_DEBUG) ? STREAM_ID_VIDEO : -1;
    taskENTER_CRITICAL();
    my_ip = source_ip;
    memcpy(my_mac, source_mac, 6);
    *stream = next;
    if (replaced >= 0) {
        streams[replaced].enable = 0;
        palette_stream_requested = palette;
    }
    taskEXIT_CRITICAL();
    if (replaced >= 0) {
        wakePaletteTask();
        calculate_udp_headers(replaced);
    }

    // start stream!
    calculate_udp_headers(streamID);

    if (cmd->bufferSize) {
        int stopAfter = cmd->bufferSize;
        cmd->bufferSize = 0;

        // This starts the timer too. Without its time limit, the stream does not run at all.
        if (!timers[streamID] || (xTimerChangePeriod(timers[streamID], stopAfter, 50) != pdTRUE)) {
            stopWiredStream(streamID);
            return SSRET_INTERNAL_ERROR;
        }
        printf("Timer started to stop stream %d after %d ticks.\n", streamID, stopAfter);
    }

    return SSRET_OK;
}

// Fills in the destination address, port and hardware address of a stream from the
// command, resolved through `intf`, whose address, netmask and gateway are in `ip`.
SubsysResultCode_e DataStreamer :: resolveDestination(SubsysCommand *cmd, int streamID, int setting, NetworkInterface *intf,
                                                      const uint32_t ip[3], bool singleHost, stream_config_t &next)
{
    char dest_host[40] = {0};

    // Not called from the menu, and a destination name is given in the path. A WiFi start
    // from there never falls back to the saved destination.
    if ((cmd->user_interface == NULL) && (singleHost || (cmd->path.length() > 0))) {
        if (cmd->path.length() > STREAM_DEST_LENGTH) {
            return SSRET_INVALID_PARAMETER;
        }
        strncpy(dest_host, cmd->path.c_str(), 36);
    } else {
        const char *default_host = cfg->get_string(setting);
        if (default_host) {
            strncpy(dest_host, default_host, 36);
        }
        if (cmd->user_interface) {
            if ((cmd->user_interface->string_box("Send to...", dest_host, 36) < 0) || !(*dest_host)){
                return SSRET_ABORTED_BY_USER;
            }
            cfg->set_string(setting, dest_host);
            cfg->write();
        }
    }

    int len = strlen(dest_host);
    char *behind_colon = NULL;
    for(int i=0;i<len;i++) {
        if (dest_host[i] == ':') {
            behind_colon = dest_host + i + 1;
            dest_host[i] = 0;
            break;
        }
    }
    if (!*dest_host) {
        if (cmd->user_interface) cmd->user_interface->popup("No destination address.", BUTTON_OK);
        return SSRET_INVALID_PARAMETER;
    }

    int error;
    struct hostent my_host, *ret_host;
    char buffer[128];
    int result = gethostbyname_r(dest_host, &my_host, buffer, 128, &ret_host, &error);

    if (!ret_host) {
        if (cmd->user_interface) cmd->user_interface->popup("Host could not be resolved.", BUTTON_OK);
        else printf("Host '%s' could not be resolved.", dest_host);
        return SSRET_NETWORK_RESOLVE_ERROR;
    }
    uint32_t *addrs = (uint32_t *)*(ret_host->h_addr_list);

    next.dest_ip = addrs[0];

/*
    struct ip_addr vic_dest;
    vic_dest.addr = inet_addr(dest_ip);
    vic_dest_ip = vic_dest.addr;
*/

    next.dest_port = 11000 + streamID;
    if (behind_colon) {
        next.dest_port = stream_port(behind_colon);
    }
    if (!next.dest_port) {
        if (cmd->user_interface) cmd->user_interface->popup("Invalid destination port.", BUTTON_OK);
        return SSRET_INVALID_PARAMETER;
    }

    if (singleHost && !stream_single_host(next.dest_ip, ip)) {
        return SSRET_WIFI_SINGLE_HOST;
    }

    // destination mac
    if ((next.dest_ip & 0x000000F0) == 0x000000E0) {
        printf("** User requested Multicast stream\n");
    } else if (next.dest_ip == 0xFFFFFFFF) {
        printf("** User requested Broadcast stream\n");
    } else {
        const uint32_t query_ip = stream_query_ip(next.dest_ip, ip);
        if (!query_ip) {
            if (cmd->user_interface) cmd->user_interface->popup("Cannot find MAC of specified host.", BUTTON_OK);
            return SSRET_NETWORK_RESOLVE_ERROR;
        }
        bool ok = false;
        for(int i=0;i<10;i++) {
            send_udp_packet(intf, query_ip, next.dest_port);
            vTaskDelay(20);
            if (intf->peekArpTable(query_ip, next.dest_mac)) {
                ok = true;
                break;
            }
        }
        if (ok) {
            printf("** Your MAC address is %b:%b:%b:%b:%b:%b. Got ya!\n", next.dest_mac[0], next.dest_mac[1], next.dest_mac[2],
                    next.dest_mac[3], next.dest_mac[4], next.dest_mac[5]);
        } else {
            if (cmd->user_interface) cmd->user_interface->popup("Cannot find MAC of specified host.", BUTTON_OK);
            return SSRET_NETWORK_RESOLVE_ERROR;
        }
    }
    return SSRET_OK;
}

static SubsysResultCode_e wifi_stream_result(wstr_result_t result)
{
    switch (result) {
    case WSTR_OK:
        return SSRET_OK;
    case WSTR_ERR_NO_MEMORY:
        return SSRET_OUT_OF_MEMORY;
    case WSTR_ERR_BUSY:
        return SSRET_WIFI_STREAM_BUSY;
    default:
        return SSRET_INTERNAL_ERROR;
    }
}

// The menu does not show the result of an action, so a failed start has to say why.
static SubsysResultCode_e wifi_start_failed(SubsysCommand *cmd, SubsysResultCode_e result)
{
    if (cmd->user_interface) {
        char text[96];
        stream_popup_text(SubsysCommand :: error_string(result), text, sizeof(text));
        cmd->user_interface->popup(text, BUTTON_OK);
    }
    return result;
}

SubsysResultCode_e DataStreamer :: startWifiStream(SubsysCommand *cmd, int streamID)
{
    if (!wifiStreamer) {
        return wifi_start_failed(cmd, SSRET_NOT_IMPLEMENTED);
    }
    if (!wifi_task_handle) { // without the task, nothing stops the stream when the link goes down
        return wifi_start_failed(cmd, SSRET_OUT_OF_MEMORY);
    }
    if ((streamID != STREAM_ID_VIDEO) && (streamID != STREAM_ID_AUDIO)) {
        return wifi_start_failed(cmd, SSRET_INVALID_PARAMETER);
    }
    // The sound settings belong to the menu; other callers give their options in the mode.
    int mode = cmd->mode;
    if (cmd->user_interface && (streamID == STREAM_ID_AUDIO)) {
        mode |= stream_wifi_sound_mode(cfg->get_value(CFG_WIFI_CHANNELS), cfg->get_value(CFG_WIFI_RATE));
    }
    NetworkInterface *intf = wifiInterface();
    uint32_t ip[3] = { 0, 0, 0 };
    if (intf) {
        intf->getIpAddr((uint8_t *)ip);
    }
    if (!intf || !intf->is_link_up() || (ip[0] == 0)) {
        return wifi_start_failed(cmd, SSRET_NO_WIFI_LINK);
    }

    stream_config_t next;
    memset(&next, 0, sizeof(next));
    SubsysResultCode_e resolved = resolveDestination(cmd, streamID, CFG_WIFI_DEST0 + streamID, intf, ip, true, next);
    if (resolved != SSRET_OK) {
        // The other failures have shown their popup, or the user aborted.
        return (resolved == SSRET_WIFI_SINGLE_HOST) ? wifi_start_failed(cmd, resolved) : resolved;
    }
    next.source_ip = ip[0];
    next.enable = 1;

    uint8_t source_mac[6];
    intf->getMacAddr(source_mac);
    uint8_t header[WSTR_TEMPLATE_SIZE];
    stream_udp_header(header, streamID, source_mac, ip[0], next.dest_mac, next.dest_ip, next.dest_port);

    xSemaphoreTake(wifi_lock, portMAX_DELAY);
    // A template is written only while its stream is off, so a running stream stops first.
    wstr_result_t result;
    if (streamID == STREAM_ID_VIDEO) {
        result = wifiStreamer->start_video(header, stream_mode_interval(mode));
    } else {
        result = stopWifiStream(streamID);
        if (result == WSTR_OK) {
            result = wifiStreamer->start_audio(header, (wstr_channels_t)stream_sound_channels(mode), (mode & STREAM_MODE_HALF_RATE) != 0);
        }
    }
    if (result == WSTR_OK) {
        wifi_stream_t *stream = &wifi_streams[streamID];
        taskENTER_CRITICAL();
        stream->dest = next;
        stream->mode = mode;
        memcpy(stream->header, header, WSTR_TEMPLATE_SIZE);
        if (streamID == STREAM_ID_VIDEO) {
            wifi_palette_requested = (mode & STREAM_MODE_PALETTE) != 0;
        }
        taskEXIT_CRITICAL();
    } else if (streamID == STREAM_ID_VIDEO) {
        clearWifiStream(streamID);
    }
    xSemaphoreGive(wifi_lock);
    // The link or the address may have changed while the destination was resolved.
    notifyWifiTask(WIFI_EVENT_NETWORK);
    if (streamID == STREAM_ID_VIDEO && result == WSTR_OK) {
        wakePaletteTask();
    }
    const SubsysResultCode_e outcome = wifi_stream_result(result);
    return (outcome == SSRET_OK) ? outcome : wifi_start_failed(cmd, outcome);
}

// Called with wifi_lock taken.
void DataStreamer :: clearWifiStream(int streamID)
{
    taskENTER_CRITICAL();
    wifi_streams[streamID].dest.enable = 0;
    if (streamID == STREAM_ID_VIDEO) {
        wifi_palette_requested = false;
    }
    taskEXIT_CRITICAL();
    if (streamID == STREAM_ID_VIDEO) {
        wakePaletteTask();
    }
}

wstr_result_t DataStreamer :: stopWifiStream(int streamID)
{
    clearWifiStream(streamID);
    return (streamID == STREAM_ID_VIDEO) ? wifiStreamer->stop_video() : wifiStreamer->stop_audio();
}

int DataStreamer :: runningStreams(stream_info_t list[STREAM_INFO_MAX])
{
    int count = 0;
    taskENTER_CRITICAL();
    const TickType_t now = xTaskGetTickCount();
    for (int id = STREAM_ID_VIDEO; id <= STREAM_ID_DEBUG; id++) {
        const stream_config_t *wired = &streams[id];
        if (wired->enable) {
            const bool palette = (id == STREAM_ID_VIDEO) && palette_stream_requested;
            int left = 0;
            if (timers[id] && xTimerIsTimerActive(timers[id])) {
                left = (int)(xTimerGetExpiryTime(timers[id]) - now) * portTICK_PERIOD_MS;
                if (left < 1) { // due, and the timer task has not run yet
                    left = 1;
                }
            }
            const stream_info_t info = { id, palette ? STREAM_MODE_PALETTE : 0, wired->source_ip, wired->dest_ip,
                                         wired->dest_port, left, (id == STREAM_ID_DEBUG) ? debug_bus_mode : NULL };
            list[count++] = info;
        }
        if ((id <= STREAM_ID_AUDIO) && wifi_streams[id].dest.enable) {
            const wifi_stream_t *wifi = &wifi_streams[id];
            const stream_info_t info = { id, wifi->mode, wifi->dest.source_ip, wifi->dest.dest_ip,
                                         wifi->dest.dest_port, 0, NULL };
            list[count++] = info;
        }
    }
    taskEXIT_CRITICAL();
    return count;
}

void DataStreamer :: wifiTask()
{
    while (true) {
        uint32_t events = 0;
        xTaskNotifyWait(0, 0xFFFFFFFF, &events, portMAX_DELAY);

        xSemaphoreTake(wifi_lock, portMAX_DELAY);
        NetworkInterface *intf = wifiInterface();
        uint32_t ip[3] = { 0, 0, 0 };
        if (intf) {
            intf->getIpAddr((uint8_t *)ip);
        }
        wifi_stream_state_t states[2];
        wifi_stream_action_t actions[2];
        for (int id = STREAM_ID_VIDEO; id <= STREAM_ID_AUDIO; id++) {
            states[id].enabled = (wifi_streams[id].dest.enable != 0);
            states[id].source_ip = wifi_streams[id].dest.source_ip;
        }
        wifi_stream_actions(intf && intf->is_link_up(), ip[0], (events & WIFI_EVENT_STANDARD) != 0, states, actions);
        for (int id = STREAM_ID_VIDEO; id <= STREAM_ID_AUDIO; id++) {
            if (actions[id] == WIFI_STREAM_STOP) {
                printf("WiFi link down or address changed: WiFi stream %d stopped\n", id);
                stopWifiStream(id);
            }
        }
        if (actions[STREAM_ID_VIDEO] == WIFI_STREAM_RESTART) {
            const wifi_stream_t *video = &wifi_streams[STREAM_ID_VIDEO];
            wstr_result_t result = wifiStreamer->start_video(video->header, stream_mode_interval(video->mode));
            if (result != WSTR_OK) {
                printf("WiFi video stream could not restart after a change of the video standard (%d)\n", (int)result);
                clearWifiStream(STREAM_ID_VIDEO);
            }
        }
        xSemaphoreGive(wifi_lock);
    }
}

SubsysResultCode_e DataStreamer :: stopStream(SubsysCommand *cmd)
{
    int streamID = cmd->mode & 0xFF;
    if ((streamID < 0) || (streamID > 3)) {
        return SSRET_INVALID_PARAMETER;
    }
    if (!(cmd->mode & STREAM_MODE_WIFI)) {
        stopWiredStream(streamID);
        return SSRET_OK;
    }
    if (streamID > STREAM_ID_AUDIO) {
        return SSRET_INVALID_PARAMETER;
    }
    if (!wifiStreamer) {
        return SSRET_NOT_IMPLEMENTED;
    }
    // A stop answers once the stream bit is clear. A buffer the hardware still holds after
    // the time limit stays allocated until the hardware lets go of it.
    if (wifi_lock) {
        xSemaphoreTake(wifi_lock, portMAX_DELAY);
        stopWifiStream(streamID);
        xSemaphoreGive(wifi_lock);
    }
    return SSRET_OK;
}

void DataStreamer :: create_task_items()
{
    TaskCategory *cat = TasksCollection :: getCategory("Streams", 80);
    TaskCategory *dev = TasksCollection :: getCategory("Developer", 999);

    myActions.startVic = new Action("  VIC Stream", DataStreamer :: S_startStream, (int)this, 0);
    myActions.stopVic  = new Action("\023 VIC Stream", DataStreamer :: S_stopStream, (int)this, 0);
    myActions.startAud = new Action("  Audio Stream", DataStreamer :: S_startStream, (int)this, 1);
    myActions.stopAud  = new Action("\023 Audio Stream", DataStreamer :: S_stopStream, (int)this, 1);
    myActions.startWifiVic = new Action("  VIC Stream (WiFi)", DataStreamer :: S_startStream, (int)this, STREAM_ID_VIDEO | STREAM_MODE_WIFI);
    myActions.stopWifiVic  = new Action("\023 VIC Stream (WiFi)", DataStreamer :: S_stopStream, (int)this, STREAM_ID_VIDEO | STREAM_MODE_WIFI);
    myActions.startWifiAud = new Action("  Audio Stream (WiFi)", DataStreamer :: S_startStream, (int)this, STREAM_ID_AUDIO | STREAM_MODE_WIFI);
    myActions.stopWifiAud  = new Action("\023 Audio Stream (WiFi)", DataStreamer :: S_stopStream, (int)this, STREAM_ID_AUDIO | STREAM_MODE_WIFI);
    myActions.startDbg = new Action("  Debug Stream", DataStreamer :: S_startStream, (int)this, 2);
    myActions.stopDbg  = new Action("\023 Debug Stream", DataStreamer :: S_stopStream, (int)this, 2);

    cat->append(myActions.startVic);
    cat->append(myActions.stopVic);
    cat->append(myActions.startAud);
    cat->append(myActions.stopAud);
    cat->append(myActions.startWifiVic);
    cat->append(myActions.stopWifiVic);
    cat->append(myActions.startWifiAud);
    cat->append(myActions.stopWifiAud);
    dev->append(myActions.startDbg);
    dev->append(myActions.stopDbg);
}

void DataStreamer :: update_task_items(bool writablePath)
{
    myActions.startVic->setHidden(streams[0].enable != 0);
    myActions.stopVic->setHidden(streams[0].enable == 0);
    myActions.startAud->setHidden(streams[1].enable != 0);
    myActions.stopAud->setHidden(streams[1].enable == 0);
    const bool wifiVic = (wifi_streams[STREAM_ID_VIDEO].dest.enable != 0);
    const bool wifiAud = (wifi_streams[STREAM_ID_AUDIO].dest.enable != 0);
    myActions.startWifiVic->setHidden(!wifiStreamer || wifiVic);
    myActions.stopWifiVic->setHidden(!wifiStreamer || !wifiVic);
    myActions.startWifiAud->setHidden(!wifiStreamer || wifiAud);
    myActions.stopWifiAud->setHidden(!wifiStreamer || !wifiAud);
    myActions.startDbg->setHidden(streams[2].enable != 0);
    myActions.stopDbg->setHidden(streams[2].enable == 0);
}

void DataStreamer :: send_udp_packet(NetworkInterface *intf, uint32_t ip, uint16_t port)
{
    int sockfd;
    struct sockaddr_in server;

    sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0)
    {
        printf("Error opening socket to send UDP packet\n");
        return;
    }

    // The query leaves through the interface of the stream, regardless of lwIP's default
    // route, so that the address lands in the ARP table of that interface.
    if (!intf->bindSocket(sockfd)) {
        printf("Error binding stream socket to its interface\n");
        lwip_close(sockfd);
        return;
    }

    memset((char*)&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_addr.s_addr = ip;
    server.sin_port = htons(port);

    uint8_t buffer[2] = { 0, 0 };
    printf("Send UDP data...\n");
    if (sendto(sockfd, buffer, 2, 0, (const struct sockaddr*)&server, sizeof(server)) < 0) {
        printf("Error in sendto()\n");
    }
    // close the socket again
    lwip_close(sockfd);
}

bool DataStreamer :: openPaletteSocket(int link)
{
    NetworkInterface *intf = (link == PALETTE_LINK_WIFI) ? wifiInterface() : NetworkInterface :: getInterface(0);
    if (!intf) {
        return false;
    }
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        return false;
    }
    // Leave through the interface of the VIC stream, from its source port, so
    // palette and video arrive from one address and port. Left to itself, lwIP
    // would route unicast over whichever interface it prefers. Both links bind
    // the same port, each on its own interface, which lwIP allows only with
    // SO_REUSEADDR on both.
    struct ifreq iface;
    memset(&iface, 0, sizeof(iface));
    intf->getNetifName(iface.ifr_name, sizeof(iface.ifr_name));
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port = htons(53248);
    const int reuse = 1;
    if ((setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE, &iface, sizeof(iface)) < 0) ||
        (setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) ||
        (bind(sock, (const struct sockaddr *)&local, sizeof(local)) < 0)) {
        lwip_close(sock);
        return false;
    }
    palette_socket[link] = sock;
    palette_socket_dest_ip[link] = 0;
    palette_socket_dest_port[link] = 0;
    return true;
}

void DataStreamer :: closePaletteSocket(int link)
{
    if (palette_socket[link] >= 0) {
        lwip_close(palette_socket[link]);
        palette_socket[link] = -1;
    }
}

// Returns whether a send was attempted, so that failed attempts are paced too.
bool DataStreamer :: sendVicPalette()
{
    palette_source_t wired, wifi;
    taskENTER_CRITICAL();
    wired.requested = palette_stream_requested;
    wired.enabled = streams[0].enable;
    wired.dest_ip = streams[0].dest_ip;
    wired.dest_port = streams[0].dest_port;
    wifi.requested = wifi_palette_requested;
    wifi.enabled = wifi_streams[STREAM_ID_VIDEO].dest.enable;
    wifi.dest_ip = wifi_streams[STREAM_ID_VIDEO].dest.dest_ip;
    wifi.dest_port = wifi_streams[STREAM_ID_VIDEO].dest.dest_port;
    taskEXIT_CRITICAL();

    palette_route_t routes[PALETTE_LINKS];
    palette_routes(wired, wifi, routes);

    bool attempted = false;
    for (int link = 0; link < PALETTE_LINKS; link++) {
        if (!routes[link].send) {
            closePaletteSocket(link);
            continue;
        }
        attempted = true;
        sendVicPaletteOn(link, routes[link].dest_ip, routes[link].dest_port);
    }
    return attempted;
}

void DataStreamer :: sendVicPaletteOn(int link, uint32_t dest_ip, int dest_port)
{
    if ((palette_socket[link] < 0) && !openPaletteSocket(link)) {
        return;
    }
    const int sock = palette_socket[link];
    // Connected, so lwIP accepts datagrams only from the destination, and
    // drained below, so not even those can pin its few netbufs.
    if ((palette_socket_dest_ip[link] != dest_ip) || (palette_socket_dest_port[link] != dest_port)) {
        struct sockaddr_in destination;
        memset(&destination, 0, sizeof(destination));
        destination.sin_family = AF_INET;
        destination.sin_addr.s_addr = dest_ip;
        destination.sin_port = htons(dest_port);
        if (connect(sock, (const struct sockaddr *)&destination, sizeof(destination)) < 0) {
            closePaletteSocket(link);
            return;
        }
        palette_socket_dest_ip[link] = dest_ip;
        palette_socket_dest_port[link] = dest_port;
    }

    uint8_t packet[60] = { 0 };
    uint8_t rgb[16][3];
    const uint16_t generation = U64Config::get_shown_palette_rgb(rgb);
    packet[0] = (uint8_t)generation;
    packet[1] = (uint8_t)(generation >> 8);
    packet[4] = 239;  // reserved line number
    packet[6] = 0x80; // 384 pixels per line, little endian
    packet[7] = 0x01;
    packet[8] = 1;    // one palette
    packet[9] = 4;    // four bits per VIC color index
    packet[10] = 1;   // palette packet type indicator
    memcpy(packet + 12, rgb, sizeof(rgb));

    // A failed send leaves nothing behind on a UDP socket; the next wake
    // simply tries again.
    send(sock, packet, sizeof(packet), 0);

    uint8_t discard[16];
    while (recv(sock, discard, sizeof(discard), MSG_DONTWAIT) > 0)
        ;
}

void DataStreamer :: wakePaletteTask()
{
    if (palette_task_handle) {
        xTaskNotifyGive(palette_task_handle);
    }
}

void DataStreamer :: vicPaletteChanged()
{
    if (palette_stream_requested || wifi_palette_requested) {
        wakePaletteTask();
    }
}

void DataStreamer :: paletteTask()
{
    const TickType_t repeat_ticks = pdMS_TO_TICKS(1000);
    // A send happens partway through a tick, so counting whole ticks takes one
    // more than 20 ms to keep two packets out of one PAL or NTSC frame.
    const TickType_t minimum_ticks = pdMS_TO_TICKS(20) + 1;
    TickType_t last_send = 0;
    bool sent = false;

    while (true) {
        // Notifications latch: a start between this read and the wait still
        // ends the wait at once.
        const TickType_t wait = (palette_stream_requested || wifi_palette_requested) ? repeat_ticks : portMAX_DELAY;
        const uint32_t notified = ulTaskNotifyTake(pdTRUE, wait);
        if (notified && sent) {
            const TickType_t elapsed = xTaskGetTickCount() - last_send;
            if (elapsed < minimum_ticks) {
                vTaskDelay(minimum_ticks - elapsed);
            }
        }
        if (sendVicPalette()) {
            last_send = xTaskGetTickCount();
            sent = true;
        }
    }
}


void DataStreamer :: calculate_udp_headers(int id)
{
    uint8_t header[42];

    if ((id < 0) || (id >> 3)) {
        return;
    }
    volatile uint8_t *hardware = (volatile uint8_t *)U64_UDP_BASE + 64 * id;
    const uint8_t mode = (id == STREAM_ID_DEBUG) ? cfg->get_value(CFG_STREAM_BUSMODE) : 0;

    // REST, menu, DMA service and timers start and stop the same stream. In one step, the
    // hardware always gets the destination and the state that were set last.
    taskENTER_CRITICAL();
    const stream_config_t stream = streams[id];
    if ((my_ip == 0) || (stream.enable == 0)) {
        U64_ETHSTREAM_ENA &= ~(1 << id); // disable
        taskEXIT_CRITICAL();
        return;
    }
    stream_udp_header(header, id, my_mac, my_ip, stream.dest_mac, stream.dest_ip, stream.dest_port);
    for (int i = 0; i < 42; i++) {
        hardware[i] = header[i];
    }
    if (id == STREAM_ID_DEBUG) {
        U64_ETHSTREAM_ENA &= 0x0F;
        U64_ETHSTREAM_ENA |= (modeBytes[mode & 7] << 4);
        debug_bus_mode = (mode < 7) ? modes[mode] : modes[0];
    }
    U64_ETHSTREAM_ENA |= (1 << id);
    taskEXIT_CRITICAL();

    printf("__Calculate UDP Headers__\nID = %d, IP = %08x, Dest = %08x:%d\n", id, my_ip, stream.dest_ip, stream.dest_port);
    dump_hex_relative(header, 42);
}
