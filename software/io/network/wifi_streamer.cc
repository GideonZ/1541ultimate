#include "wifi_streamer.h"
#include "task.h"
#include "mps_png.h"
#include <stdlib.h>
#include <string.h>

const int WifiStreamer::release_timeout_ms;
const int WifiStreamer::shot_timeout_ms;
const int WifiStreamer::shot_attempts;

WifiStreamer::WifiStreamer(WifiStreamerHardware *hw) : hw(hw)
{
    stream_lock = xSemaphoreCreateMutex();
    shot_lock = xSemaphoreCreateMutex();
    video_ring = NULL;
    kept_shot_buffer = NULL;
}

WifiStreamer::~WifiStreamer()
{
    vSemaphoreDelete(stream_lock);
    vSemaphoreDelete(shot_lock);
}

bool WifiStreamer::wait_clear(int reg, uint8_t mask, int ms)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t limit = pdMS_TO_TICKS(ms) + 1;
    while (hw->read(reg) & mask) {
        if ((xTaskGetTickCount() - start) > limit) {
            return false;
        }
        vTaskDelay(1);
    }
    return true;
}

void WifiStreamer::write32(int reg, uint32_t value)
{
    for (int i = 0; i < 4; i++) {
        hw->write(reg + i, (uint8_t)(value >> (8 * i)));
    }
}

// Called with the video stream off. Waits until the hardware has finished with the ring,
// then frees it. Without a ring the wait still matters: after a restart of the CPU, the
// hardware may still write to the address it was given before.
bool WifiStreamer::release_video_ring()
{
    if (!wait_clear(WSTR_STATUS, WSTR_STAT_VIDEO_BUSY, release_timeout_ms)) {
        return false;
    }
    if (video_ring) {
        hw->free_buffer(video_ring);
        video_ring = NULL;
    }
    return true;
}

bool WifiStreamer::stop_hardware(WifiStreamerHardware *hw)
{
    hw->write(WSTR_CONTROL, 0);
    const uint16_t start = hw->milliseconds();
    while ((hw->read(WSTR_STATUS) & (WSTR_STAT_VIDEO_BUSY | WSTR_STAT_AUDIO_BUSY)) || (hw->read(WSTR_SHOT) & 1)) {
        if ((uint16_t)(hw->milliseconds() - start) >= release_timeout_ms) {
            return false;
        }
        hw->pause();
    }
    return true;
}

bool WifiStreamer::init()
{
    xSemaphoreTake(stream_lock, portMAX_DELAY);
    xSemaphoreTake(shot_lock, portMAX_DELAY);
    const bool idle = stop_hardware(hw);
    xSemaphoreGive(shot_lock);
    xSemaphoreGive(stream_lock);
    return idle;
}

wstr_result_t WifiStreamer::start_video(const uint8_t header[WSTR_TEMPLATE_SIZE], int interval)
{
    wstr_result_t result = WSTR_OK;
    xSemaphoreTake(stream_lock, portMAX_DELAY);
    const uint8_t control = hw->read(WSTR_CONTROL);
    if (control & WSTR_CTRL_VIDEO_ON) {
        result = WSTR_ERR_ACTIVE;
    } else if (!release_video_ring()) {
        result = WSTR_ERR_BUSY;
    } else if (!(video_ring = hw->alloc_ring(WSTR_RING_SIZE + WSTR_RING_ALIGN))) {
        result = WSTR_ERR_NO_MEMORY;
    } else {
        for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
            hw->write(WSTR_VIDEO_TEMPLATE + i, header[i]);
        }
        const uint32_t ring = (uint32_t)(uintptr_t)video_ring;
        write32(WSTR_STREAM_BUFFER, (ring + WSTR_RING_ALIGN - 1) & ~(uint32_t)(WSTR_RING_ALIGN - 1));
        hw->write(WSTR_INTERVAL, (uint8_t)interval);
        hw->write(WSTR_STATUS, 0); // clears WSTR_STAT_SHORT of earlier grabs
        hw->write(WSTR_CONTROL, control | WSTR_CTRL_VIDEO_ON);
    }
    xSemaphoreGive(stream_lock);
    return result;
}

