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
    // WSTR_RING_SIZE + WSTR_RING_ALIGN bytes, so that an aligned ring fits; NULL when out of memory.
    virtual uint8_t *alloc_ring() = 0;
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
    uint8_t *alloc_ring() { return (uint8_t *)malloc(WSTR_RING_SIZE + WSTR_RING_ALIGN); }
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

typedef enum {
    WSTR_CHANNELS_AUTO = 0,  // one channel while left and right are practically the same
    WSTR_CHANNELS_STEREO,
    WSTR_CHANNELS_MONO,
} wstr_channels_t;

class WifiStreamer
{
    WifiStreamerHardware *hw;
    SemaphoreHandle_t stream_lock;  // control register, templates and the ring
    SemaphoreHandle_t shot_lock;    // one screenshot at a time
    uint8_t *video_ring;            // as allocated; freed once the hardware reports the ring idle
    uint8_t *kept_shot_buffer;      // of a grab that timed out; freed once register 82 reads 0

    bool wait_clear(int reg, uint8_t mask, int ms);
    void write32(int reg, uint32_t value);
    bool release_video_ring();
public:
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

    wstr_result_t start_video(const uint8_t header[WSTR_TEMPLATE_SIZE], int interval);
    wstr_result_t stop_video();
    wstr_result_t start_audio(const uint8_t header[WSTR_TEMPLATE_SIZE], wstr_channels_t channels, bool half_rate);
    wstr_result_t stop_audio();
    bool video_on();
    bool audio_on();

    // Grabs one complete frame and hands it to the consumer while the lock is held, so the
    // buffer is not written while it is read. The frame has `lines` lines of WSTR_LINE_BYTES.
    typedef void (*frame_consumer_t)(void *context, const uint8_t *frame, int lines);
    wstr_result_t screenshot(frame_consumer_t consumer, void *context);

    static int frame_lines(bool ntsc) { return ntsc ? WSTR_LINES_NTSC : WSTR_LINES_PAL; }

    // A frame as a PNG file: 4 bits per pixel, with the palette. False when out of memory.
    typedef void (*byte_sink_t)(void *context, const uint8_t *data, int length);
    static bool write_png(byte_sink_t sink, void *context, const uint8_t *frame, int lines, const uint8_t rgb[16][3]);
};

// Present when the FPGA reports CAPAB_WIFI_STREAM, otherwise NULL.
extern WifiStreamer *wifiStreamer;

#endif
