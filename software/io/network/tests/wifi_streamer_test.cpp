// io/network/wifi_streamer.cc against a fake of the Wi-Fi stream block. The fake records every
// register write, allocation and free, and moves its busy bits on as vTaskDelay counts ticks,
// so each rule of the register interface is checked at the moment it matters.
#include "host_test/host_test.h"
#include "wifi_streamer.h"
#include "task.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <string.h>
#include <thread>
#include <unistd.h>
#include <vector>

// FreeRTOS stand-ins of wifi_streamer_host/
struct host_mutex { std::mutex m; };
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return new host_mutex; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t) { mutex->m.lock(); return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->m.unlock(); return pdTRUE; }
void vSemaphoreDelete(SemaphoreHandle_t mutex) { delete mutex; }

static std::atomic<TickType_t> ticks(0);
static void (*on_tick)(void) = NULL;
TickType_t xTaskGetTickCount(void) { return ticks; }
void vTaskDelay(TickType_t n)
{
    for (TickType_t i = 0; i < n; i++) {
        ticks++;
        if (on_tick) {
            on_tick();
        }
        usleep(50); // lets a second caller run in between
    }
}

static const int never = -1;

class FakeBlock : public WifiStreamerHardware
{
public:
    std::recursive_mutex m;
    uint8_t regs[256];
    std::map<uint32_t, uint8_t *> buffers;   // screenshot buffers alive, by the address the hardware sees
    std::map<uint8_t *, uint8_t *> rings;    // ring allocations alive: the returned pointer, and its storage
    size_t ring_offset;                      // of the returned pointer from a 64 KB boundary
    uint32_t ring_bytes;                     // asked for by the last alloc_ring
    int foreign_frees;                       // pointers that no allocation returned
    std::vector<std::string> events;
    int stop_ticks;            // ticks from switching video off to the busy bit clearing
    int audio_stop_ticks;      // ticks from switching audio off to its busy bit clearing
    int shot_ticks;            // ticks from a grab request to its completion
    std::deque<int> shot_lines; // lines of the next grabs; a full frame when empty
    bool ntsc;
    bool fail_alloc;
    int busy_countdown;
    int audio_countdown;
    int shot_countdown;
    int shot_requests;
    // Violations of the driver rules, counted at the write or free that breaks them
    int template_writes_while_on;
    int stream_address_writes_while_busy;
    int shot_address_writes_while_pending;
    int frees_while_held;

    FakeBlock() : ring_offset(8), ring_bytes(0), foreign_frees(0), stop_ticks(3), audio_stop_ticks(3), shot_ticks(2), ntsc(false), fail_alloc(false), busy_countdown(never), audio_countdown(never),
                  shot_countdown(never), shot_requests(0), template_writes_while_on(0),
                  stream_address_writes_while_busy(0), shot_address_writes_while_pending(0), frees_while_held(0)
    {
        memset(regs, 0, sizeof(regs));
        regs[WSTR_INTERVAL] = 1;
    }
    ~FakeBlock()
    {
        for (auto &b : buffers) {
            delete[] b.second;
        }
        for (auto &r : rings) {
            delete[] r.second;
        }
    }

    uint32_t reg32(int reg)
    {
        return regs[reg] | (regs[reg + 1] << 8) | (regs[reg + 2] << 16) | ((uint32_t)regs[reg + 3] << 24);
    }
    bool video_busy() { return regs[WSTR_STATUS] & WSTR_STAT_VIDEO_BUSY; }
    bool audio_busy() { return regs[WSTR_STATUS] & WSTR_STAT_AUDIO_BUSY; }
    bool shot_pending() { return regs[WSTR_SHOT] & 1; }
    bool video_on() { return regs[WSTR_CONTROL] & WSTR_CTRL_VIDEO_ON; }
    bool audio_on() { return regs[WSTR_CONTROL] & WSTR_CTRL_AUDIO_ON; }
    int full_lines() { return ntsc ? WSTR_LINES_NTSC : WSTR_LINES_PAL; }

