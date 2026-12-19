// io/network/wifi_streamer.cc against a fake of the Wi-Fi stream block. The fake records every
// register write, allocation and free, and moves its busy bits on as vTaskDelay counts ticks,
// so each rule of the register interface is checked at the moment it matters.
#include "host_test/host_test.h"
#include "wifi_streamer.h"
#include "task.h"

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
    std::map<uint32_t, uint8_t *> buffers;   // alive, by the address the hardware sees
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

    FakeBlock() : stop_ticks(3), audio_stop_ticks(3), shot_ticks(2), ntsc(false), fail_alloc(false), busy_countdown(never), audio_countdown(never),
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
    }

    uint32_t reg32(int reg)
    {
        return regs[reg] | (regs[reg + 1] << 8) | (regs[reg + 2] << 16) | ((uint32_t)regs[reg + 3] << 24);
    }
    bool video_busy() { return regs[WSTR_STATUS] & WSTR_STAT_VIDEO_BUSY; }
    bool audio_busy() { return regs[WSTR_STATUS] & WSTR_STAT_AUDIO_BUSY; }
    bool shot_pending() { return regs[WSTR_SHOT] & 1; }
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

    void free_buffer(uint8_t *b)
    {
        std::lock_guard<std::recursive_mutex> lock(m);
        events.push_back("free");
        const uint32_t address = (uint32_t)(uintptr_t)b;
        if (((address == reg32(WSTR_STREAM_BUFFER)) && video_busy()) ||
            ((address == reg32(WSTR_SHOT_BUFFER)) && shot_pending())) {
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
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.start_video(header, 1, true));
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

TEST(WifiStreamerTest, VideoStartWritesTemplateBufferAndControl)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 0x30);
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 8, true));
    for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
        EXPECT_EQ((int)header[i], (int)b.block.regs[WSTR_VIDEO_TEMPLATE + i]);
    }
    ASSERT_EQ(1u, b.block.buffers.size());
    EXPECT_EQ(b.block.buffers.begin()->first, b.block.reg32(WSTR_STREAM_BUFFER));
    EXPECT_EQ(8, (int)b.block.regs[WSTR_INTERVAL]);
    EXPECT_EQ((int)WifiStreamer::default_pause, (int)b.block.regs[WSTR_PAUSE]);
    EXPECT_EQ(WSTR_CTRL_VIDEO_ON | WSTR_CTRL_PACKBITS, (int)b.block.regs[WSTR_CONTROL]);
    // The control register is written last, once everything it points at is in place.
    EXPECT_EQ(std::string("W80=03"), b.block.events.back());

    EXPECT_EQ(WSTR_OK, b.streamer.stop_video());
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1, false));
    EXPECT_EQ((int)WSTR_CTRL_VIDEO_ON, (int)b.block.regs[WSTR_CONTROL]);
}

TEST(WifiStreamerTest, AudioStartSetsFormatWithStartBit)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 0x50);
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(header, true, true));
    for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
        EXPECT_EQ((int)header[i], (int)b.block.regs[WSTR_AUDIO_TEMPLATE + i]);
    }
    EXPECT_EQ(WSTR_CTRL_AUDIO_ON | WSTR_CTRL_HALF_RATE | WSTR_CTRL_MULAW, (int)b.block.regs[WSTR_CONTROL]);
    EXPECT_EQ(0, b.block.count("alloc"));
    EXPECT_EQ(WSTR_OK, b.streamer.stop_audio());
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(header, false, false));
    EXPECT_EQ((int)WSTR_CTRL_AUDIO_ON, (int)b.block.regs[WSTR_CONTROL]);
}

