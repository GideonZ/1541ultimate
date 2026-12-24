// io/network/stream_setup.cc: the header template, the options of a stream start and stop,
// where the palette packet goes, and what is reported about a running stream.
#include "host_test/host_test.h"
#include "stream_setup.h"
#include "json.h"

#include <string.h>
#include <string>

extern "C" void outbyte(int) { } // for small_printf.cc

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

TEST(StreamSetup, Port)
{
    EXPECT_EQ(1, stream_port("1"));
    EXPECT_EQ(11000, stream_port("11000"));
    EXPECT_EQ(65535, stream_port("65535"));
    const char *invalid[] = { "", "0", "65536", "4294978296", "99999999999999999999", "text", "11000x", " 11000", "-1", "+1", "1.5" };
    for (const char *text : invalid) {
        EXPECT_EQ(0, stream_port(text));
    }
}

TEST(StreamSetup, SingleHost)
{
    const uint32_t ip[3] = { ipv4(192, 168, 1, 10), ipv4(255, 255, 255, 0), ipv4(192, 168, 1, 1) };
    EXPECT_TRUE(stream_single_host(ipv4(192, 168, 1, 20), ip));
    EXPECT_TRUE(stream_single_host(ipv4(10, 0, 0, 7), ip));
    EXPECT_TRUE(stream_single_host(ipv4(10, 0, 0, 255), ip)); // a host of a network with another mask
    EXPECT_FALSE(stream_single_host(ipv4(192, 168, 1, 255), ip));
    EXPECT_FALSE(stream_single_host(ipv4(255, 255, 255, 255), ip));
    EXPECT_FALSE(stream_single_host(0, ip));
    EXPECT_FALSE(stream_single_host(ipv4(224, 0, 0, 1), ip));
    EXPECT_FALSE(stream_single_host(ipv4(239, 0, 1, 64), ip));
    const uint32_t wide[3] = { ipv4(10, 1, 4, 10), ipv4(255, 255, 252, 0), 0 };
    EXPECT_TRUE(stream_single_host(ipv4(10, 1, 4, 255), wide));
    EXPECT_FALSE(stream_single_host(ipv4(10, 1, 7, 255), wide));
    const uint32_t pair[3] = { ipv4(10, 0, 0, 2), ipv4(255, 255, 255, 254), 0 };
    EXPECT_TRUE(stream_single_host(ipv4(10, 0, 0, 3), pair));
}

static int result(const char *error_text, int mode, std::string *error)
{
    *error = error_text ? error_text : "";
    return error_text ? -1 : mode;
}

static int start_mode(int id, const char *palette, std::string *error)
{
    int mode = -1;
    const char *e = stream_start_mode(id, palette, &mode);
    return result(e, mode, error);
}

static int wifi_mode(int id, const char *palette, const char *channel_mode, const char *frame_interval,
                     const char *sample_rate, std::string *error)
{
    int mode = -1;
    const char *e = stream_start_wifi_mode(id, palette, channel_mode, frame_interval, sample_rate, &mode);
    return result(e, mode, error);
}

static const char *const palette_error = "Palette must be 0 or 1 and is only valid for the video stream";

TEST(StreamOptionsTest, WiredStart)
{
    std::string e;
    EXPECT_EQ(0, start_mode(0, NULL, &e));
    EXPECT_EQ(1, start_mode(1, NULL, &e));
    EXPECT_EQ(2, start_mode(2, NULL, &e));
    EXPECT_EQ(STREAM_MODE_PALETTE, start_mode(0, "1", &e));
    EXPECT_EQ(0, start_mode(0, "0", &e));
    EXPECT_EQ(-1, start_mode(0, "2", &e));
    EXPECT_EQ(std::string(palette_error), e);
    EXPECT_EQ(-1, start_mode(1, "0", &e));
    EXPECT_EQ(std::string(palette_error), e);
}

