// io/network/stream_setup.cc: the header template, the options of a stream start and stop,
// and where the palette packet goes.
#include "host_test/host_test.h"
#include "stream_setup.h"

#include <string.h>
#include <string>

// An independent copy of the header construction of the wired streams, so that a change of the
// shared builder that alters a wired byte fails here.
static void wired_reference(uint8_t header[42], int id, const uint8_t my_mac[6], uint32_t my_ip,
                            const uint8_t dest_mac[6], uint32_t dest_ip, int dest_port)
{
    uint8_t h[42] = { 0x01, 0x00, 0x5E, 0x00, 0x01, 0x40, 0x00, 0x15, 0x41, 0xAA, 0xAA, 0x01, 0x08, 0x00,
                      0x45, 0x00, 0x00, 0x1C, 0xBB, 0xBB, 0x40, 0x00, 0x40, 0x11, 0x00, 0x00,
                      0xEF, 0x00, 0x01, 0x40, 0xC0, 0xA8, 0x01, 0x40,
                      0xD0, 0x00, 0x2A, 0xF8, 0x00, 0x08, 0x00, 0x00 };
    switch(id) {
    case 0: h[34] = 0xD0; h[35] = 0x00; break;
    case 1: h[34] = 0xD4; h[35] = 0x00; break;
    case 2: h[34] = 0x19; h[35] = 0x6E; break;
    case 3: h[34] = 0x06; h[35] = 0x05; break;
    }
    memcpy(h+6, my_mac, 6);
    h[29] = (uint8_t)(my_ip >> 24); h[28] = (uint8_t)(my_ip >> 16);
    h[27] = (uint8_t)(my_ip >> 8);  h[26] = (uint8_t)(my_ip >> 0);
    h[33] = (uint8_t)(dest_ip >> 24); h[32] = (uint8_t)(dest_ip >> 16);
    h[31] = (uint8_t)(dest_ip >> 8);  h[30] = (uint8_t)(dest_ip >> 0);
    if ((dest_ip & 0x000000F0) == 0x000000E0) {
        h[3] = h[31] & 0x7F; h[4] = h[32]; h[5] = h[33];
    } else if(dest_ip == 0xFFFFFFFF) {
        memset(h, 0xFF, 6);
    } else {
        memcpy(h, dest_mac, 6);
    }
    h[36] = (uint8_t)(dest_port >> 8);
    h[37] = (uint8_t)(dest_port & 0xFF);
    uint32_t sum = 0;
    for (int i=0; i < 10; i++) {
        uint16_t temp = ((uint16_t)h[2*i + 14]) << 8;
        temp |= h[2*i + 15];
        sum += temp;
    }
    while(sum & 0xFFFF0000) {
        sum = (sum >> 16) + (sum & 0xFFFF);
    }
    h[24] = 0xFF ^ (uint8_t)(sum >> 8);
    h[25] = 0xFF ^ (uint8_t)sum;
    memcpy(header, h, 42);
}

// lwIP keeps addresses in network order, so 192.168.1.20 is 0x1401A8C0 on a little-endian CPU.
static uint32_t ipv4(int a, int b, int c, int d)
{
    return (uint32_t)a | ((uint32_t)b << 8) | ((uint32_t)c << 16) | ((uint32_t)d << 24);
}

static const uint8_t wired_mac[6] = { 0x00, 0x15, 0x41, 0x12, 0x34, 0x56 };
static const uint8_t wifi_mac[6]  = { 0x24, 0x0A, 0xC4, 0x65, 0x43, 0x21 };
static const uint8_t host_mac[6]  = { 0x3C, 0x7C, 0x3F, 0x01, 0x02, 0x03 };

static std::string hex(const uint8_t *b, int n)
{
    std::string s;
    char t[4];
    for (int i = 0; i < n; i++) {
        snprintf(t, sizeof(t), "%02X ", b[i]);
        s += t;
    }
    return s;
}