TEST(WifiStreamerTest, AudioRestartWaitsForQueuedPackets)
{
    Bench b;
    uint8_t first[WSTR_TEMPLATE_SIZE], second[WSTR_TEMPLATE_SIZE];
    header_of(first, 0x10);
    header_of(second, 0x90);
    b.block.audio_stop_ticks = 6;
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, true, false));
    // A stop whose packets drain in time answers once they have left.
    EXPECT_EQ(WSTR_OK, b.streamer.stop_audio());
    EXPECT_FALSE(b.block.audio_busy());

    // Packets still queued when the restart comes: it waits for them before the template.
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, true, false));
    b.block.write(WSTR_CONTROL, b.block.regs[WSTR_CONTROL] & ~WSTR_CTRL_AUDIO_ON);
    EXPECT_TRUE(b.block.audio_busy());
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(second, false, true));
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
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, false, false));
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.stop_audio());
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.start_audio(second, false, false));
    EXPECT_EQ(0, b.block.template_writes_while_on);
    EXPECT_EQ((int)first[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
    EXPECT_EQ(0, (int)(b.block.regs[WSTR_CONTROL] & WSTR_CTRL_AUDIO_ON));

    // Once the queue has drained, the next start goes through.
    b.block.audio_countdown = 2;
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(second, false, false));
    EXPECT_EQ((int)second[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
}

TEST(WifiStreamerTest, TemplateWriteRefusedWhileStreamOn)
{
    Bench b;
    uint8_t first[WSTR_TEMPLATE_SIZE], second[WSTR_TEMPLATE_SIZE];
    header_of(first, 0x10);
    header_of(second, 0x90);
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(first, 1, true));
    ASSERT_EQ(WSTR_OK, b.streamer.start_audio(first, false, false));
    EXPECT_EQ(WSTR_ERR_ACTIVE, b.streamer.start_video(second, 1, true));
    EXPECT_EQ(WSTR_ERR_ACTIVE, b.streamer.start_audio(second, false, false));
    EXPECT_EQ(0, b.block.template_writes_while_on);
    EXPECT_EQ((int)first[0], (int)b.block.regs[WSTR_VIDEO_TEMPLATE]);
    EXPECT_EQ((int)first[0], (int)b.block.regs[WSTR_AUDIO_TEMPLATE]);
    EXPECT_EQ(1, b.block.count("alloc"));
    EXPECT_EQ(0, b.block.stream_address_writes_while_busy);
}

TEST(WifiStreamerTest, StopFreesBufferOnlyAfterBusyClears)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.stop_ticks = 5;
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1, true));
    EXPECT_EQ(WSTR_OK, b.streamer.stop_video());
    EXPECT_EQ(0, b.block.frees_while_held);
    EXPECT_EQ(1, b.block.count("free"));
    EXPECT_EQ(0u, b.block.buffers.size());
    EXPECT_EQ(0, (int)(b.block.regs[WSTR_CONTROL] & WSTR_CTRL_VIDEO_ON));
}

TEST(WifiStreamerTest, StopTimeoutKeepsBufferUntilHardwareLetsGo)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.stop_ticks = 100000;
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1, true));
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.stop_video());
    EXPECT_EQ(1u, b.block.buffers.size());
    EXPECT_EQ(0, b.block.count("free"));

    // A new start waits for the same release, and neither allocates nor writes an address.
    EXPECT_EQ(WSTR_ERR_BUSY, b.streamer.start_video(header, 1, true));
    EXPECT_EQ(1, b.block.count("alloc"));
    EXPECT_EQ(0, b.block.stream_address_writes_while_busy);

    b.block.busy_countdown = 2;
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1, true));
    EXPECT_EQ(1, b.block.count("free"));
    EXPECT_EQ(1u, b.block.buffers.size());
    EXPECT_EQ(0, b.block.frees_while_held);
}