    uint8_t read(int reg)
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        return regs[reg];
    }

    void write(int reg, uint8_t value)
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        char text[32];
        snprintf(text, sizeof(text), "W%02X=%02X", reg, value);
        events.push_back(text);
        if ((reg < WSTR_AUDIO_TEMPLATE) && (regs[WSTR_CONTROL] & WSTR_CTRL_VIDEO_ON)) {
            template_writes_while_on++;
        }
        if ((reg >= WSTR_AUDIO_TEMPLATE) && (reg < WSTR_CONTROL) && ((regs[WSTR_CONTROL] & WSTR_CTRL_AUDIO_ON) || audio_busy())) {
            template_writes_while_on++;
        }
        if ((reg >= WSTR_STREAM_BUFFER) && (reg < WSTR_STREAM_BUFFER + 4) && video_busy()) {
            stream_address_writes_while_busy++;
        }
        if ((reg >= WSTR_SHOT_BUFFER) && (reg < WSTR_SHOT_BUFFER + 4) && shot_pending()) {
            shot_address_writes_while_pending++;
        }
        if (reg == WSTR_CONTROL) {
            const uint8_t old = regs[reg];
            regs[reg] = value;
            if (value & WSTR_CTRL_VIDEO_ON) {
                regs[WSTR_STATUS] |= WSTR_STAT_VIDEO_BUSY;
                busy_countdown = never;
            } else if ((old & WSTR_CTRL_VIDEO_ON) || video_busy()) {
                busy_countdown = stop_ticks;
            }
            if (value & WSTR_CTRL_AUDIO_ON) {
                regs[WSTR_STATUS] |= WSTR_STAT_AUDIO_BUSY;
                audio_countdown = never;
            } else if ((old & WSTR_CTRL_AUDIO_ON) || audio_busy()) {
                audio_countdown = audio_stop_ticks;
            }
        } else if (reg == WSTR_SHOT) {
            if ((value & 1) && !shot_pending()) {
                regs[reg] = 1;
                shot_requests++;
                shot_countdown = shot_ticks;
            }
        } else if (reg == WSTR_STATUS) {
            regs[reg] &= ~WSTR_STAT_SHORT;
        } else if ((reg != WSTR_SHOT_LINES) && (reg != WSTR_SHOT_LINES + 1)) {
            regs[reg] = value;
        }
    }

    void tick()
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        if ((busy_countdown > 0) && (--busy_countdown == 0)) {
            regs[WSTR_STATUS] &= ~WSTR_STAT_VIDEO_BUSY;
            busy_countdown = never;
        }
        if ((audio_countdown > 0) && (--audio_countdown == 0)) {
            regs[WSTR_STATUS] &= ~WSTR_STAT_AUDIO_BUSY;
            audio_countdown = never;
        }
        if ((shot_countdown > 0) && (--shot_countdown == 0)) {
            int lines = full_lines();
            if (!shot_lines.empty()) {
                lines = shot_lines.front();
                shot_lines.pop_front();
            }
            auto it = buffers.find(reg32(WSTR_SHOT_BUFFER));
            if (it != buffers.end()) {
                for (int i = 0; i < lines * WSTR_LINE_BYTES; i++) {
                    it->second[i] = (uint8_t)(i * 7 + shot_requests);
                }
            }
            regs[WSTR_SHOT_LINES] = (uint8_t)lines;
            regs[WSTR_SHOT_LINES + 1] = (uint8_t)(lines >> 8);
            regs[WSTR_STATUS] = (regs[WSTR_STATUS] & ~WSTR_STAT_NTSC) | (ntsc ? WSTR_STAT_NTSC : 0);
            if (lines < full_lines()) {
                regs[WSTR_STATUS] |= WSTR_STAT_SHORT;
            }
            regs[WSTR_SHOT] = 0;
            shot_countdown = never;
        }
    }

    uint8_t *alloc_buffer()
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        events.push_back("alloc");
        if (fail_alloc) {
            return NULL;
        }
        uint8_t *b = new uint8_t[WSTR_BUFFER_SIZE];
        memset(b, 0, WSTR_BUFFER_SIZE);
        buffers[(uint32_t)(uintptr_t)b] = b;
        return b;
    }

    uint8_t *alloc_ring(uint32_t size)
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        events.push_back("alloc");
        if (fail_alloc) {
            return NULL;
        }
        // At the chosen offset from a boundary, with room behind it for a size that is wrong.
        ring_bytes = size;
        uint8_t *storage = new uint8_t[WSTR_RING_SIZE + 2 * WSTR_RING_ALIGN];
        const uintptr_t aligned = ((uintptr_t)storage + WSTR_RING_ALIGN - 1) & ~(uintptr_t)(WSTR_RING_ALIGN - 1);
        uint8_t *ring = (uint8_t *)aligned + ring_offset;
        rings[ring] = storage;
        return ring;
    }

    void free_buffer(uint8_t *b)
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        events.push_back("free");
        if (rings.count(b)) {
            const uint32_t given = reg32(WSTR_STREAM_BUFFER);
            if (video_busy() && ((uint32_t)(given - (uint32_t)(uintptr_t)b) < WSTR_RING_ALIGN)) {
                frees_while_held++;
            }
            delete[] rings[b];
            rings.erase(b);
            return;
        }
        const uint32_t address = (uint32_t)(uintptr_t)b;
        if (!buffers.count(address)) {
            foreign_frees++;
            return;
        }
        if ((address == reg32(WSTR_SHOT_BUFFER)) && shot_pending()) {
            frees_while_held++;
        }
        buffers.erase(address);
        delete[] b;
    }

    const uint8_t *uncached(const uint8_t *b) { return b; }
    uint16_t milliseconds() { return (uint16_t)(ticks * 1000 / configTICK_RATE_HZ); }
    void pause() { vTaskDelay(1); }

    int count(const char *event)
    {
        int n = 0;
        for (auto &e : events) {
            n += (e == event);
        }
        return n;
    }
};

static FakeBlock *fake;
static void fake_tick(void) { fake->tick(); }

struct Bench {
    FakeBlock block;
    WifiStreamer streamer;
    Bench() : streamer(&block) { fake = &block; on_tick = fake_tick; }
    ~Bench() { on_tick = NULL; }
};

static void header_of(uint8_t header[WSTR_TEMPLATE_SIZE], uint8_t seed)
{
    for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
        header[i] = (uint8_t)(seed + i);
    }
}

TEST(WifiStreamerTest, StartupClearsControlAndWaitsForBothBusyBits)
{
    Bench b;
    // A CPU restart finds both streams on, the stream buffer in use and a grab pending.
    b.block.regs[WSTR_CONTROL] = WSTR_CTRL_VIDEO_ON | WSTR_CTRL_AUDIO_ON;
    b.block.regs[WSTR_STATUS] = WSTR_STAT_VIDEO_BUSY;
    b.block.regs[WSTR_SHOT] = 1;
    b.block.stop_ticks = 6;
    b.block.shot_countdown = 9;

    EXPECT_TRUE(b.streamer.init());
    EXPECT_EQ(std::string("W80=00"), b.block.events.front());
    EXPECT_FALSE(b.block.video_busy());
    EXPECT_FALSE(b.block.shot_pending());
    EXPECT_EQ(0, b.block.count("alloc"));
}

TEST(WifiStreamerTest, StartupReportsBlockThatKeepsItsBuffer)
{
    Bench b;
    b.block.regs[WSTR_STATUS] = WSTR_STAT_VIDEO_BUSY;
    b.block.stop_ticks = 100000;
    b.block.regs[WSTR_CONTROL] = WSTR_CTRL_VIDEO_ON;
    EXPECT_FALSE(b.streamer.init());
    // The start that follows does not hand out an address while the old one is in use.
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.start_video(header, 1));
    EXPECT_EQ(0, b.block.count("alloc"));
    EXPECT_EQ(0, b.block.stream_address_writes_while_busy);
}