TEST(StreamUdpHeaderTest, WiredBytesEqualReference)
{
    const uint32_t dests[] = { ipv4(192, 168, 1, 20), ipv4(239, 0, 1, 64), ipv4(239, 255, 200, 1),
                               0xFFFFFFFF, ipv4(10, 0, 0, 7) };
    const int ports[] = { 11000, 11001, 1, 65535 };
    const uint32_t sources[] = { ipv4(192, 168, 1, 10), ipv4(10, 255, 255, 254) };
    for (int id = 0; id < 4; id++) {
        for (uint32_t dest : dests) {
            for (int port : ports) {
                for (uint32_t src : sources) {
                    uint8_t expected[42], actual[42];
                    wired_reference(expected, id, wired_mac, src, host_mac, dest, port);
                    stream_udp_header(actual, id, wired_mac, src, host_mac, dest, port);
                    EXPECT_EQ(hex(expected, 42), hex(actual, 42));
                }
            }
        }
    }
}

static uint32_t ip_header_sum(const uint8_t *h)
{
    uint32_t sum = 0;
    for (int i = 0; i < 10; i++) {
        sum += (h[14 + 2 * i] << 8) | h[15 + 2 * i];
    }
    while (sum >> 16) {
        sum = (sum >> 16) + (sum & 0xFFFF);
    }
    return sum;
}

TEST(StreamUdpHeaderTest, WifiTemplateDiffersOnlyInInterfaceAddresses)
{
    const uint32_t dest = ipv4(192, 168, 1, 20);
    const uint32_t wired_ip = ipv4(192, 168, 1, 10);
    const uint32_t wifi_ip = ipv4(192, 168, 1, 81);
    for (int id = 0; id < 2; id++) {
        uint8_t wired[42], wifi[42];
        wired_reference(wired, id, wired_mac, wired_ip, host_mac, dest, 11000 + id);
        stream_udp_header(wifi, id, wifi_mac, wifi_ip, host_mac, dest, 11000 + id);
        for (int i = 0; i < 42; i++) {
            const bool interface_byte = (i >= 6 && i < 12) || (i >= 26 && i < 30) || (i == 24) || (i == 25);
            if (!interface_byte) {
                EXPECT_EQ((int)wired[i], (int)wifi[i]);
            }
        }
        EXPECT_EQ(hex(wifi_mac, 6), hex(wifi + 6, 6));
        EXPECT_EQ(hex((const uint8_t *)&wifi_ip, 4), hex(wifi + 26, 4));
        EXPECT_EQ(0xFFFFu, ip_header_sum(wifi));
        EXPECT_EQ(0xFFFFu, ip_header_sum(wired));
        // Lengths without payload: the hardware adds the length of each packet.
        EXPECT_EQ(0x1C, (wifi[16] << 8) | wifi[17]);
        EXPECT_EQ(0x08, (wifi[38] << 8) | wifi[39]);
    }
}

TEST(StreamSetup, QueryAddress)
{
    const uint32_t local = ipv4(192, 168, 1, 20);
    const uint32_t external = ipv4(10, 0, 0, 7);
    uint32_t ip[3] = { ipv4(192, 168, 1, 10), ipv4(255, 255, 255, 0), ipv4(192, 168, 1, 1) };
    EXPECT_EQ(local, stream_query_ip(local, ip));
    EXPECT_EQ(ip[2], stream_query_ip(external, ip));
    ip[2] = 0;
    EXPECT_EQ(local, stream_query_ip(local, ip));
    EXPECT_EQ(0u, stream_query_ip(external, ip));
}

static int start_mode(int id, const char *intf, const char *palette, const char *encoding, const char *interval,
                      const char *rate, std::string *error)
{
    int mode = -1;
    const char *e = stream_start_mode(id, intf, palette, encoding, interval, rate, &mode);
    *error = e ? e : "";
    return e ? -1 : mode;
}

