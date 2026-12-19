#include "stream_setup.h"
#include <string.h>
#include <strings.h>

// Returns 1 for "ethernet", 2 for "wifi", 0 for anything else; NULL is ethernet.
static int parse_interface(const char *interface)
{
    if (!interface || (strcasecmp(interface, "ethernet") == 0)) {
        return 1;
    }
    if (strcasecmp(interface, "wifi") == 0) {
        return 2;
    }
    return 0;
}

static bool parse_interval(const char *text, int *value)
{
    int n = 0;
    if (!*text) {
        return false;
    }
    for (const char *c = text; *c; c++) {
        if ((*c < '0') || (*c > '9') || (n > 255)) {
            return false;
        }
        n = 10 * n + (*c - '0');
    }
    if ((n < 1) || (n > 255)) {
        return false;
    }
    *value = n;
    return true;
}

const char *stream_start_mode(int streamID, const char *interface, const char *palette, const char *encoding,
                              const char *interval, const char *rate, const char *coding, int *mode)
{
    int m = streamID;

    const bool paletteRequested = palette && (strcmp(palette, "1") == 0);
    if (palette && ((streamID != STREAM_ID_VIDEO) || ((strcmp(palette, "0") != 0) && !paletteRequested))) {
        return "Palette must be 0 or 1 and is only valid for the video stream";
    }
    if (paletteRequested) {
        m |= STREAM_MODE_PALETTE;
    }

    const int intf = parse_interface(interface);
    if (!intf) {
        return "Interface must be ethernet or wifi";
    }
    const bool wifi = (intf == 2);
    if (wifi && (streamID == STREAM_ID_DEBUG)) {
        return "The debug stream is sent over Ethernet only";
    }
    if (wifi) {
        m |= STREAM_MODE_WIFI;
    }

    if ((encoding || interval) && (!wifi || (streamID != STREAM_ID_VIDEO))) {
        return "Encoding and interval are only valid for a WiFi video stream";
    }
    if (encoding) {
        if (strcasecmp(encoding, "raw") == 0) {
            m |= STREAM_MODE_RAW;
        } else if (strcasecmp(encoding, "packbits") != 0) {
            return "Encoding must be raw or packbits";
        }
    }
    if (interval) {
        int n;
        if (!parse_interval(interval, &n)) {
            return "Interval must be a whole number from 1 to 255";
        }
        m |= (n << STREAM_MODE_INTERVAL_SHIFT);
    }

    if ((rate || coding) && (!wifi || (streamID != STREAM_ID_AUDIO))) {
        return "Rate and coding are only valid for a WiFi audio stream";
    }
    if (rate) {
        if (strcmp(rate, "48000") == 0) {
            m |= STREAM_MODE_FULL_RATE;
        } else if (strcmp(rate, "24000") != 0) {
            return "Rate must be 24000 or 48000";
        }
    }
    if (coding) {
        if (strcasecmp(coding, "mulaw") == 0) {
            m |= STREAM_MODE_MULAW;
        } else if (strcasecmp(coding, "pcm") != 0) {
            return "Coding must be pcm or mulaw";
        }
    }

    *mode = m;
    return NULL;
}

const char *stream_stop_mode(int streamID, const char *interface, int *mode)
{
    if (!interface) {
        *mode = streamID | STREAM_MODE_ALL_INTERFACES;
        return NULL;
    }
    const int intf = parse_interface(interface);
    if (!intf) {
        return "Interface must be ethernet or wifi";
    }
    if ((intf == 2) && (streamID == STREAM_ID_DEBUG)) {
        return "The debug stream is sent over Ethernet only";
    }
    *mode = streamID | ((intf == 2) ? STREAM_MODE_WIFI : 0);
    return NULL;
}

uint32_t stream_query_ip(uint32_t dest_ip, const uint32_t ip[3])
{
    return ((dest_ip & ip[1]) == (ip[0] & ip[1])) ? dest_ip : ip[2];
}