TEST(WifiStreamerTest, StopHardwareSwitchesStreamsOffAndWaitsForBusyBitsAndGrab)
{
    Bench b;
    b.block.regs[WSTR_CONTROL] = WSTR_CTRL_VIDEO_ON | WSTR_CTRL_AUDIO_ON;
    b.block.regs[WSTR_STATUS] = WSTR_STAT_VIDEO_BUSY | WSTR_STAT_AUDIO_BUSY;
    b.block.regs[WSTR_SHOT] = 1;
    b.block.stop_ticks = 6;
    b.block.audio_stop_ticks = 9;
    b.block.shot_countdown = 12;

    EXPECT_TRUE(WifiStreamer::stop_hardware(&b.block));
    EXPECT_EQ(std::string("W80=00"), b.block.events.front());
    EXPECT_EQ(0, (int)b.block.regs[WSTR_CONTROL]);
    EXPECT_FALSE(b.block.video_busy());
    EXPECT_FALSE(b.block.audio_busy());
    EXPECT_FALSE(b.block.shot_pending());
}

TEST(WifiStreamerTest, StopHardwareWaitsForWhicheverEndsLast)
{
    for (int last = 0; last < 3; last++) {
        Bench b;
        b.block.regs[WSTR_CONTROL] = WSTR_CTRL_VIDEO_ON | WSTR_CTRL_AUDIO_ON;
        b.block.regs[WSTR_STATUS] = WSTR_STAT_VIDEO_BUSY | WSTR_STAT_AUDIO_BUSY;
        b.block.regs[WSTR_SHOT] = 1;
        b.block.stop_ticks = (last == 0) ? 9 : 3;
        b.block.audio_stop_ticks = (last == 1) ? 9 : 3;
        b.block.shot_countdown = (last == 2) ? 9 : 3;

        EXPECT_TRUE(WifiStreamer::stop_hardware(&b.block));
        EXPECT_FALSE(b.block.video_busy());
        EXPECT_FALSE(b.block.audio_busy());
        EXPECT_FALSE(b.block.shot_pending());
    }
}

TEST(WifiStreamerTest, StopWaitsForAFullRingOfTheLargestPictures)
{
    // Four pictures of 59,000 bytes at the 370 kB/s that sound leaves, and a pause of the radio of 0.1 s
    Bench b;
    b.block.regs[WSTR_CONTROL] = WSTR_CTRL_VIDEO_ON;
    b.block.regs[WSTR_STATUS] = WSTR_STAT_VIDEO_BUSY;
    b.block.stop_ticks = pdMS_TO_TICKS(4 * 59000 / 370 + 100);
    EXPECT_TRUE(WifiStreamer::stop_hardware(&b.block));
}

TEST(WifiStreamerTest, StopHardwareEndsAtTheLimitWhenBlockStaysBusy)
{
    Bench b;
    b.block.regs[WSTR_CONTROL] = WSTR_CTRL_VIDEO_ON;
    b.block.regs[WSTR_STATUS] = WSTR_STAT_VIDEO_BUSY;
    b.block.stop_ticks = 100000;

    const TickType_t start = ticks;
    EXPECT_FALSE(WifiStreamer::stop_hardware(&b.block));
    const TickType_t waited = ticks - start;
    EXPECT_TRUE(waited >= pdMS_TO_TICKS(WifiStreamer::release_timeout_ms));
    EXPECT_TRUE(waited <= pdMS_TO_TICKS(WifiStreamer::release_timeout_ms) + 1);
    EXPECT_TRUE(b.block.video_busy());
}

TEST(WifiStreamerTest, VideoStartWritesTemplateRingAndControl)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 0x30);
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 8));
    for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
        EXPECT_EQ((int)header[i], (int)b.block.regs[WSTR_VIDEO_TEMPLATE + i]);
    }
    ASSERT_EQ(1u, b.block.rings.size());
    const uint32_t ring = (uint32_t)(uintptr_t)b.block.rings.begin()->first;
    EXPECT_EQ((uint32_t)(ring - b.block.ring_offset + WSTR_RING_ALIGN), b.block.reg32(WSTR_STREAM_BUFFER));
    EXPECT_EQ(8, (int)b.block.regs[WSTR_INTERVAL]);
    EXPECT_EQ((int)WSTR_CTRL_VIDEO_ON, (int)b.block.regs[WSTR_CONTROL]);
    // The control register is written last, once everything it points at is in place.
    EXPECT_EQ(std::string("W80=01"), b.block.events.back());
}

TEST(WifiStreamerTest, RingIsAlignedForEveryHeapOffset)
{
    EXPECT_EQ(0x10000, WSTR_RING_ALIGN);
    EXPECT_EQ(0x40000, WSTR_RING_SIZE);
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.stop_ticks = 1;
    // The heap aligns to 8 bytes; the two ends of the range are checked byte by byte.
    std::vector<size_t> offsets = { 1, 2, 3, WSTR_RING_ALIGN - 1 };
    for (size_t offset = 0; offset < WSTR_RING_ALIGN; offset += 8) {
        offsets.push_back(offset);
    }
    int wrong = 0;
    for (size_t offset : offsets) {
        b.block.ring_offset = offset;
        b.block.events.clear();
        if (b.streamer.start_video(header, 1) != WSTR_OK) {
            wrong++;
            break;
        }
        const uint32_t ring = (uint32_t)(uintptr_t)b.block.rings.begin()->first;
        const uint32_t given = b.block.reg32(WSTR_STREAM_BUFFER);
        wrong += (given % WSTR_RING_ALIGN) != 0;
        wrong += (uint32_t)(given - ring) + WSTR_RING_SIZE > b.block.ring_bytes; // inside the allocation
        wrong += b.streamer.stop_video() != WSTR_OK;
        wrong += !b.block.rings.empty(); // the pointer the allocation returned is freed
    }
    EXPECT_EQ(0, wrong);
    EXPECT_EQ(0, b.block.foreign_frees);
}