TEST(StreamOptionsTest, WiredStartWithoutNewOptionsIsUnchanged)
{
    std::string e;
    EXPECT_EQ(0, start_mode(0, NULL, NULL, NULL, NULL, NULL, &e));
    EXPECT_EQ(1, start_mode(1, NULL, NULL, NULL, NULL, NULL, &e));
    EXPECT_EQ(2, start_mode(2, NULL, NULL, NULL, NULL, NULL, &e));
    EXPECT_EQ(STREAM_MODE_PALETTE, start_mode(0, NULL, "1", NULL, NULL, NULL, &e));
    EXPECT_EQ(0, start_mode(0, NULL, "0", NULL, NULL, NULL, &e));
    EXPECT_EQ(0, start_mode(0, "ethernet", NULL, NULL, NULL, NULL, &e));
    const char *palette_error = "Palette must be 0 or 1 and is only valid for the video stream";
    EXPECT_EQ(-1, start_mode(0, NULL, "2", NULL, NULL, NULL, &e));
    EXPECT_EQ(std::string(palette_error), e);
    EXPECT_EQ(-1, start_mode(1, NULL, "0", NULL, NULL, NULL, &e));
    EXPECT_EQ(std::string(palette_error), e);
}

TEST(StreamOptionsTest, WifiDefaults)
{
    std::string e;
    const int video = start_mode(0, "wifi", NULL, NULL, NULL, NULL, &e);
    EXPECT_EQ(STREAM_MODE_WIFI, video);
    EXPECT_EQ(1, STREAM_MODE_INTERVAL(video));
    EXPECT_EQ(0, video & STREAM_MODE_RAW);      // PackBits
    const int audio = start_mode(1, "WiFi", NULL, NULL, NULL, NULL, &e);
    EXPECT_EQ(1 | STREAM_MODE_WIFI, audio);      // 24 kHz, 16 bit
}

TEST(StreamOptionsTest, WifiOptionValues)
{
    std::string e;
    EXPECT_EQ(STREAM_MODE_WIFI | STREAM_MODE_RAW | (8 << STREAM_MODE_INTERVAL_SHIFT) | STREAM_MODE_PALETTE,
              start_mode(0, "wifi", "1", "raw", "8", NULL, &e));
    EXPECT_EQ(STREAM_MODE_WIFI | (1 << STREAM_MODE_INTERVAL_SHIFT), start_mode(0, "wifi", NULL, "packbits", "1", NULL, &e));
    EXPECT_EQ(255, STREAM_MODE_INTERVAL(start_mode(0, "wifi", NULL, NULL, "255", NULL, &e)));
    EXPECT_EQ(1 | STREAM_MODE_WIFI | STREAM_MODE_FULL_RATE | STREAM_MODE_MULAW,
              start_mode(1, "wifi", NULL, "mulaw", NULL, "48000", &e));
    EXPECT_EQ(1 | STREAM_MODE_WIFI, start_mode(1, "wifi", NULL, "pcm", NULL, "24000", &e));
}

