#ifndef WIFI_STREAMER_H
#define WIFI_STREAMER_H

#include <stdint.h>
#include <stdlib.h>
#include "FreeRTOS.h"
#include "semphr.h"
#include "wifi_streamer_regs.h"

// Register and buffer access of the Wi-Fi stream block of the gateware.
class WifiStreamerHardware
{
public:
    virtual ~WifiStreamerHardware() { }
    virtual uint8_t read(int reg) = 0;
    virtual void write(int reg, uint8_t value) = 0;
    // WSTR_BUFFER_SIZE bytes, word aligned; NULL when out of memory.
    virtual uint8_t *alloc_buffer() = 0;
    virtual void free_buffer(uint8_t *buffer) = 0;
    // Where the CPU reads what the hardware wrote into a buffer, past the data cache.
    virtual const uint8_t *uncached(const uint8_t *buffer) = 0;
    // A clock that also runs before the scheduler starts, and the wait between two polls of a register.
    virtual uint16_t milliseconds() = 0;
    virtual void pause() = 0;
};

class WifiStreamerRegisters : public WifiStreamerHardware
{
    volatile uint8_t *base;
public:
    WifiStreamerRegisters(volatile uint8_t *base) : base(base) { }
    uint8_t read(int reg) { return base[reg]; }
    void write(int reg, uint8_t value) { base[reg] = value; }
    uint8_t *alloc_buffer() { return (uint8_t *)malloc(WSTR_BUFFER_SIZE); } // the heap aligns to 8 bytes
    void free_buffer(uint8_t *buffer) { free(buffer); }
    // Bit 31 selects the uncached view of memory, as for the USB network receive buffers.
    const uint8_t *uncached(const uint8_t *buffer) { return (const uint8_t *)(((uintptr_t)buffer) | 0x80000000u); }
    uint16_t milliseconds();
    void pause();
};

typedef enum {
    WSTR_OK = 0,
    WSTR_ERR_ACTIVE,     // the stream is already on
    WSTR_ERR_BUSY,       // the hardware still holds a buffer after the time limit
    WSTR_ERR_NO_MEMORY,
    WSTR_ERR_TIMEOUT,    // a screenshot did not complete in time; its buffer is kept
    WSTR_ERR_SHORT,      // every attempt of a screenshot ended early
} wstr_result_t;

class WifiStreamer
{
    WifiStreamerHardware *hw;
    SemaphoreHandle_t stream_lock;  // control register, templates and the stream buffer
    SemaphoreHandle_t shot_lock;    // one screenshot at a time
    uint8_t *video_buffer;          // given to the hardware; freed once it reports the buffer idle
    uint8_t *kept_shot_buffer;      // of a grab that timed out; freed once register 82 reads 0

    bool wait_clear(int reg, uint8_t mask, int ms);
    void write32(int reg, uint32_t value);
    bool release_video_buffer();
public:
    // Line time left free after each video packet, in halves of its time. Audio and CPU packets
    // go first without it, and with it a picture of more than about 4 kB takes longer than a VIC frame.
    static const uint8_t default_pause = 0;
    // A stream that is switched off first sends the rest of its frame or its queued packets,
    // which takes longer when other traffic shares the line.
    static const int release_timeout_ms = 500;
    static const int shot_timeout_ms = 100;
    static const int shot_attempts = 3;

    WifiStreamer(WifiStreamerHardware *hw);
    ~WifiStreamer();

    // Switches both streams off and waits until the hardware has released its buffers, as it
    // keeps running across a restart of the CPU. False when it still holds one.
    bool init();

    // Switches both streams off and waits for the busy bits and a pending grab to clear, for at most
    // release_timeout_ms. False when the block is still busy. Needs no scheduler.
    static bool stop_hardware(WifiStreamerHardware *hw);

    wstr_result_t start_video(const uint8_t header[WSTR_TEMPLATE_SIZE], int interval, bool packbits);
    wstr_result_t stop_video();
    wstr_result_t start_audio(const uint8_t header[WSTR_TEMPLATE_SIZE], bool half_rate, bool mulaw);
    wstr_result_t stop_audio();
    bool video_on();
    bool audio_on();

    // Grabs one complete frame and hands it to the consumer while the lock is held, so the
    // buffer is not written while it is read. The frame has `lines` lines of WSTR_LINE_BYTES.
    typedef void (*frame_consumer_t)(void *context, const uint8_t *frame, int lines);
    wstr_result_t screenshot(frame_consumer_t consumer, void *context);

    static int frame_lines(bool ntsc) { return ntsc ? WSTR_LINES_NTSC : WSTR_LINES_PAL; }

    // A frame as a BMP file: 4 bits per pixel, rows bottom-up, the palette as colour table.
    static const int bmp_header_size = 14 + 40 + 16 * 4;
    static int bmp_size(int lines) { return bmp_header_size + lines * WSTR_LINE_BYTES; }
    typedef void (*byte_sink_t)(void *context, const uint8_t *data, int length);
    static void write_bmp(byte_sink_t sink, void *context, const uint8_t *frame, int lines, const uint8_t rgb[16][3]);
};

// Present when the FPGA reports CAPAB_WIFI_STREAM, otherwise NULL.
extern WifiStreamer *wifiStreamer;

#endif