TEST(WifiStreamerTest, AudioStartSetsModeAndRateWithStartBit)
{
    struct Case {
        wstr_channels_t channels;
        bool half_rate;
        int control;
    } cases[] = {
        { WSTR_CHANNELS_AUTO, false, 0x04 },
        { WSTR_CHANNELS_AUTO, true, 0x24 },
        { WSTR_CHANNELS_STEREO, false, 0x14 },
        { WSTR_CHANNELS_STEREO, true, 0x34 },
        { WSTR_CHANNELS_MONO, false, 0x0C },
        { WSTR_CHANNELS_MONO, true, 0x2C },
    };
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 0x50);
    // Video runs beside the audio and keeps its bit.
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    for (const Case &c : cases) {
        b.block.events.clear();
        b.block.regs[WSTR_AUDIO_TOLERANCE] = 0xEE;
        ASSERT_EQ(WSTR_OK, b.streamer.start_audio(header, c.channels, c.half_rate));
        EXPECT_EQ(c.control | WSTR_CTRL_VIDEO_ON, (int)b.block.regs[WSTR_CONTROL]);
        EXPECT_EQ(16, (int)b.block.regs[WSTR_AUDIO_TOLERANCE]);
        // Tolerance first, then mode, rate and start bit in one write.
        ASSERT_EQ((size_t)WSTR_TEMPLATE_SIZE + 2, b.block.events.size());
        EXPECT_EQ(std::string("W91=10"), b.block.events[WSTR_TEMPLATE_SIZE]);
        EXPECT_EQ(std::string("W80="), b.block.events.back().substr(0, 4));
        EXPECT_EQ(WSTR_OK, b.streamer.stop_audio());
    }
    for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
        EXPECT_EQ((int)header[i], (int)b.block.regs[WSTR_AUDIO_TEMPLATE + i]);
    }
    EXPECT_EQ(1u, b.block.rings.size()); // the video ring; audio allocates nothing
}

TEST(WifiStreamerTest, AudioRestartWaitsForQueuedPackets)
{
    Bench b;
    uint8_t first[WSTR_TEMPLATE_SIZE], second[WSTR_TEMPLATE_SIZE];
    header_of(first, 0x10);
    header_of(second, 0x90);
    b.block.audio_stop_ticks = 6;
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, WSTR_CHANNELS_AUTO, true));
    // A stop whose packets drain in time answers once they have left.
    EXPECT_EQ(WSTR_OK, b.streamer.stop_audio());
    EXPECT_FALSE(b.block.audio_busy());

    // Packets still queued when the restart comes: it waits for them before the template.
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, WSTR_CHANNELS_AUTO, true));
    b.block.write(WSTR_CONTROL, b.block.regs[WSTR_CONTROL] & ~WSTR_CTRL_AUDIO_ON);
    EXPECT_TRUE(b.block.audio_busy());
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(second, WSTR_CHANNELS_MONO, false));
    EXPECT_EQ(0, b.block.template_writes_while_on);
    EXPECT_EQ((int)second[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
}

TEST(WifiStreamerTest, AudioBusyTimeoutLeavesTemplateAlone)
{
    Bench b;
    uint8_t first[WSTR_TEMPLATE_SIZE], second[WSTR_TEMPLATE_SIZE];
    header_of(first, 0x10);
    header_of(second, 0x90);
    b.block.audio_stop_ticks = 100000;
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, WSTR_CHANNELS_AUTO, false));
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.stop_audio());
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.start_audio(second, WSTR_CHANNELS_AUTO, false));
    EXPECT_EQ(0, b.block.template_writes_while_on);
    EXPECT_EQ((int)first[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
    EXPECT_EQ(0, (int)(b.block.regs[WSTR_CONTROL] & WSTR_CTRL_AUDIO_ON));

    // Once the queue has drained, the next start goes through.
    b.block.audio_countdown = 2;
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(second, WSTR_CHANNELS_AUTO, false));
    EXPECT_EQ((int)second[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
}

TEST(WifiStreamerTest, OnlyAudioRefusesRestartWhileOn)
{
    Bench b;
    uint8_t first[WSTR_TEMPLATE_SIZE], second[WSTR_TEMPLATE_SIZE];
    header_of(first, 0x10);
    header_of(second, 0x90);
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(first, 1));
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, WSTR_CHANNELS_AUTO, false));
    EXPECT_EQ(WSTR_OK, b.streamer.start_video(second, 1));
    EXPECT_EQ(WSTR_ERR_ACTIVE, b.streamer.start_audio(second, WSTR_CHANNELS_AUTO, false));
    EXPECT_EQ(0, b.block.template_writes_while_on);
    EXPECT_EQ((int)second[0], (int)b.block.regs[WSTR_VIDEO_TEMPLATE]);
    EXPECT_EQ((int)first[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
    EXPECT_EQ(1, b.block.count("alloc"));
    EXPECT_EQ(0, b.block.stream_address_writes_while_busy);
}

TEST(WifiStreamerTest, EachStreamStartsAndStopsBesideTheOther)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(header, WSTR_CHANNELS_AUTO, false));
    EXPECT_FALSE(b.block.video_on());
    EXPECT_TRUE(b.block.audio_on());
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    EXPECT_EQ((int)(WSTR_CTRL_VIDEO_ON | WSTR_CTRL_AUDIO_ON), (int)b.block.regs[WSTR_CONTROL]);
    EXPECT_EQ(WSTR_OK, b.streamer.stop_video());
    EXPECT_FALSE(b.block.video_on());
    EXPECT_TRUE(b.block.audio_on());
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    EXPECT_EQ(WSTR_OK, b.streamer.stop_audio());
    EXPECT_TRUE(b.block.video_on());
    EXPECT_FALSE(b.block.audio_on());
}

TEST(WifiStreamerTest, StopFreesBufferOnlyAfterBusyClears)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.stop_ticks = 5;
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    EXPECT_EQ(WSTR_OK, b.streamer.stop_video());
    EXPECT_EQ(0, b.block.frees_while_held);
    EXPECT_EQ(1, b.block.count("free"));
    EXPECT_EQ(0u, b.block.rings.size());
    EXPECT_EQ(0, (int)(b.block.regs[WSTR_CONTROL] & WSTR_CTRL_VIDEO_ON));
}

TEST(WifiStreamerTest, StopTimeoutKeepsBufferUntilHardwareLetsGo)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.stop_ticks = 100000;
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.stop_video());
    EXPECT_EQ(1u, b.block.rings.size());
    EXPECT_EQ(0, b.block.count("free"));

    // A new start waits for the same release, and neither allocates nor writes an address.
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.start_video(header, 1));
    EXPECT_EQ(1, b.block.count("alloc"));
    EXPECT_EQ(0, b.block.stream_address_writes_while_busy);

    b.block.busy_countdown = 2;
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    EXPECT_EQ(0, b.block.count("free"));
    EXPECT_EQ(1, b.block.count("alloc"));
    EXPECT_EQ(1u, b.block.rings.size());
    EXPECT_EQ(0, b.block.frees_while_held);
}

