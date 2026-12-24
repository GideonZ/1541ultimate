#include "stream_setup.h"
#include "json.h"
#include <stdio.h>
#include <string.h>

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

const char *stream_start_mode(int streamID, const char *palette, int *mode)
{
    *mode = streamID;
    if (!palette) {
        return NULL;
    }
    const bool requested = (strcmp(palette, "1") == 0);
    if ((streamID != STREAM_ID_VIDEO) || (!requested && (strcmp(palette, "0") != 0))) {
        return "Palette must be 0 or 1 and is only valid for the video stream";
    }
    if (requested) {
        *mode |= STREAM_MODE_PALETTE;
    }
    return NULL;
}

static const char *const channel_modes[] = { "auto", "stereo", "mono" };
static const int channel_mode_bits[] = { 0, STREAM_MODE_STEREO, STREAM_MODE_MONO };

int stream_sound_channels(int mode)
{
    return (mode & STREAM_MODE_MONO) ? 2 : (mode & STREAM_MODE_STEREO) ? 1 : 0;
}

int stream_wifi_sound_mode(int channels, int rate)
{
    return channel_mode_bits[channels] | (rate ? STREAM_MODE_HALF_RATE : 0);
}

void stream_popup_text(const char *text, char *out, int size)
{
    const int width = 36;
    int line = 0;   // start of the current line
    int space = -1; // last space in it
    int i = 0;
    for (; text[i] && (i < size - 1); i++) {
        out[i] = text[i];
        if (text[i] == ' ') {
            space = i;
        }
        if ((i - line >= width) && (space >= line)) {
            out[space] = '\n';
            line = space + 1;
        }
    }
    out[i] = 0;
}

const char *stream_start_wifi_mode(int streamID, const char *palette, const char *channel_mode,
                                   const char *frame_interval, const char *sample_rate, int *mode)
{
    if (streamID == STREAM_ID_DEBUG) {
        return "The debug stream is sent over Ethernet only";
    }
    const char *error = stream_start_mode(streamID, palette, mode);
    if (error) {
        return error;
    }
    const bool video = (streamID == STREAM_ID_VIDEO);
    int m = *mode | STREAM_MODE_WIFI;
    if (channel_mode) {
        if (video) {
            return "Channel_mode is only valid for the audio stream";
        }
        int c = 0;
        while ((c < 3) && (strcmp(channel_mode, channel_modes[c]) != 0)) {
            c++;
        }
        if (c == 3) {
            return "Channel_mode must be auto, stereo or mono";
        }
        m |= channel_mode_bits[c];
    }
    if (frame_interval) {
        int n;
        if (!video) {
            return "Frame_interval is only valid for the video stream";
        }
        if (!parse_interval(frame_interval, &n)) {
            return "Frame_interval must be a whole number from 1 to 255";
        }
        m |= (n << STREAM_MODE_INTERVAL_SHIFT);
    }
    if (sample_rate) {
        if (video) {
            return "Sample_rate is only valid for the audio stream";
        }
        if (strcmp(sample_rate, "24000") == 0) {
            m |= STREAM_MODE_HALF_RATE;
        } else if (strcmp(sample_rate, "48000") != 0) {
            return "Sample_rate must be 24000 or 48000";
        }
    }
    *mode = m;
    return NULL;
}

uint32_t stream_query_ip(uint32_t dest_ip, const uint32_t ip[3])
{
    return ((dest_ip & ip[1]) == (ip[0] & ip[1])) ? dest_ip : ip[2];
}

bool stream_single_host(uint32_t dest_ip, const uint32_t ip[3])
{
    if (((dest_ip & 0x000000F0) == 0x000000E0) || (dest_ip == 0xFFFFFFFF) || (dest_ip == 0)) {
        return false;
    }
    const uint32_t host_bits = ~ip[1];
    // A subnet with one host bit or none has no broadcast address.
    return !(host_bits & (host_bits - 1)) || ((dest_ip ^ ip[0]) & ip[1]) || ((dest_ip & host_bits) != host_bits);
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

static void address_text(char *text, uint32_t ip)
{
    sprintf(text, "%d.%d.%d.%d", (int)(ip & 0xFF), (int)((ip >> 8) & 0xFF), (int)((ip >> 16) & 0xFF), (int)(ip >> 24));
}

void stream_info_json(JSON_List *streams, const stream_info_t &info)
{
    static const char *const names[] = { "video", "audio", "debug" };
    const bool wifi = (info.mode & STREAM_MODE_WIFI) != 0;
    char source[16];
    char dest[24];
    address_text(source, info.source_ip);
    address_text(dest, info.dest_ip);
    sprintf(dest + strlen(dest), ":%d", info.dest_port);

    JSON_Object *obj = JSON::Obj();
    obj->add("stream", names[info.id])
        ->add("interface", wifi ? "wifi" : "ethernet")
        ->add("source_ip", source)
        ->add("ip", dest)
        ->add("stops_in_ms", info.stops_in_ms);
    // Over Ethernet the format is fixed: raw video of every frame, and 16 bit stereo at 48 kHz.
    if (info.id == STREAM_ID_VIDEO) {
        obj->add("encoding", wifi ? "context" : "raw")
            ->add("frame_interval", stream_mode_interval(info.mode))
            ->add("palette", (info.mode & STREAM_MODE_PALETTE) ? 1 : 0);
    } else if (info.id == STREAM_ID_AUDIO) {
        obj->add("encoding", wifi ? "rice" : "pcm")
            ->add("sample_rate", (wifi && (info.mode & STREAM_MODE_HALF_RATE)) ? 24000 : 48000)
            ->add("channel_mode", channel_modes[wifi ? stream_sound_channels(info.mode) : 1]);
    } else {
        obj->add("bus_mode", info.bus_mode);
    }
    streams->add(obj);
}