wstr_result_t WifiStreamer::stop_video()
{
    xSemaphoreTake(stream_lock, portMAX_DELAY);
    const uint8_t control = hw->read(WSTR_CONTROL);
    if (control & WSTR_CTRL_VIDEO_ON) {
        hw->write(WSTR_CONTROL, control & ~WSTR_CTRL_VIDEO_ON);
    }
    // The hardware ends with a complete frame. A ring it still holds after the time limit
    // stays allocated, and the next start or stop frees it once the hardware lets go.
    const bool released = release_video_ring();
    xSemaphoreGive(stream_lock);
    return released ? WSTR_OK : WSTR_ERR_BUSY;
}

wstr_result_t WifiStreamer::start_audio(const uint8_t header[WSTR_TEMPLATE_SIZE], wstr_channels_t channels, bool half_rate)
{
    wstr_result_t result = WSTR_OK;
    xSemaphoreTake(stream_lock, portMAX_DELAY);
    uint8_t control = hw->read(WSTR_CONTROL);
    if (control & WSTR_CTRL_AUDIO_ON) {
        result = WSTR_ERR_ACTIVE;
    } else if (!wait_clear(WSTR_STATUS, WSTR_STAT_AUDIO_BUSY, release_timeout_ms)) {
        // Queued audio packets still take their header from the template.
        result = WSTR_ERR_BUSY;
    } else {
        for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
            hw->write(WSTR_AUDIO_TEMPLATE + i, header[i]);
        }
        // The hardware takes tolerance, mode and rate over when audio starts.
        hw->write(WSTR_AUDIO_TOLERANCE, WSTR_TOLERANCE_DEFAULT);
        control &= ~(WSTR_CTRL_MONO | WSTR_CTRL_STEREO | WSTR_CTRL_HALF_RATE);
        if (channels == WSTR_CHANNELS_MONO) {
            control |= WSTR_CTRL_MONO;
        } else if (channels == WSTR_CHANNELS_STEREO) {
            control |= WSTR_CTRL_STEREO;
        }
        if (half_rate) {
            control |= WSTR_CTRL_HALF_RATE;
        }
        hw->write(WSTR_CONTROL, control | WSTR_CTRL_AUDIO_ON);
    }
    xSemaphoreGive(stream_lock);
    return result;
}

wstr_result_t WifiStreamer::stop_audio()
{
    xSemaphoreTake(stream_lock, portMAX_DELAY);
    const uint8_t control = hw->read(WSTR_CONTROL);
    if (control & WSTR_CTRL_AUDIO_ON) {
        hw->write(WSTR_CONTROL, control & ~WSTR_CTRL_AUDIO_ON);
    }
    // The hardware sends its queued packets first. Still busy after the time limit, the
    // next start waits for the same bit.
    const bool released = wait_clear(WSTR_STATUS, WSTR_STAT_AUDIO_BUSY, release_timeout_ms);
    xSemaphoreGive(stream_lock);
    return released ? WSTR_OK : WSTR_ERR_BUSY;
}

bool WifiStreamer::video_on()
{
    return (hw->read(WSTR_CONTROL) & WSTR_CTRL_VIDEO_ON) != 0;
}

bool WifiStreamer::audio_on()
{
    return (hw->read(WSTR_CONTROL) & WSTR_CTRL_AUDIO_ON) != 0;
}