TEST(WifiStreamerTest, StartOfARunningVideoStreamKeepsItsRing)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE], other[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    header_of(other, 77);
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1));
    const uint32_t ring = b.block.reg32(WSTR_STREAM_BUFFER);

    b.block.fail_alloc = true; // no other memory is left
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(other, 2));
    EXPECT_TRUE(b.block.video_on());
    EXPECT_EQ(ring, b.block.reg32(WSTR_STREAM_BUFFER));
    EXPECT_EQ(0, memcmp(other, b.block.regs + WSTR_VIDEO_TEMPLATE, WSTR_TEMPLATE_SIZE));
    EXPECT_EQ(2, (int)b.block.regs[WSTR_INTERVAL]);
    EXPECT_EQ(0, b.block.template_writes_while_on);
    EXPECT_EQ(0, b.block.stream_address_writes_while_busy);
    EXPECT_EQ(0, b.block.count("free"));
}

TEST(WifiStreamerTest, AllocationFailureLeavesStreamOff)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.fail_alloc = true;
    EXPECT_EQ(WSTR_ERR_NO_MEMORY, b.streamer.start_video(header, 1));
    EXPECT_EQ(0, (int)b.block.regs[WSTR_CONTROL]);
    EXPECT_EQ(WSTR_ERR_NO_MEMORY, b.streamer.screenshot([](void *, const uint8_t *, int) { }, NULL));
    EXPECT_EQ(0, b.block.shot_requests);
}

struct Shot {
    int calls = 0;
    int lines = 0;
    std::vector<uint8_t> bytes;
};

static void keep_shot(void *context, const uint8_t *frame, int lines)
{
    Shot *shot = (Shot *)context;
    shot->calls++;
    shot->lines = lines;
    shot->bytes.assign(frame, frame + lines * WSTR_LINE_BYTES);
}

TEST(WifiStreamerTest, ScreenshotHandsOverFrameAsIs)
{
    Bench b;
    Shot shot;
    ASSERT_EQ(WSTR_OK, b.streamer.screenshot(keep_shot, &shot));
    EXPECT_EQ(1, shot.calls);
    EXPECT_EQ(WSTR_LINES_PAL, shot.lines);
    ASSERT_EQ((size_t)WSTR_BUFFER_SIZE, shot.bytes.size());
    for (int i = 0; i < WSTR_BUFFER_SIZE; i += 997) {
        EXPECT_EQ((int)(uint8_t)(i * 7 + 1), (int)shot.bytes[i]);
    }
    EXPECT_EQ(0u, b.block.buffers.size());
    EXPECT_EQ(0, b.block.frees_while_held);
}

TEST(WifiStreamerTest, ShortGrabIsRepeated)
{
    Bench b;
    b.block.shot_lines = { 58 };
    Shot shot;
    ASSERT_EQ(WSTR_OK, b.streamer.screenshot(keep_shot, &shot));
    EXPECT_EQ(2, b.block.shot_requests);
    EXPECT_EQ(1, shot.calls);
    EXPECT_EQ(WSTR_LINES_PAL, shot.lines);

    Bench c;
    c.block.shot_lines = { 58, 89, 12 };
    Shot none;
    EXPECT_EQ(WSTR_ERR_SHORT, c.streamer.screenshot(keep_shot, &none));
    EXPECT_EQ(WifiStreamer::shot_attempts, c.block.shot_requests);
    EXPECT_EQ(0, none.calls);
    EXPECT_EQ(0u, c.block.buffers.size());
}

TEST(WifiStreamerTest, NtscFrameHasItsOwnLineCount)
{
    Bench b;
    b.block.ntsc = true;
    Shot shot;
    ASSERT_EQ(WSTR_OK, b.streamer.screenshot(keep_shot, &shot));
    EXPECT_EQ(WSTR_LINES_NTSC, shot.lines);
    EXPECT_EQ(1, b.block.shot_requests);
    EXPECT_EQ((size_t)(WSTR_LINES_NTSC * WSTR_LINE_BYTES), shot.bytes.size());

    // More than 240 lines from an NTSC machine are not its frame.
    Bench d;
    d.block.ntsc = true;
    d.block.shot_lines = { WSTR_LINES_NTSC + 1, WSTR_LINES_PAL };
    Shot tall;
    ASSERT_EQ(WSTR_OK, d.streamer.screenshot(keep_shot, &tall));
    EXPECT_EQ(3, d.block.shot_requests);
    EXPECT_EQ(WSTR_LINES_NTSC, tall.lines);

    // 240 lines from a PAL machine are a short grab.
    Bench c;
    c.block.shot_lines = { WSTR_LINES_NTSC };
    Shot pal;
    ASSERT_EQ(WSTR_OK, c.streamer.screenshot(keep_shot, &pal));
    EXPECT_EQ(2, c.block.shot_requests);
    EXPECT_EQ(WSTR_LINES_PAL, pal.lines);
}

TEST(WifiStreamerTest, ScreenshotTimeoutKeepsBuffer)
{
    Bench b;
    b.block.shot_ticks = 100000;
    Shot shot;
    const TickType_t start = xTaskGetTickCount();
    EXPECT_EQ(WSTR_ERR_TIMEOUT, b.streamer.screenshot(keep_shot, &shot));
    const TickType_t waited = xTaskGetTickCount() - start;
    EXPECT_TRUE(waited >= pdMS_TO_TICKS(WifiStreamer::shot_timeout_ms));
    EXPECT_TRUE(waited <= pdMS_TO_TICKS(WifiStreamer::shot_timeout_ms) + 2);
    EXPECT_EQ(0, shot.calls);
    EXPECT_EQ(1u, b.block.buffers.size());
    EXPECT_EQ(0, b.block.count("free"));

    // The request is still pending, so the next caller neither allocates nor writes an address.
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.screenshot(keep_shot, &shot));
    EXPECT_EQ(1, b.block.count("alloc"));
    EXPECT_EQ(0, b.block.shot_address_writes_while_pending);

    // Once the hardware has served it, the kept buffer is freed and a new grab works.
    b.block.shot_ticks = 2;
    b.block.shot_countdown = 1;
    vTaskDelay(1);
    ASSERT_EQ(WSTR_OK, b.streamer.screenshot(keep_shot, &shot));
    EXPECT_EQ(1, shot.calls);
    EXPECT_EQ(0u, b.block.buffers.size());
    EXPECT_EQ(0, b.block.frees_while_held);
}