void stream_udp_header(uint8_t header[42], int id, const uint8_t src_mac[6], uint32_t src_ip,
                       const uint8_t dest_mac[6], uint32_t dest_ip, int dest_port)
{
    static const uint8_t base[42] = {
        0x01, 0x00, 0x5E, 0x00, 0x01, 0x40, // destination MAC
        0x00, 0x15, 0x41, 0xAA, 0xAA, 0x01, // source MAC
        0x08, 0x00, // ethernet type = IP
        // IP header (offset 14)
        0x45, 0x00,
        0x00, 0x1C, // 16, length = 28, the hardware adds the payload length
        0xBB, 0xBB, // 18, ID
        0x40, 0x00, // 20, do not fragment, no offset
        0x40, 0x11, // 22, TTL, protocol = UDP
        0x00, 0x00, // 24, checksum
        0xEF, 0x00, 0x01, 0x40, // 26, source IP
        0xC0, 0xA8, 0x01, 0x40, // 30, destination IP
        // UDP header
        0xD0, 0x00, // 34, source port (53248 = VIC)
        0x2A, 0xF8, // 36, destination port (11000)
        0x00, 0x08, // 38, length of UDP = 8 + payload length
        0x00, 0x00 }; // 40, unused checksum

    memcpy(header, base, 42);

    // source port: 53248, 54272, 6510 or 1541
    switch(id) {
    case 0:
        header[34] = 0xD0; header[35] = 0x00; break;
    case 1:
        header[34] = 0xD4; header[35] = 0x00; break;
    case 2:
        header[34] = 0x19; header[35] = 0x6E; break;
    case 3:
        header[34] = 0x06; header[35] = 0x05; break;
    }

    memcpy(header + 6, src_mac, 6);

    header[29] = (uint8_t)(src_ip >> 24);
    header[28] = (uint8_t)(src_ip >> 16);
    header[27] = (uint8_t)(src_ip >> 8);
    header[26] = (uint8_t)(src_ip >> 0);

    header[33] = (uint8_t)(dest_ip >> 24);
    header[32] = (uint8_t)(dest_ip >> 16);
    header[31] = (uint8_t)(dest_ip >> 8);
    header[30] = (uint8_t)(dest_ip >> 0);

    // destination MAC
    if ((dest_ip & 0x000000F0) == 0x000000E0) {
        header[3] = header[31] & 0x7F;
        header[4] = header[32];
        header[5] = header[33];
    } else if (dest_ip == 0xFFFFFFFF) {
        memset(header, 0xFF, 6);
    } else {
        memcpy(header, dest_mac, 6);
    }

    header[36] = (uint8_t)(dest_port >> 8);
    header[37] = (uint8_t)(dest_port & 0xFF);

    uint32_t sum = 0;
    for (int i=0; i < 10; i++) {
        uint16_t temp = ((uint16_t)header[2*i + 14]) << 8;
        temp |= header[2*i + 15];
        sum += temp;
    }
    // one's complement fix up
    while(sum & 0xFFFF0000) {
        sum = (sum >> 16) + (sum & 0xFFFF);
    }
    header[24] = 0xFF ^ (uint8_t)(sum >> 8);
    header[25] = 0xFF ^ (uint8_t)sum;
}

void palette_routes(const palette_source_t &wired, const palette_source_t &wifi, palette_route_t routes[PALETTE_LINKS])
{
    const palette_source_t *sources[PALETTE_LINKS] = { &wired, &wifi };
    for (int i = 0; i < PALETTE_LINKS; i++) {
        routes[i].send = sources[i]->requested && sources[i]->enabled;
        routes[i].dest_ip = sources[i]->dest_ip;
        routes[i].dest_port = sources[i]->dest_port;
    }
}

void wifi_stream_actions(bool link_up, uint32_t ip, bool standard_changed,
                         const wifi_stream_state_t streams[2], wifi_stream_action_t actions[2])
{
    for (int id = STREAM_ID_VIDEO; id <= STREAM_ID_AUDIO; id++) {
        actions[id] = WIFI_STREAM_KEEP;
        if (!streams[id].enabled) {
            continue;
        }
        if (!link_up || (ip != streams[id].source_ip)) {
            // The header carries the address of the interface, so it is wrong from here on.
            actions[id] = WIFI_STREAM_STOP;
        } else if (standard_changed && (id == STREAM_ID_VIDEO)) {
            // The other standard has another number of lines per frame.
            actions[id] = WIFI_STREAM_RESTART;
        }
    }
}