TEST(StreamOptionsTest, WifiDefaults)
{
    std::string e;
    const int video = wifi_mode(0, NULL, NULL, NULL, NULL, &e);
    EXPECT_EQ(STREAM_MODE_WIFI, video);
    EXPECT_EQ(1, stream_mode_interval(video));
    EXPECT_EQ(1 | STREAM_MODE_WIFI, wifi_mode(1, NULL, NULL, NULL, NULL, &e)); // auto, 48 kHz
}

TEST(StreamOptionsTest, WifiOptionValues)
{
    std::string e;
    EXPECT_EQ(STREAM_MODE_WIFI | (8 << STREAM_MODE_INTERVAL_SHIFT) | STREAM_MODE_PALETTE,
              wifi_mode(0, "1", NULL, "8", NULL, &e));
    EXPECT_EQ(STREAM_MODE_WIFI | (1 << STREAM_MODE_INTERVAL_SHIFT), wifi_mode(0, "0", NULL, "1", NULL, &e));
    EXPECT_EQ(255, stream_mode_interval(wifi_mode(0, NULL, NULL, "255", NULL, &e)));

    const char *const modes[] = { "auto", "stereo", "mono" };
    const int mode_bits[] = { 0, STREAM_MODE_STEREO, STREAM_MODE_MONO };
    const char *const rates[] = { "48000", "24000" };
    const int rate_bits[] = { 0, STREAM_MODE_HALF_RATE };
    for (int c = 0; c < 3; c++) {
        EXPECT_EQ(1 | STREAM_MODE_WIFI | mode_bits[c], wifi_mode(1, NULL, modes[c], NULL, NULL, &e));
        for (int r = 0; r < 2; r++) {
            EXPECT_EQ(1 | STREAM_MODE_WIFI | mode_bits[c] | rate_bits[r],
                      wifi_mode(1, NULL, modes[c], NULL, rates[r], &e));
        }
    }
    EXPECT_EQ(1 | STREAM_MODE_WIFI | STREAM_MODE_HALF_RATE, wifi_mode(1, NULL, NULL, NULL, "24000", &e));
}

TEST(StreamOptionsTest, BadValuesAndMisplacedOptions)
{
    const char *const channels = "Channel_mode must be auto, stereo or mono";
    const char *const channels_video = "Channel_mode is only valid for the audio stream";
    const char *const interval = "Frame_interval must be a whole number from 1 to 255";
    struct Case {
        int id; const char *palette, *channel_mode, *frame_interval, *sample_rate, *error;
    } cases[] = {
        { 2, NULL, NULL, NULL, NULL, "The debug stream is sent over Ethernet only" },
        { 0, NULL, "auto", NULL, NULL, channels_video },
        { 0, NULL, "", NULL, NULL, channels_video },
        { 1, NULL, "", NULL, NULL, channels },
        { 1, NULL, "Mono", NULL, NULL, channels },
        { 1, NULL, "joint", NULL, NULL, channels },
        { 1, NULL, "1", NULL, NULL, channels },
        { 0, NULL, NULL, "0", NULL, interval },
        { 0, NULL, NULL, "256", NULL, interval },
        { 0, NULL, NULL, "99999999999", NULL, interval },
        { 0, NULL, NULL, "4294967297", NULL, interval }, // 1 in 32 bits
        { 0, NULL, NULL, "-1", NULL, interval },
        { 0, NULL, NULL, "2x", NULL, interval },
        { 0, NULL, NULL, "", NULL, interval },
        { 1, NULL, NULL, NULL, "44100", "Sample_rate must be 24000 or 48000" },
        { 1, NULL, NULL, NULL, "", "Sample_rate must be 24000 or 48000" },
        { 1, NULL, NULL, NULL, "48", "Sample_rate must be 24000 or 48000" },
        { 1, NULL, NULL, NULL, "480000", "Sample_rate must be 24000 or 48000" },
        { 1, NULL, NULL, "2", NULL, "Frame_interval is only valid for the video stream" },
        { 0, NULL, NULL, NULL, "24000", "Sample_rate is only valid for the audio stream" },
        { 0, "2", NULL, NULL, NULL, palette_error },
        { 1, "1", NULL, NULL, NULL, palette_error },
    };
    for (const Case &c : cases) {
        std::string e;
        EXPECT_EQ(-1, wifi_mode(c.id, c.palette, c.channel_mode, c.frame_interval, c.sample_rate, &e));
        EXPECT_EQ(std::string(c.error), e);
    }
}