struct Overlap {
    std::atomic<int> inside{0};
    std::atomic<int> most{0};
    std::atomic<int> calls{0};
};

static void hold_frame(void *context, const uint8_t *frame, int lines)
{
    Overlap *o = (Overlap *)context;
    const int now = ++o->inside;
    int most = o->most;
    while ((now > most) && !o->most.compare_exchange_weak(most, now))
        ;
    // A slow HTTP client: while this caller reads, nobody may grab into its buffer.
    const uint8_t first = frame[0];
    vTaskDelay(4);
    if (frame[0] != first || lines != WSTR_LINES_PAL) {
        o->most = 99;
    }
    o->calls++;
    --o->inside;
}

TEST(WifiStreamerTest, ScreenshotLockSerialisesCallers)
{
    Bench b;
    Overlap overlap;
    std::vector<std::thread> callers;
    std::atomic<int> failures(0);
    for (int i = 0; i < 3; i++) {
        callers.push_back(std::thread([&]() {
            for (int n = 0; n < 4; n++) {
                if (b.streamer.screenshot(hold_frame, &overlap) != WSTR_OK) {
                    failures++;
                }
            }
        }));
    }
    for (auto &t : callers) {
        t.join();
    }
    EXPECT_EQ(0, (int)failures);
    EXPECT_EQ(12, (int)overlap.calls);
    EXPECT_EQ(1, (int)overlap.most);
    EXPECT_EQ(0, b.block.shot_address_writes_while_pending);
    EXPECT_EQ(0, b.block.frees_while_held);
    EXPECT_EQ(0u, b.block.buffers.size());
}

// PNG conversion