wstr_result_t WifiStreamer::screenshot(frame_consumer_t consumer, void *context)
{
    xSemaphoreTake(shot_lock, portMAX_DELAY);

    // A request cannot be withdrawn. Until the hardware has served it, its buffer stays
    // allocated and no other address may be written.
    if (hw->read(WSTR_SHOT) & 1) {
        xSemaphoreGive(shot_lock);
        return WSTR_ERR_BUSY;
    }
    if (kept_shot_buffer) {
        hw->free_buffer(kept_shot_buffer);
        kept_shot_buffer = NULL;
    }

    uint8_t *buffer = hw->alloc_buffer();
    if (!buffer) {
        xSemaphoreGive(shot_lock);
        return WSTR_ERR_NO_MEMORY;
    }

    wstr_result_t result = WSTR_ERR_SHORT;
    for (int attempt = 0; attempt < shot_attempts; attempt++) {
        write32(WSTR_SHOT_BUFFER, (uint32_t)(uintptr_t)buffer);
        hw->write(WSTR_STATUS, 0); // clears WSTR_STAT_SHORT, so that it tells about this grab
        hw->write(WSTR_SHOT, 1);
        if (!wait_clear(WSTR_SHOT, 1, shot_timeout_ms)) {
            kept_shot_buffer = buffer;
            xSemaphoreGive(shot_lock);
            return WSTR_ERR_TIMEOUT;
        }
        // A grab that ended early reports fewer lines than the frame has.
        const int lines = hw->read(WSTR_SHOT_LINES) | (hw->read(WSTR_SHOT_LINES + 1) << 8);
        const int full = frame_lines((hw->read(WSTR_STATUS) & WSTR_STAT_NTSC) != 0);
        if (lines == full) {
            consumer(context, hw->uncached(buffer), lines);
            result = WSTR_OK;
            break;
        }
    }
    hw->free_buffer(buffer);
    xSemaphoreGive(shot_lock);
    return result;
}

bool WifiStreamer::write_png(byte_sink_t sink, void *context, const uint8_t *frame, int lines, const uint8_t rgb[16][3])
{
    // The encoder takes one filter byte before each line, and 0 is no filter.
    uint8_t *image = (uint8_t *)malloc(lines * (1 + WSTR_LINE_BYTES));
    if (!image) {
        return false;
    }
    // The frame has the left pixel of each byte in the low nibble, PNG in the high one. It is in uncached
    // memory, where every byte read is a bus access, so it is read as words from a word aligned buffer.
    const uint32_t *src = (const uint32_t *)frame;
    uint8_t *dst = image;
    for (int y = 0; y < lines; y++) {
        *dst++ = 0;
        for (int x = 0; x < WSTR_LINE_BYTES / 4; x++) {
            const uint32_t w = *src++;
            const uint32_t swapped = ((w << 4) & 0xF0F0F0F0u) | ((w >> 4) & 0x0F0F0F0Fu);
            memcpy(dst, &swapped, 4); // a line is 193 bytes, so dst is not aligned
            dst += 4;
        }
    }

    LodePNGState state;
    lodepng_state_init(&state);
    state.info_png.color.colortype = LCT_PALETTE;
    state.info_png.color.bitdepth = 4;
    // Encode time and memory matter more here than a few KB of file size: predefined Huffman codes in small
    // blocks, a small hash table and a short search. The window of 512 bytes spans two lines of the picture.
    state.encoder.zlibsettings.btype = 1;
    state.encoder.zlibsettings.blocksize = 1024;
    state.encoder.zlibsettings.hashsize = 4096;
    state.encoder.zlibsettings.matchinsert = 4;
    state.encoder.zlibsettings.maxchain = 8;
    state.encoder.zlibsettings.windowsize = 512;
    state.encoder.zlibsettings.nicematch = 32;
    state.encoder.zlibsettings.lazymatching = 0;
    unsigned error = 0;
    for (int i = 0; (i < 16) && !error; i++) {
        error = lodepng_palette_add(&state.info_png.color, rgb[i][0], rgb[i][1], rgb[i][2], 255);
    }
    unsigned char *png = NULL;
    size_t size = 0;
    if (!error) {
        error = lodepng_encode_mps(&png, &size, image, WSTR_LINE_BYTES * 2, lines, &state);
    }
    // The response is allocated by the sink: release the image first.
    free(image);
    lodepng_state_cleanup(&state);
    if (!error) {
        sink(context, png, (int)size);
    }
    free(png);
    return !error;
}