TEST(StreamMenuTest, SettingsGiveTheSixSoundModes)
{
    // Channels: Auto, Stereo, Mono. Sample rate: 48 kHz, 24 kHz.
    EXPECT_EQ(0, stream_wifi_sound_mode(0, 0));
    EXPECT_EQ(STREAM_MODE_HALF_RATE, stream_wifi_sound_mode(0, 1));
    EXPECT_EQ(STREAM_MODE_STEREO, stream_wifi_sound_mode(1, 0));
    EXPECT_EQ(STREAM_MODE_STEREO | STREAM_MODE_HALF_RATE, stream_wifi_sound_mode(1, 1));
    EXPECT_EQ(STREAM_MODE_MONO, stream_wifi_sound_mode(2, 0));
    EXPECT_EQ(STREAM_MODE_MONO | STREAM_MODE_HALF_RATE, stream_wifi_sound_mode(2, 1));
    // A start reads the channels back from the mode, counted the same way.
    for (int channels = 0; channels < 3; channels++) {
        for (int rate = 0; rate < 2; rate++) {
            const int mode = STREAM_ID_AUDIO | STREAM_MODE_WIFI | stream_wifi_sound_mode(channels, rate);
            EXPECT_EQ(channels, stream_sound_channels(mode));
        }
    }
}

static std::string wrapped(const char *text)
{
    char out[128];
    stream_popup_text(text, out, sizeof(out));
    return out;
}

TEST(StreamMenuTest, PopupTextFitsTheScreen)
{
    EXPECT_EQ(std::string("Out of memory"), wrapped("Out of memory"));
    EXPECT_EQ(std::string("WiFi link is down or has no IP\naddress"),
              wrapped("WiFi link is down or has no IP address"));
    EXPECT_EQ(std::string("A WiFi stream needs a single host,\nnot a multicast group or broadcast"),
              wrapped("A WiFi stream needs a single host, not a multicast group or broadcast"));
    char small[8];
    stream_popup_text("Out of memory", small, sizeof(small));
    EXPECT_EQ(std::string("Out of "), std::string(small));
}