static void collect(void *context, const uint8_t *data, int length)
{
    std::vector<uint8_t> *out = (std::vector<uint8_t> *)context;
    out->insert(out->end(), data, data + length);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

// Allocation hooks: the link wraps malloc, realloc and free (see the Makefile), so that the allocations of
// write_png and of the encoder pass through here. A realloc allocates, copies and frees, as the firmware's
// does, so the old and the new block are live together. While armed, the hooks fail the allocation call
// number fail_at (once, or from then on when fail_on) and track the live and largest blocks.
extern "C" {
void *__real_malloc(size_t size);
void *__real_realloc(void *block, size_t size);
void __real_free(void *block);
}

struct AllocWatch {
    bool armed = false;
    int calls = 0;          // malloc and realloc calls since arm()
    int fail_at = 0;        // number of the first call to fail, 0 for none
    bool fail_on = false;   // whether every call after fail_at fails as well
    int failed = 0;         // calls that were failed
    int moves = 0;          // reallocs of an existing block
    size_t live = 0, peak = 0, largest = 0;
    std::map<void *, size_t> blocks;

    void arm(int at = 0, bool on = false)
    {
        calls = failed = moves = 0;
        live = peak = largest = 0;
        fail_at = at;
        fail_on = on;
        blocks.clear();
        armed = true;
    }
    void disarm() { armed = false; }
    bool inject() { return armed && ++calls && (fail_at > 0) && ((calls == fail_at) || (fail_on && calls > fail_at)) && ++failed; }
    void *add(size_t size)
    {
        void *p = __real_malloc(size);
        if (p) {
            blocks[p] = size;
            live += size;
            peak = std::max(peak, live);
            largest = std::max(largest, size);
        }
        return p;
    }
    void drop(void *p)
    {
        live -= blocks[p];
        blocks.erase(p);
        __real_free(p);
    }
};
static AllocWatch watch;

struct Armed { // disarms on leaving the scope, also when an assertion throws
    ~Armed() { watch.disarm(); }
};

extern "C" void *__wrap_malloc(size_t size)
{
    return !watch.armed ? __real_malloc(size) : watch.inject() ? NULL : watch.add(size);
}
extern "C" void __wrap_free(void *block)
{
    if (watch.armed && block && watch.blocks.count(block)) {
        watch.drop(block);
    } else {
        __real_free(block);
    }
}
extern "C" void *__wrap_realloc(void *block, size_t size)
{
    if (!watch.armed || (block && !watch.blocks.count(block))) {
        return __real_realloc(block, size);
    }
    if (watch.inject()) {
        return NULL;
    }
    void *p = watch.add(size);
    if (p && block) {
        memcpy(p, block, std::min(size, watch.blocks[block]));
        watch.drop(block);
        watch.moves++;
    }
    return p;
}

// A reader of deflate blocks with fixed or dynamic Huffman codes (RFC 1951), the ones the encoder writes.
struct Inflate {
    const std::vector<uint8_t> &in;
    std::vector<uint8_t> out;
    size_t pos;
    struct Code { int count[16]; std::vector<int> symbols; };

    explicit Inflate(const std::vector<uint8_t> &in) : in(in), pos(0) { }

    int bits(int n)
    {
        int value = 0;
        for (int i = 0; i < n; i++, pos++) {
            value |= ((pos / 8 < in.size()) ? (in[pos / 8] >> (pos & 7)) & 1 : 0) << i;
        }
        return value;
    }
    static Code code(const std::vector<int> &lengths)
    {
        Code c = { { 0 }, std::vector<int>() };
        for (int length = 1; length < 16; length++) {
            for (size_t s = 0; s < lengths.size(); s++) {
                if (lengths[s] == length) {
                    c.count[length]++;
                    c.symbols.push_back((int)s);
                }
            }
        }
        return c;
    }
    int symbol(const Code &c)
    {
        int value = 0, first = 0, index = 0;
        for (int length = 1; length < 16; length++) {
            value |= bits(1);
            if (value - first < c.count[length]) {
                return c.symbols[index + value - first];
            }
            index += c.count[length];
            first = (first + c.count[length]) << 1;
            value <<= 1;
        }
        return -1;
    }
    bool block(bool *last)
    {
        static const int order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
        *last = bits(1);
        const int type = bits(2);
        if (type == 1) {
            std::vector<int> lengths(288, 8);
            std::fill(lengths.begin() + 144, lengths.begin() + 256, 9);
            std::fill(lengths.begin() + 256, lengths.begin() + 280, 7);
            return symbols(code(lengths), code(std::vector<int>(32, 5)));
        }
        if (type != 2) {
            return false;
        }
        const int literals = bits(5) + 257, distances = bits(5) + 1, used = bits(4) + 4;
        std::vector<int> lengths(19, 0), all;
        for (int i = 0; i < used; i++) {
            lengths[order[i]] = bits(3);
        }
        const Code meta = code(lengths);
        while ((int)all.size() < literals + distances) {
            const int s = symbol(meta);
            if ((s < 0) || ((s == 16) && all.empty())) {
                return false;
            }
            const int value = (s < 16) ? s : (s == 16) ? all.back() : 0;
            const int repeat = (s < 16) ? 1 : (s == 18) ? bits(7) + 11 : (s == 17) ? bits(3) + 3 : bits(2) + 3;
            all.insert(all.end(), repeat, value);
        }
        return symbols(code(std::vector<int>(all.begin(), all.begin() + literals)),
                       code(std::vector<int>(all.begin() + literals, all.end())));
    }
    // The compressed data of a block, up to its end code.
    bool symbols(const Code &lit, const Code &dist)
    {
        for (;;) {
            const int s = symbol(lit);
            if ((s < 0) || (pos / 8 > in.size())) {
                return false;
            }
            if (s == 256) {
                return true;
            }
            if (s < 256) {
                out.push_back((uint8_t)s);
                continue;
            }
            int extra = (s < 265) || (s == 285) ? 0 : (s - 261) / 4;
            int base = 3;
            for (int i = 257; i < s; i++) {
                base += 1 << ((i < 265) ? 0 : (i - 261) / 4);
            }
            const int length = (s == 285) ? 258 : base + bits(extra);
            const int d = symbol(dist);
            if (d < 0) {
                return false;
            }
            base = 1;
            for (int i = 0; i < d; i++) {
                base += 1 << ((i < 4) ? 0 : (i - 2) / 2);
            }
            extra = (d < 4) ? 0 : (d - 2) / 2;
            const size_t distance = base + bits(extra);
            if (distance > out.size()) {
                return false;
            }
            for (int i = 0; i < length; i++) {
                out.push_back(out[out.size() - distance]);
            }
        }
    }
};

static void test_palette(uint8_t rgb[16][3])
{
    for (int i = 0; i < 16; i++) {
        rgb[i][0] = (uint8_t)(0x10 * i + 1); // red
        rgb[i][1] = (uint8_t)(0x10 * i + 2); // green
        rgb[i][2] = (uint8_t)(0x10 * i + 3); // blue
    }
}

// A PNG that write_png made of the frame has the five chunks, the palette and exactly the pixels of the frame.
static void verify_png(const std::vector<uint8_t> &png, const std::vector<uint8_t> &frame)
{
    const int lines = (int)(frame.size() / WSTR_LINE_BYTES);
    uint8_t rgb[16][3];
    test_palette(rgb);
    ASSERT_TRUE((png.size() > 8) && (memcmp(png.data(), "\x89PNG\r\n\x1a\n", 8) == 0));

    std::string names;
    std::vector<uint8_t> header, palette, data;
    for (size_t at = 8; at < png.size(); ) {
        ASSERT_TRUE(at + 12 <= png.size());
        const size_t length = be32(&png[at]);
        ASSERT_TRUE(at + 12 + length <= png.size());
        const std::string name((const char *)&png[at + 4], 4);
        std::vector<uint8_t> &part = (name == "IHDR") ? header : (name == "PLTE") ? palette : data;
        if (name != "pHYs") {
            part.insert(part.end(), png.begin() + at + 8, png.begin() + at + 8 + length);
        }
        names += name + " ";
        at += 12 + length;
    }
    EXPECT_EQ(std::string("IHDR PLTE pHYs IDAT IEND "), names);
    ASSERT_EQ((size_t)13, header.size());
    EXPECT_EQ(384u, be32(&header[0]));
    EXPECT_EQ((uint32_t)lines, be32(&header[4]));
    EXPECT_EQ(4, (int)header[8]);   // bits per pixel
    EXPECT_EQ(3, (int)header[9]);   // palette
    EXPECT_EQ(0, header[10] | header[11] | header[12]);
    ASSERT_EQ(sizeof(rgb), palette.size());
    EXPECT_EQ(0, memcmp(rgb, palette.data(), sizeof(rgb)));

    // Two bytes of zlib header before the deflate blocks.
    Inflate inflate(data);
    inflate.pos = 16;
    for (bool last = false; !last; ) {
        ASSERT_TRUE(inflate.block(&last));
    }
    ASSERT_EQ((size_t)(lines * (1 + WSTR_LINE_BYTES)), inflate.out.size());
    int wrong = 0;
    for (int y = 0; y < lines; y++) {
        const uint8_t *src = &frame[y * WSTR_LINE_BYTES];
        const uint8_t *dst = &inflate.out[y * (1 + WSTR_LINE_BYTES)];
        wrong += (dst[0] != 0);
        for (int x = 0; x < WSTR_LINE_BYTES; x++) {
            wrong += (dst[1 + x] != (uint8_t)(((src[x] & 0x0F) << 4) | (src[x] >> 4)));
        }
    }
    EXPECT_EQ(0, wrong);
}

static void check_png(const std::vector<uint8_t> &frame)
{
    uint8_t rgb[16][3];
    test_palette(rgb);
    std::vector<uint8_t> png;
    ASSERT_TRUE(WifiStreamer::write_png(collect, &png, frame.data(), (int)(frame.size() / WSTR_LINE_BYTES), rgb));
    verify_png(png, frame);
}

TEST(WifiStreamerPngTest, PalAndNtscFrames)
{
    for (int lines : { WSTR_LINES_PAL, WSTR_LINES_NTSC }) {
        std::vector<uint8_t> frame(lines * WSTR_LINE_BYTES);
        for (size_t i = 0; i < frame.size(); i++) {
            frame[i] = (uint8_t)(i * 13 + i / WSTR_LINE_BYTES);
        }
        check_png(frame);
    }
}

TEST(WifiStreamerPngTest, OneColourAndNoise)
{
    std::vector<uint8_t> frame(WSTR_LINES_PAL * WSTR_LINE_BYTES, 0x66);
    check_png(frame);
    uint32_t state = 1;
    for (size_t i = 0; i < frame.size(); i++) {
        state = state * 1664525u + 1013904223u;
        frame[i] = (uint8_t)(state >> 24);
    }
    check_png(frame);
}

// Frames for the allocation tests: a screen with repeats, noise, and a frame of 9 bit literals only.
static std::vector<uint8_t> screen_frame(int lines)
{
    std::vector<uint8_t> frame(lines * WSTR_LINE_BYTES);
    uint32_t state = 7;
    for (size_t i = 0; i < frame.size(); i++) {
        state = state * 1664525u + 1013904223u;
        const int y = (int)(i / WSTR_LINE_BYTES);
        frame[i] = (y % 8 < 4) ? (uint8_t)(0x66 + (i % 7)) : (y % 8 < 6) ? (uint8_t)(state >> 24) : frame[i - WSTR_LINE_BYTES * 2];
    }
    return frame;
}

// After the nibble swap every byte is at least 0x90, which the fixed codes write as 9 bits. The bytes are
// random, so that matches are short and rare and the output is as large as the encoder makes it.
static std::vector<uint8_t> nine_bit_frame(int lines)
{
    std::vector<uint8_t> frame(lines * WSTR_LINE_BYTES);
    uint32_t state = 1;
    for (size_t i = 0; i < frame.size(); i++) {
        state = state * 1664525u + 1013904223u;
        frame[i] = (uint8_t)((state >> 24) & 0xF0) | (uint8_t)(9 + (state >> 16) % 7);
    }
    return frame;
}

// Words of three bytes from a dictionary of 24: the encoder finds matches of length 3 that are mostly not
// longer, which is the most values per byte that it gives the token buffer, 4 per 3 bytes.
static std::vector<uint8_t> words_frame(int lines)
{
    std::vector<uint8_t> frame(lines * WSTR_LINE_BYTES), words(24 * 3);
    uint32_t state = 5;
    for (size_t i = 0; i < words.size(); i++) {
        state = state * 1664525u + 1013904223u;
        words[i] = (uint8_t)(state >> 24);
    }
    for (size_t i = 0; i < frame.size(); i++) {
        if (i % 3 == 0) {
            state = state * 1664525u + 1013904223u;
        }
        frame[i] = words[(state >> 16) % 24 * 3 + i % 3];
    }
    return frame;
}

// A failed allocation, at any call, ends in false without the sink, or in a correct PNG. Nothing leaks.
static void fail_every_allocation(bool from_then_on)
{
    const std::vector<uint8_t> frame = screen_frame(48);
    uint8_t rgb[16][3];
    test_palette(rgb);
    for (int at = 1; at < 1000; at++) {
        std::vector<uint8_t> png;
        Armed armed;
        watch.arm(at, from_then_on);
        const bool ok = WifiStreamer::write_png(collect, &png, frame.data(), 48, rgb);
        watch.disarm();
        if (watch.failed == 0) {
            ASSERT_TRUE(ok);   // the run made fewer than `at` allocations: all of them are covered
            ASSERT_TRUE(at > 10);
            verify_png(png, frame);
            return;
        }
        EXPECT_EQ(0u, watch.live);
        if (ok) {
            verify_png(png, frame);
        } else {
            EXPECT_EQ((size_t)0, png.size());
        }
    }
    ASSERT_TRUE(false);
}

TEST(WifiStreamerPngTest, AnyOneAllocationMayFail)
{
    fail_every_allocation(false);
}

TEST(WifiStreamerPngTest, AllAllocationsFromAnyOneMayFail)
{
    fail_every_allocation(true);
}

static size_t live_at_sink;
static void collect_noting_live(void *context, const uint8_t *data, int length)
{
    live_at_sink = watch.live;
    collect(context, data, length);
}

// The image of 272 lines is 52496 bytes. The encoder reserves its output once, with room for 9 bits per byte,
// and its token buffer once, so that no realloc copies either. Peak is the image, that output, the hash
// tables, the token buffer and the trees.
TEST(WifiStreamerPngTest, MemoryStaysBounded)
{
    const size_t image = WSTR_LINES_PAL * (1 + WSTR_LINE_BYTES);
    uint8_t rgb[16][3];
    test_palette(rgb);
    for (int kind = 0; kind < 3; kind++) {
        std::vector<uint8_t> frame(WSTR_LINES_PAL * WSTR_LINE_BYTES), png;
        if (kind == 0) {
            uint32_t state = 1;
            for (size_t i = 0; i < frame.size(); i++) {
                state = state * 1664525u + 1013904223u;
                frame[i] = (uint8_t)(state >> 24);
            }
        } else {
            frame = (kind == 1) ? nine_bit_frame(WSTR_LINES_PAL) : words_frame(WSTR_LINES_PAL);
        }
        Armed armed;
        watch.arm();
        ASSERT_TRUE(WifiStreamer::write_png(collect_noting_live, &png, frame.data(), WSTR_LINES_PAL, rgb));
        watch.disarm();
        verify_png(png, frame);
        EXPECT_EQ(0u, watch.live);
        EXPECT_EQ(0, watch.moves);
        EXPECT_TRUE(live_at_sink <= image + image / 8 + 2048);    // the sink allocates the response: only the PNG is left
        EXPECT_TRUE(watch.largest <= image + image / 8 + 2048);   // the output: 9 bits per byte and the chunks
        EXPECT_TRUE(watch.peak <= 150000);                        // a heap of a few hundred KB also holds the frame buffer
    }
}