TEST(StreamOptionsTest, BadValuesAndMisplacedOptions)
{
    struct Case {
        int id; const char *intf, *palette, *encoding, *interval, *rate, *error;
    } cases[] = {
        { 0, "radio", NULL, NULL, NULL, NULL, "Interface must be ethernet or wifi" },
        { 0, "", NULL, NULL, NULL, NULL, "Interface must be ethernet or wifi" },
        { 2, "wifi", NULL, NULL, NULL, NULL, "The debug stream is sent over Ethernet only" },
        { 0, "wifi", NULL, "rle", NULL, NULL, "Encoding must be packbits or raw for video" },
        { 0, "wifi", NULL, "pcm", NULL, NULL, "Encoding must be packbits or raw for video" },
        { 0, "wifi", NULL, "mulaw", NULL, NULL, "Encoding must be packbits or raw for video" },
        { 1, "wifi", NULL, "alaw", NULL, NULL, "Encoding must be pcm or mulaw for audio" },
        { 1, "wifi", NULL, "raw", NULL, NULL, "Encoding must be pcm or mulaw for audio" },
        { 1, "wifi", NULL, "packbits", NULL, NULL, "Encoding must be pcm or mulaw for audio" },
        { 0, "wifi", NULL, NULL, "0", NULL, "Interval must be a whole number from 1 to 255" },
        { 0, "wifi", NULL, NULL, "256", NULL, "Interval must be a whole number from 1 to 255" },
        { 0, "wifi", NULL, NULL, "99999999999", NULL, "Interval must be a whole number from 1 to 255" },
        { 0, "wifi", NULL, NULL, "-1", NULL, "Interval must be a whole number from 1 to 255" },
        { 0, "wifi", NULL, NULL, "2x", NULL, "Interval must be a whole number from 1 to 255" },
        { 0, "wifi", NULL, NULL, "", NULL, "Interval must be a whole number from 1 to 255" },
        { 1, "wifi", NULL, NULL, NULL, "44100", "Rate must be 24000 or 48000" },
        { 1, "wifi", NULL, NULL, "2", NULL, "Interval is only valid for the video stream" },
        { 0, "wifi", NULL, NULL, NULL, "24000", "Rate is only valid for the audio stream" },
        { 0, NULL, NULL, "raw", NULL, NULL, "Encoding, interval and rate are only valid with interface=wifi" },
        { 0, "ethernet", NULL, NULL, "2", NULL, "Encoding, interval and rate are only valid with interface=wifi" },
        { 1, NULL, NULL, NULL, NULL, "48000", "Encoding, interval and rate are only valid with interface=wifi" },
        { 2, NULL, NULL, "raw", NULL, NULL, "Encoding, interval and rate are only valid with interface=wifi" },
        { 1, "wifi", "1", NULL, NULL, NULL, "Palette must be 0 or 1 and is only valid for the video stream" },
    };
    for (const Case &c : cases) {
        std::string e;
        EXPECT_EQ(-1, start_mode(c.id, c.intf, c.palette, c.encoding, c.interval, c.rate, &e));
        EXPECT_EQ(std::string(c.error), e);
    }
}

TEST(StreamOptionsTest, StopSelectsInterfaces)
{
    int mode = -1;
    EXPECT_TRUE(stream_stop_mode(1, NULL, &mode) == NULL);
    EXPECT_EQ(1 | STREAM_MODE_ALL_INTERFACES, mode);
    EXPECT_TRUE(stream_stop_mode(0, "wifi", &mode) == NULL);
    EXPECT_EQ(STREAM_MODE_WIFI, mode);
    EXPECT_TRUE(stream_stop_mode(2, "ethernet", &mode) == NULL);
    EXPECT_EQ(2, mode);
    EXPECT_EQ(std::string("Interface must be ethernet or wifi"), std::string(stream_stop_mode(0, "x", &mode)));
    EXPECT_EQ(std::string("The debug stream is sent over Ethernet only"), std::string(stream_stop_mode(2, "wifi", &mode)));
}

TEST(PaletteRouteTest, WifiStreamGetsPaletteThroughWifi)
{
    const palette_source_t wired = { false, false, 0, 0 };
    const palette_source_t wifi = { true, true, ipv4(192, 168, 1, 20), 11000 };
    palette_route_t routes[PALETTE_LINKS];
    palette_routes(wired, wifi, routes);
    EXPECT_FALSE(routes[PALETTE_LINK_WIRED].send);
    EXPECT_TRUE(routes[PALETTE_LINK_WIFI].send);
    EXPECT_EQ(ipv4(192, 168, 1, 20), routes[PALETTE_LINK_WIFI].dest_ip);
    EXPECT_EQ(11000, routes[PALETTE_LINK_WIFI].dest_port);
}

