#ifndef STREAM_SETUP_H
#define STREAM_SETUP_H

#include <stdint.h>

class JSON_List;

// Or'ed into SubsysCommand::mode of a stream start or stop. The stream ID is the low byte.
#define STREAM_MODE_PALETTE         0x0100  // video: runtime palette packets
#define STREAM_MODE_WIFI            0x0200  // through the Wi-Fi interface
#define STREAM_MODE_HALF_RATE       0x0400  // Wi-Fi audio: 24 kHz instead of 48 kHz
#define STREAM_MODE_STEREO          0x0800  // Wi-Fi audio: always two channels
#define STREAM_MODE_MONO            0x1000  // Wi-Fi audio: always one channel; neither bit: chosen per block
#define STREAM_MODE_INTERVAL_SHIFT  16      // Wi-Fi video: at most one frame in N, N in bits 16 to 23

static inline int stream_mode_interval(int mode)
{
    const int interval = (mode >> STREAM_MODE_INTERVAL_SHIFT) & 0xFF;
    return interval ? interval : 1;
}

#define STREAM_ID_VIDEO 0
#define STREAM_ID_AUDIO 1
#define STREAM_ID_DEBUG 2

// Checks the query options of a stream start and folds them into a mode. An option that
// was not given is NULL. Returns NULL when the options are valid, otherwise the error text.
const char *stream_start_mode(int streamID, const char *palette, int *mode);
const char *stream_start_wifi_mode(int streamID, const char *palette, const char *channel_mode,
                                   const char *frame_interval, const char *sample_rate, int *mode);

// The mode bits of the device menu's sound settings. `channels` is Auto, Stereo or Mono and
// `rate` is 48 or 24 kHz, each counted from 0.
int stream_wifi_sound_mode(int channels, int rate);
// The channels of a mode, 0 to 2 as above, which is also the order of wstr_channels_t.
int stream_sound_channels(int mode);

// The longest destination, `host:port`, that a start takes and that the settings hold.
#define STREAM_DEST_LENGTH 36

// The number of a UDP port, or 0 if the text is anything but a number from 1 to 65535.
static inline int stream_port(const char *text)
{
    int port = 0;
    for (; (*text >= '0') && (*text <= '9') && (port <= 0xFFFF); text++) {
        port = 10 * port + (*text - '0');
    }
    return (*text || (port > 0xFFFF)) ? 0 : port;
}

// Breaks a message at spaces into lines that fit a popup on the 40 column screen.
void stream_popup_text(const char *text, char *out, int size);

// The ARP target, or zero if the destination needs a gateway and none is configured.
// Inline, because the U2+ images use it without linking stream_setup.cc.
static inline uint32_t stream_query_ip(uint32_t dest_ip, const uint32_t ip[3])
{
    return ((dest_ip & ip[1]) == (ip[0] & ip[1])) ? dest_ip : ip[2];
}

// False for a multicast group, and for the broadcast address of all networks or of the
// subnet in `ip`, which holds the address, the netmask and the gateway.
bool stream_single_host(uint32_t dest_ip, const uint32_t ip[3]);

// The 42 byte Ethernet, IP and UDP header of stream `id`, with a payload length of 0. The
// hardware adds the length of each packet to both length fields and to the IP checksum.
void stream_udp_header(uint8_t header[42], int id, const uint8_t src_mac[6], uint32_t src_ip,
                       const uint8_t dest_mac[6], uint32_t dest_ip, int dest_port);

// Where the palette packet goes. Each video stream that asked for it gets it through its
// own interface, from the source port of the video, to the destination of the video.
enum { PALETTE_LINK_WIRED = 0, PALETTE_LINK_WIFI = 1, PALETTE_LINKS = 2 };

typedef struct {
    bool     requested;
    bool     enabled;
    uint32_t dest_ip;
    int      dest_port;
} palette_source_t;

typedef struct {
    bool     send;
    uint32_t dest_ip;
    int      dest_port;
} palette_route_t;

void palette_routes(const palette_source_t &wired, const palette_source_t &wifi, palette_route_t routes[PALETTE_LINKS]);

// What the running Wi-Fi streams have to do after a change of the network or of the video
// standard. Index 0 is the video stream, index 1 the audio stream.
typedef enum { WIFI_STREAM_KEEP = 0, WIFI_STREAM_STOP, WIFI_STREAM_RESTART } wifi_stream_action_t;

typedef struct {
    bool     enabled;
    uint32_t source_ip;  // address of the interface in the header of the stream
} wifi_stream_state_t;

// `link_up` and `ip` are the state of the Wi-Fi interface; without one, the link is down.
void wifi_stream_actions(bool link_up, uint32_t ip, bool standard_changed,
                         const wifi_stream_state_t streams[2], wifi_stream_action_t actions[2]);

// A running stream, as GET /v1/streams reports it.
typedef struct {
    int         id;           // STREAM_ID_*
    int         mode;         // STREAM_MODE_*
    uint32_t    source_ip;
    uint32_t    dest_ip;
    int         dest_port;
    int         stops_in_ms;  // 0 without a time limit
    const char *bus_mode;     // of the debug stream, otherwise NULL
} stream_info_t;

enum { STREAM_INFO_MAX = 5 }; // video and audio on both interfaces, and debug

void stream_info_json(JSON_List *streams, const stream_info_t &info);

#endif
