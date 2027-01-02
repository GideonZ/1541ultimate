/*
 * Host test of the PNG encoder (mps_png.cc) as the printer and the screenshot use it. Printer pages of the
 * real size and depths, encoded with the settings of MpsPrinter::SetColorMode, have a fixed file size and
 * CRC-32, so that a change of the encoder cannot alter a printer file unnoticed. A failed allocation ends in
 * an error, and two encodes at the same time give what each gives alone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <algorithm>
#include <map>
#include <thread>
#include <vector>
#include "mps_png.h"

static int failures = 0;
static int checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// The link wraps malloc, realloc and free (see the Makefile). While armed, the allocation call number fail_at
// fails, and so does every later one when fail_on. A realloc allocates, copies and frees, as the firmware's does.
extern "C" {
void *__real_malloc(size_t size);
void *__real_realloc(void *block, size_t size);
void __real_free(void *block);
}
static bool armed = false, fail_on = false;
static int calls = 0, fail_at = 0, injected = 0;
static std::map<void *, size_t> blocks;

static bool inject()
{
    calls++;
    if ((fail_at > 0) && ((calls == fail_at) || (fail_on && (calls > fail_at)))) {
        injected++;
        return true;
    }
    return false;
}
extern "C" void *__wrap_malloc(size_t size)
{
    if (!armed) {
        return __real_malloc(size);
    }
    void *p = inject() ? NULL : __real_malloc(size);
    if (p) {
        blocks[p] = size;
    }
    return p;
}
extern "C" void __wrap_free(void *block)
{
    if (armed) {
        blocks.erase(block);
    }
    __real_free(block);
}
extern "C" void *__wrap_realloc(void *block, size_t size)
{
    if (!armed || (block && !blocks.count(block))) {
        return __real_realloc(block, size);
    }
    void *p = inject() ? NULL : __real_malloc(size);
    if (p) {
        blocks[p] = size;
        if (block) {
            memcpy(p, block, std::min(size, blocks[block]));
            blocks.erase(block);
            __real_free(block);
        }
    }
    return p;
}

static uint32_t crc32(const std::vector<uint8_t> &data)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < data.size(); i++) {
        crc ^= data[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
        }
    }
    return ~crc;
}

// Page size and depths of mps_printer.h
static const int page_width = 1984, page_height = 2520, depth_bw = 2, depth_colour = 8;

// The settings of MpsPrinter::SetColorMode
static void printer_state(LodePNGState *state, int depth)
{
    lodepng_state_init(state);
    state->encoder.zlibsettings.windowsize = 1024;
    state->encoder.zlibsettings.minmatch = 5;
    state->encoder.zlibsettings.nicematch = 64;
    state->encoder.zlibsettings.lazymatching = 1;
    for (int i = 0; i < ((depth == depth_bw) ? 4 : 256); i++) {
        lodepng_palette_add(&state->info_png.color, (unsigned char)(3 * i), (unsigned char)i, (unsigned char)(255 - i), 255);
    }
    state->info_png.color.colortype = LCT_PALETTE;
    state->info_png.color.bitdepth = depth;
    state->info_png.phys_x = 9449;
    state->info_png.phys_y = 8504;
    state->info_png.phys_unit = 1;
    state->encoder.auto_convert = 0;
}

// The settings of WifiStreamer::write_png
static void screenshot_state(LodePNGState *state)
{
    lodepng_state_init(state);
    state->info_png.color.colortype = LCT_PALETTE;
    state->info_png.color.bitdepth = 4;
    state->encoder.zlibsettings.btype = 1;
    state->encoder.zlibsettings.blocksize = 1024;
    state->encoder.zlibsettings.hashsize = 4096;
    state->encoder.zlibsettings.matchinsert = 4;
    state->encoder.zlibsettings.maxchain = 8;
    state->encoder.zlibsettings.windowsize = 512;
    state->encoder.zlibsettings.nicematch = 32;
    state->encoder.zlibsettings.lazymatching = 0;
    for (int i = 0; i < 16; i++) {
        lodepng_palette_add(&state->info_png.color, 16 * i, 255 - 16 * i, i, 255);
    }
}

// What mps_printer.cc hands to the encoder: a filter byte of 0 before each row of pixels, most significant bits first.
struct Bitmap {
    int width, depth, height;
    std::vector<uint8_t> bytes;
    Bitmap(int width, int depth, int height) : width(width), depth(depth), height(height), bytes((size_t)height * (1 + row_bytes()), 0) { }
    int row_bytes() const { return (width * depth + 7) / 8; }
    void set(int x, int y, int value)
    {
        uint8_t &b = bytes[(size_t)y * (1 + row_bytes()) + 1 + (x * depth) / 8];
        const int shift = 8 - depth - (x * depth) % 8;
        b = (uint8_t)((b & ~(((1 << depth) - 1) << shift)) | (value << shift));
    }
};

// Pages from a fixed generator: text of 16 glyphs at random places on lines, a dithered picture, nothing.
static uint32_t lcg_state;
static uint32_t lcg() { lcg_state = lcg_state * 1664525u + 1013904223u; return lcg_state >> 8; }

static Bitmap make_page(int width, int depth, int kind, int height)
{
    Bitmap page(width, depth, height);
    const int dark = (depth == depth_bw) ? 3 : 0xC0, grey = (depth == depth_bw) ? 1 : 0x30;
    lcg_state = 12345 + kind;
    if (kind == 0) { // text
        bool glyph[16][24][16];
        for (int g = 0; g < 16; g++)
            for (int y = 0; y < 24; y++)
                for (int x = 0; x < 16; x++)
                    glyph[g][y][x] = (lcg() % 5) < 2;
        for (int line = 0; line * 36 + 30 < height; line++)
            for (int col = 0; col < 110; col++) {
                const int g = (lcg() % 3 == 0) ? 15 : (int)(lcg() % 15); // 15 is a space
                for (int y = 0; (g != 15) && (y < 24); y++)
                    for (int x = 0; x < 16; x++)
                        if (glyph[g][y][x])
                            page.set(40 + col * 17 + x, line * 36 + y, ((x + y) % 7 == 0) ? grey : dark);
            }
    } else if (kind == 1) { // a picture
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++) {
                const int level = ((x / 3 + y / 5 + (int)(lcg() % 3)) % 64);
                page.set(x, y, (level > ((x * 7 + y * 3) % 64)) ? dark : ((level & 8) ? grey : 0));
            }
    }
    return page;
}

static bool encode(const Bitmap &page, LodePNGState *state, std::vector<uint8_t> *out)
{
    unsigned char *png = NULL;
    size_t size = 0;
    const unsigned error = lodepng_encode_mps(&png, &size, page.bytes.data(), page.width, page.height, state);
    if (!error) {
        out->assign(png, png + size);
    }
    free(png);
    lodepng_state_cleanup(state);
    return error == 0;
}

// File size and CRC-32 of each page as MpsPrinter writes it
struct Expected { const char *name; int depth, kind; size_t size; uint32_t crc; };
static const Expected expected[] = {
    { "black and white text", depth_bw, 0, 344033, 0xD323A85B },
    { "black and white picture", depth_bw, 1, 410446, 0x2A370107 },
    { "black and white blank", depth_bw, 2, 1442, 0x3F93DF0D },
    { "colour text", depth_colour, 0, 325341, 0xB2D8E2E0 },
};

static void test_printer_pages(bool print)
{
    for (const Expected &e : expected) {
        const Bitmap page = make_page(page_width, e.depth, e.kind, page_height);
        LodePNGState state;
        printer_state(&state, e.depth);
        std::vector<uint8_t> png;
        CHECK(encode(page, &state, &png));
        if (print) {
            printf("    { \"%s\", depth_%s, %d, %zu, 0x%08X },\n", e.name, (e.depth == depth_bw) ? "bw" : "colour", e.kind, png.size(), crc32(png));
        } else {
            printf("%s: %zu bytes, CRC-32 %08X\n", e.name, png.size(), crc32(png));
            CHECK(png.size() == e.size);
            CHECK(crc32(png) == e.crc);
        }
    }
}

// An allocation that fails at any call ends in an error, never in a file. Nothing is left allocated.
static void test_allocation_failure()
{
    const Bitmap page = make_page(page_width, depth_bw, 0, 64);
    for (int mode = 0; mode < 2; mode++) {
        int at = 1;
        for (;; at++) {
            LodePNGState state;
            printer_state(&state, depth_bw);
            std::vector<uint8_t> png;
            blocks.clear();
            calls = injected = 0;
            fail_at = at;
            fail_on = (mode == 1);
            armed = true;
            const bool ok = encode(page, &state, &png);
            armed = false;
            if (injected == 0) {
                CHECK(ok);
                break;
            }
            if (ok) {
                printf("FAIL: success after a failed allocation, call %d of mode %d\n", at, mode);
            }
            CHECK(!ok);
            CHECK(blocks.empty());
            if (at > 2000) {
                CHECK(false);
                break;
            }
        }
        CHECK(at > 20);
    }
}

// Printing while a screenshot is taken: each encode gives its own result, whichever runs first.
static void test_concurrent()
{
    const Bitmap page = make_page(page_width, depth_bw, 0, 400);
    const Bitmap frame = make_page(384, 4, 1, 272);
    std::vector<uint8_t> alone_page, alone_frame;
    LodePNGState state;
    printer_state(&state, depth_bw);
    CHECK(encode(page, &state, &alone_page));
    screenshot_state(&state);
    CHECK(encode(frame, &state, &alone_frame));
    int wrong_page = 0, wrong_frame = 0;
    std::thread printer([&]() {
        for (int i = 0; i < 6; i++) {
            LodePNGState s;
            printer_state(&s, depth_bw);
            std::vector<uint8_t> png;
            wrong_page += !encode(page, &s, &png) || (png != alone_page);
        }
    });
    std::thread screenshot([&]() {
        for (int i = 0; i < 60; i++) {
            LodePNGState s;
            screenshot_state(&s);
            std::vector<uint8_t> png;
            wrong_frame += !encode(frame, &s, &png) || (png != alone_frame);
        }
    });
    printer.join();
    screenshot.join();
    CHECK(wrong_page == 0);
    CHECK(wrong_frame == 0);
}

int main(int argc, char **)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_printer_pages(argc > 1);
    if (argc <= 1) {
        test_allocation_failure();
        test_concurrent();
    }
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