TEST(PaletteRouteTest, BothStreamsKeepTheirOwnDestination)
{
    const palette_source_t wired = { true, true, ipv4(239, 0, 1, 64), 11000 };
    const palette_source_t wifi = { true, true, ipv4(192, 168, 1, 30), 12000 };
    palette_route_t routes[PALETTE_LINKS];
    palette_routes(wired, wifi, routes);
    EXPECT_TRUE(routes[PALETTE_LINK_WIRED].send);
    EXPECT_EQ(ipv4(239, 0, 1, 64), routes[PALETTE_LINK_WIRED].dest_ip);
    EXPECT_EQ(11000, routes[PALETTE_LINK_WIRED].dest_port);
    EXPECT_TRUE(routes[PALETTE_LINK_WIFI].send);
    EXPECT_EQ(ipv4(192, 168, 1, 30), routes[PALETTE_LINK_WIFI].dest_ip);
    EXPECT_EQ(12000, routes[PALETTE_LINK_WIFI].dest_port);
}

TEST(PaletteRouteTest, NoPaletteWithoutRequestOrStream)
{
    const palette_source_t requested_off = { true, false, ipv4(192, 168, 1, 20), 11000 };
    const palette_source_t running_unasked = { false, true, ipv4(192, 168, 1, 21), 11000 };
    palette_route_t routes[PALETTE_LINKS];
    palette_routes(requested_off, running_unasked, routes);
    EXPECT_FALSE(routes[PALETTE_LINK_WIRED].send);
    EXPECT_FALSE(routes[PALETTE_LINK_WIFI].send);
    palette_routes(running_unasked, requested_off, routes);
    EXPECT_FALSE(routes[PALETTE_LINK_WIRED].send);
    EXPECT_FALSE(routes[PALETTE_LINK_WIFI].send);
}

// The actions for video and audio as two letters: K keep, S stop, R restart.
static std::string actions_of(bool link_up, uint32_t ip, bool standard_changed, bool video_on, uint32_t video_ip,
                              bool audio_on, uint32_t audio_ip)
{
    const wifi_stream_state_t streams[2] = { { video_on, video_ip }, { audio_on, audio_ip } };
    wifi_stream_action_t actions[2];
    wifi_stream_actions(link_up, ip, standard_changed, streams, actions);
    return std::string(1, "KSR"[actions[0]]) + "KSR"[actions[1]];
}

static const uint32_t old_ip = 0x5101A8C0;
static const uint32_t new_ip = 0x5201A8C0;

TEST(WifiStreamActionTest, UnchangedInterfaceKeepsStreams)
{
    EXPECT_EQ(std::string("KK"), actions_of(true, old_ip, false, true, old_ip, true, old_ip));
}

TEST(WifiStreamActionTest, LinkDownStopsRunningStreams)
{
    EXPECT_EQ(std::string("SS"), actions_of(false, old_ip, false, true, old_ip, true, old_ip));
    EXPECT_EQ(std::string("SK"), actions_of(false, old_ip, false, true, old_ip, false, old_ip));
    EXPECT_EQ(std::string("KS"), actions_of(false, old_ip, false, false, old_ip, true, old_ip));
}

TEST(WifiStreamActionTest, AddressChangeStopsStreamsWithTheOldAddress)
{
    EXPECT_EQ(std::string("SS"), actions_of(true, new_ip, false, true, old_ip, true, old_ip));
    EXPECT_EQ(std::string("SS"), actions_of(true, 0, false, true, old_ip, true, old_ip));
    // Audio was started again after the change, so only video has the old address.
    EXPECT_EQ(std::string("SK"), actions_of(true, new_ip, false, true, old_ip, true, new_ip));
}

TEST(WifiStreamActionTest, StandardChangeRestartsVideoOnly)
{
    EXPECT_EQ(std::string("RK"), actions_of(true, old_ip, true, true, old_ip, true, old_ip));
    EXPECT_EQ(std::string("KK"), actions_of(true, old_ip, true, false, old_ip, true, old_ip));
    // A stream that lost its interface stops, and does not start again.
    EXPECT_EQ(std::string("SS"), actions_of(false, old_ip, true, true, old_ip, true, old_ip));
    EXPECT_EQ(std::string("SS"), actions_of(true, new_ip, true, true, old_ip, true, old_ip));
}