TEST(StreamMenuTest, PopupLinesHoldUpTo36Characters)
{
    const std::string nine = "aaaaaaaaa "; // with its space, a quarter of a line
    const std::string full = nine + nine + nine + "aaaaaa";
    EXPECT_EQ(full, wrapped(full.c_str()));
    EXPECT_EQ(nine + nine + nine + "aaaaaa\nbb", wrapped((full + " bb").c_str()));
    EXPECT_EQ(nine + nine + "aaaaaaaaa\naaaaaaa", wrapped((full + "a").c_str()));
    // Every further line is measured from its own start.
    const std::string line = nine + nine + nine + "aaaaaa";
    EXPECT_EQ(line + "\n" + line + "\nbb", wrapped((line + " " + line + " bb").c_str()));
    // A word that does not fit a line stays whole.
    const std::string word(45, 'x');
    EXPECT_EQ(word, wrapped(word.c_str()));
    EXPECT_EQ("ab\n" + word, wrapped(("ab " + word).c_str()));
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

// ---- what GET /v1/streams reports ----

static const uint32_t receiver_ip = 0x0A01A8C0; // 192.168.1.10
static const uint32_t group_ip = 0x400100EF;    // 239.0.1.64

static std::string reported(const stream_info_t &info)
{
    JSON_List *list = JSON::List();
    stream_info_json(list, info);
    std::string text;
    for (const char *c = list->render(); *c; c++) {
        if ((*c != ' ') && (*c != '\n')) {
            text += *c;
        }
    }
    delete list;
    return text;
}

static std::string reported_wifi(int id, const char *palette, const char *channel_mode, const char *interval, const char *rate)
{
    int mode = 0;
    EXPECT_TRUE(stream_start_wifi_mode(id, palette, channel_mode, interval, rate, &mode) == NULL);
    const stream_info_t info = { id, mode, old_ip, receiver_ip, 11000 + id, 0, NULL };
    return reported(info);
}

TEST(StreamInfoTest, WiredStreamsHaveTheirFixedFormat)
{
    const stream_info_t video = { STREAM_ID_VIDEO, 0, old_ip, group_ip, 11000, 0, NULL };
    EXPECT_EQ(std::string("[{\"stream\":\"video\",\"interface\":\"ethernet\",\"source_ip\":\"192.168.1.81\","
                          "\"ip\":\"239.0.1.64:11000\",\"stops_in_ms\":0,\"encoding\":\"raw\",\"frame_interval\":1,"
                          "\"palette\":0}]"), reported(video));
    const stream_info_t palette = { STREAM_ID_VIDEO, STREAM_MODE_PALETTE, old_ip, group_ip, 11000, 0, NULL };
    EXPECT_TRUE(reported(palette).find("\"palette\":1}") != std::string::npos);
    const stream_info_t audio = { STREAM_ID_AUDIO, 0, old_ip, 0xFFFFFFFF, 65535, 4200, NULL };
    EXPECT_EQ(std::string("[{\"stream\":\"audio\",\"interface\":\"ethernet\",\"source_ip\":\"192.168.1.81\","
                          "\"ip\":\"255.255.255.255:65535\",\"stops_in_ms\":4200,\"encoding\":\"pcm\","
                          "\"sample_rate\":48000,\"channel_mode\":\"stereo\"}]"), reported(audio));
    const stream_info_t debug = { STREAM_ID_DEBUG, 0, old_ip, receiver_ip, 11002, 0, "6510 & VIC" };
    EXPECT_EQ(std::string("[{\"stream\":\"debug\",\"interface\":\"ethernet\",\"source_ip\":\"192.168.1.81\","
                          "\"ip\":\"192.168.1.10:11002\",\"stops_in_ms\":0,\"bus_mode\":\"6510&VIC\"}]"), reported(debug));
}

TEST(StreamInfoTest, WifiVideoReportsTheOptionsOfItsStart)
{
    const std::string common = "[{\"stream\":\"video\",\"interface\":\"wifi\",\"source_ip\":\"192.168.1.81\","
                               "\"ip\":\"192.168.1.10:11000\",\"stops_in_ms\":0,";
    EXPECT_EQ(common + "\"encoding\":\"context\",\"frame_interval\":1,\"palette\":0}]",
              reported_wifi(STREAM_ID_VIDEO, NULL, NULL, NULL, NULL));
    EXPECT_EQ(common + "\"encoding\":\"context\",\"frame_interval\":255,\"palette\":1}]",
              reported_wifi(STREAM_ID_VIDEO, "1", NULL, "255", NULL));
}

TEST(StreamInfoTest, WifiAudioReportsTheOptionsOfItsStart)
{
    const std::string common = "[{\"stream\":\"audio\",\"interface\":\"wifi\",\"source_ip\":\"192.168.1.81\","
                               "\"ip\":\"192.168.1.10:11001\",\"stops_in_ms\":0,\"encoding\":\"rice\",";
    const char *modes[] = { "auto", "stereo", "mono" };
    const char *rates[] = { "24000", "48000" };
    EXPECT_EQ(common + "\"sample_rate\":48000,\"channel_mode\":\"auto\"}]",
              reported_wifi(STREAM_ID_AUDIO, NULL, NULL, NULL, NULL));
    for (int c = 0; c < 3; c++) {
        for (int r = 0; r < 2; r++) {
            EXPECT_EQ(common + "\"sample_rate\":" + rates[r] + ",\"channel_mode\":\"" + modes[c] + "\"}]",
                      reported_wifi(STREAM_ID_AUDIO, NULL, modes[c], NULL, rates[r]));
        }
    }
}
