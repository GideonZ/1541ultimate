#include "wifi_streamer.h"
#include "task.h"
#include <string.h>

const uint8_t WifiStreamer::default_pause;
const int WifiStreamer::release_timeout_ms;
const int WifiStreamer::shot_timeout_ms;
const int WifiStreamer::shot_attempts;
const int WifiStreamer::bmp_header_size;

WifiStreamer::WifiStreamer(WifiStreamerHardware *hw) : hw(hw)
{
    stream_lock = xSemaphoreCreateMutex();
    shot_lock = xSemaphoreCreateMutex();
    video_buffer = NULL;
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

// Called with the video stream off. Waits until the hardware has finished with the stream
// buffer, then frees it. Without a buffer the wait still matters: after a restart of the
// CPU, the hardware may still write to the address it was given before.
bool WifiStreamer::release_video_buffer()
{
    if (!wait_clear(WSTR_STATUS, WSTR_STAT_VIDEO_BUSY, release_timeout_ms)) {
        return false;
    }
    if (video_buffer) {
        hw->free_buffer(video_buffer);
        video_buffer = NULL;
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

wstr_result_t WifiStreamer::start_video(const uint8_t header[WSTR_TEMPLATE_SIZE], int interval, bool packbits)
{
    wstr_result_t result = WSTR_OK;
    xSemaphoreTake(stream_lock, portMAX_DELAY);
    uint8_t control = hw->read(WSTR_CONTROL);
    if (control & WSTR_CTRL_VIDEO_ON) {
        result = WSTR_ERR_ACTIVE;
    } else if (!release_video_buffer()) {
        result = WSTR_ERR_BUSY;
    } else if (!(video_buffer = hw->alloc_buffer())) {
        result = WSTR_ERR_NO_MEMORY;
    } else {
        for (int i = 0; i < WSTR_TEMPLATE_SIZE; i++) {
            hw->write(WSTR_VIDEO_TEMPLATE + i, header[i]);
        }
        write32(WSTR_STREAM_BUFFER, (uint32_t)(uintptr_t)video_buffer);
        hw->write(WSTR_INTERVAL, (uint8_t)interval);
        hw->write(WSTR_PAUSE, default_pause);
        hw->write(WSTR_STATUS, 0); // clears WSTR_STAT_SHORT of earlier grabs
        control &= ~WSTR_CTRL_PACKBITS;
        if (packbits) {
            control |= WSTR_CTRL_PACKBITS;
        }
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
    // The hardware ends with a complete frame. A buffer it still holds after the time limit
    // stays allocated, and the next start or stop frees it once the hardware lets go.
    const bool released = release_video_buffer();
    xSemaphoreGive(stream_lock);
    return released ? WSTR_OK : WSTR_ERR_BUSY;
}

wstr_result_t WifiStreamer::start_audio(const uint8_t header[WSTR_TEMPLATE_SIZE], bool half_rate, bool mulaw)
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
        // The format bits take effect when audio starts, so they go in with the start bit.
        control &= ~(WSTR_CTRL_HALF_RATE | WSTR_CTRL_MULAW);
        if (half_rate) {
            control |= WSTR_CTRL_HALF_RATE;
        }
        if (mulaw) {
            control |= WSTR_CTRL_MULAW;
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
        if ((lines >= full) && (lines <= WSTR_LINES_PAL)) {
            consumer(context, hw->uncached(buffer), lines);
            result = WSTR_OK;
            break;
        }
    }
    hw->free_buffer(buffer);
    xSemaphoreGive(shot_lock);
    return result;
}

static void put_le(uint8_t *p, uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; i++) {
        p[i] = (uint8_t)(value >> (8 * i));
    }
}

void WifiStreamer::write_bmp(byte_sink_t sink, void *context, const uint8_t *frame, int lines, const uint8_t rgb[16][3])
{
    uint8_t header[bmp_header_size];
    memset(header, 0, sizeof(header));
    header[0] = 'B';
    header[1] = 'M';
    put_le(header + 2, bmp_size(lines), 4);
    put_le(header + 10, bmp_header_size, 4);    // offset of the pixels
    put_le(header + 14, 40, 4);                 // size of BITMAPINFOHEADER
    put_le(header + 18, WSTR_LINE_BYTES * 2, 4); // width
    put_le(header + 22, lines, 4);              // positive height: rows bottom-up
    put_le(header + 26, 1, 2);                  // planes
    put_le(header + 28, 4, 2);                  // bits per pixel
    put_le(header + 34, lines * WSTR_LINE_BYTES, 4);
    put_le(header + 46, 16, 4);                 // colours used
    put_le(header + 50, 16, 4);                 // important colours
    for (int i = 0; i < 16; i++) {
        uint8_t *entry = header + 54 + 4 * i;   // blue, green, red, zero
        entry[0] = rgb[i][2];
        entry[1] = rgb[i][1];
        entry[2] = rgb[i][0];
    }
    sink(context, header, sizeof(header));

    // The frame has the left pixel of each byte in the low nibble, BMP in the high one.
    // 192 bytes per row is a multiple of 4, so the rows need no padding.
    uint8_t row[WSTR_LINE_BYTES];
    for (int y = lines - 1; y >= 0; y--) {
        const uint8_t *src = frame + y * WSTR_LINE_BYTES;
        for (int x = 0; x < WSTR_LINE_BYTES; x++) {
            const uint8_t b = src[x];
            row[x] = (uint8_t)((b << 4) | (b >> 4));
        }
        sink(context, row, sizeof(row));
    }
}