TEST(WifiStreamerTest, AllocationFailureLeavesStreamOff)
{
    Bench b;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    b.block.fail_alloc = true;
    EXPECT_EQ(WSTR_ERR_NO_MEMORY, b.streamer.start_video(header, 1, true));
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

TEST(WifiStreamerTest, EarlyEndStatusIsClearedBeforeEachGrabAndVideoStart)
{
    Bench b;
    b.block.shot_lines = { 58 };
    Shot shot;
    ASSERT_EQ(WSTR_OK, b.streamer.screenshot(keep_shot, &shot));
    EXPECT_EQ(2, b.block.shot_requests);
    EXPECT_EQ(0, b.block.regs[WSTR_STATUS] & WSTR_STAT_SHORT);

    b.block.regs[WSTR_STATUS] |= WSTR_STAT_SHORT;
    uint8_t header[WSTR_TEMPLATE_SIZE];
    header_of(header, 1);
    ASSERT_EQ(WSTR_OK, b.streamer.start_video(header, 1, true));
    EXPECT_EQ(0, b.block.regs[WSTR_STATUS] & WSTR_STAT_SHORT);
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

// BMP conversion

static void collect(void *context, const uint8_t *data, int length)
{
    std::vector<uint8_t> *out = (std::vector<uint8_t> *)context;
    out->insert(out->end(), data, data + length);
}

static uint32_t le(const std::vector<uint8_t> &v, int at, int bytes)
{
    uint32_t value = 0;
    for (int i = bytes - 1; i >= 0; i--) {
        value = (value << 8) | v[at + i];
    }
    return value;
}

static void check_bmp(int lines)
{
    std::vector<uint8_t> frame(lines * WSTR_LINE_BYTES);
    for (size_t i = 0; i < frame.size(); i++) {
        frame[i] = (uint8_t)(i * 13 + i / WSTR_LINE_BYTES);
    }
    uint8_t rgb[16][3];
    for (int i = 0; i < 16; i++) {
        rgb[i][0] = (uint8_t)(0x10 * i + 1); // red
        rgb[i][1] = (uint8_t)(0x10 * i + 2); // green
        rgb[i][2] = (uint8_t)(0x10 * i + 3); // blue
    }
    std::vector<uint8_t> bmp;
    WifiStreamer::write_bmp(collect, &bmp, frame.data(), lines, rgb);

    ASSERT_EQ((size_t)WifiStreamer::bmp_size(lines), bmp.size());
    EXPECT_EQ('B', (char)bmp[0]);
    EXPECT_EQ('M', (char)bmp[1]);
    EXPECT_EQ((uint32_t)bmp.size(), le(bmp, 2, 4));
    EXPECT_EQ(118u, le(bmp, 10, 4));
    EXPECT_EQ(40u, le(bmp, 14, 4));
    EXPECT_EQ(384u, le(bmp, 18, 4));
    EXPECT_EQ((uint32_t)lines, le(bmp, 22, 4)); // positive: bottom-up
    EXPECT_EQ(1u, le(bmp, 26, 2));
    EXPECT_EQ(4u, le(bmp, 28, 2));
    EXPECT_EQ(0u, le(bmp, 30, 4));               // no compression
    EXPECT_EQ((uint32_t)(lines * 192), le(bmp, 34, 4));
    EXPECT_EQ(16u, le(bmp, 46, 4));
    for (int i = 0; i < 16; i++) {
        EXPECT_EQ((int)rgb[i][2], (int)bmp[54 + 4 * i]);
        EXPECT_EQ((int)rgb[i][1], (int)bmp[55 + 4 * i]);
        EXPECT_EQ((int)rgb[i][0], (int)bmp[56 + 4 * i]);
        EXPECT_EQ(0, (int)bmp[57 + 4 * i]);
    }
    // The first stored row is the bottom line, and the left pixel moves to the high nibble.
    for (int row = 0; row < lines; row++) {
        const uint8_t *src = &frame[(lines - 1 - row) * WSTR_LINE_BYTES];
        const uint8_t *dst = &bmp[118 + row * WSTR_LINE_BYTES];
        for (int x = 0; x < WSTR_LINE_BYTES; x++) {
            if (dst[x] != (uint8_t)(((src[x] & 0x0F) << 4) | (src[x] >> 4))) {
                EXPECT_EQ((int)(uint8_t)(((src[x] & 0x0F) << 4) | (src[x] >> 4)), (int)dst[x]);
                return;
            }
        }
    }
}

TEST(WifiStreamerBmpTest, PalFrame)
{
    check_bmp(WSTR_LINES_PAL);
}

TEST(WifiStreamerBmpTest, NtscFrame)
{
    check_bmp(WSTR_LINES_NTSC);
}
