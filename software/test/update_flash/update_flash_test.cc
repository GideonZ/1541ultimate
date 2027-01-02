// flash_with_retry.h and prog_flash.cc against a flash that can be told to fail.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include "flash_with_retry.h"

static int failures, live, waits;
static char printed[8192];

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

// Filled, so that a byte nobody has set shows up in the flash
void *operator new[](size_t n) { live++; void *p = malloc(n); memset(p, 0xA5, n); return p; }
void operator delete[](void *p) noexcept { if (p) live--; free(p); }
void operator delete[](void *p, size_t) noexcept { if (p) live--; free(p); }

void vTaskDelay(int ticks) { waits++; }

void console_print(Screen *s, const char *fmt, ...)
{
    size_t n = strlen(printed);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(printed + n, sizeof(printed) - n, fmt, ap);
    va_end(ap);
}

int UserInterface :: popup(const char *msg, int count, const char **names, const char *keys)
{
    strcpy(last, msg);
    // every line has to fit in a popup on a 40 column screen
    for (const char *p = msg; *p; ) {
        size_t n = strcspn(p, "\n");
        CHECK(n <= 37);
        p += n + (p[n] ? 1 : 0);
    }
    // a way out only while the old firmware is complete
    CHECK(count == (strstr(msg, "not changed") ? 2 : 1));
    CHECK(!strstr(msg, "Do NOT") == (count == 2));
    if (asked >= 8) {
        printf("asked too often\n");
        exit(1);
    }
    return answers[asked++];
}

// 16 sectors of 4 pages of 256 bytes. Bits can only be cleared, as in the real thing.
class TestFlash : public Flash
{
public:
    uint8_t mem[16384];
    bool erases, locked, stuck; // stuck: can't be unlocked
    int bad_first, bad_erase; // how many of the next erases of sector 1 / sector 2 fail
    int bad_early, bad_write, bad_verify; // the same for writing page 5 (in sector 1) / page 9 / verifying page 9
    int erased[16], written, unlocked;
    TestFlash() {
        memset(mem, 0, sizeof(mem)); memset(erased, 0, sizeof(erased));
        erases = true; locked = stuck = false; bad_first = bad_erase = bad_early = bad_write = bad_verify = written = unlocked = 0;
    }
    int get_page_size(void) { return 256; }
    int page_to_sector(int page) { return page / 4; }
    bool need_erase(void) { return erases; }
    void protect_disable(void) { locked = stuck; unlocked++; }
    bool erase_sector(int s) {
        if ((s == 1) && bad_first) { bad_first--; return false; }
        if ((s == 2) && bad_erase) { bad_erase--; return false; }
        erased[s]++;
        if (!locked) memset(mem + s * 1024, 0xFF, 1024);
        return true;
    }
    bool write_page(int page, const void *b) {
        written++;
        if ((page == 5) && bad_early) { bad_early--; return false; }
        if ((page == 9) && bad_write) { bad_write--; return false; }
        if (locked) return true;
        if (!erases) memset(mem + page * 256, 0xFF, 256);
        for (int i = 0; i < 256; i++) mem[page * 256 + i] &= ((const uint8_t *)b)[i];
        if ((page == 9) && bad_verify) { bad_verify--; mem[page * 256] = ~*(const uint8_t *)b; }
        return true;
    }
    bool read_page(int page, void *b) { memcpy(b, mem + page * 256, 256); return true; }
};

static uint8_t image[8192] __attribute__((aligned(8)));
static Screen scr;
static const int LEN = 6000;

struct Run { TestFlash f; UserInterface ui; };

static void run(Run &r, bool header, int a0 = 0, int a1 = 0, int a2 = 0, int a3 = 0)
{
    memset(&r.ui, 0, sizeof(r.ui));
    r.ui.answers[0] = a0; r.ui.answers[1] = a1; r.ui.answers[2] = a2; r.ui.answers[3] = a3;
    printed[0] = 0;
    waits = 0;
    firmware_changed = false;
    int before = live;
    CHECK(flash_with_retry(&r.f, &scr, &r.ui, 0x400, header, image, image + LEN, "V1", "Dual Drive FPGA w/ RiscV"));
    CHECK(firmware_changed);
    CHECK(live == before);

    const uint8_t *p = r.f.mem + 0x400;
    if (header) {
        static const uint8_t head[16] = { 0, 0, LEN >> 8, LEN & 0xFF, 'V', '1' };
        CHECK(!memcmp(p, head, 16));
        p += 16;
    }
    CHECK(!memcmp(p, image, LEN));
    // the sectors around it are left alone: 1 to 6 hold the image
    CHECK(!r.f.erased[0] && !r.f.erased[7]);
    for (int i = 0; i < 0x400; i++) if (r.f.mem[i] || r.f.mem[0x1C00 + i]) { CHECK(!"neighbour changed"); break; }
}

// An image that ends where its memory ends. The rest of the last page is written as 0xFF, and
// AddressSanitizer sees every byte that is read behind the image.
static void run_exact(bool header, int length, bool erases)
{
    // prog_flash.cc does not erase the sector it wrote last again: let that be another one
    TestFlash other;
    memset(other.mem, 0xFF, sizeof(other.mem));
    CHECK(flash_buffer_at(&other, &scr, 0x3C00, false, image, image + 256, "", "Other"));
    uint8_t *exact = (uint8_t *)malloc(length);
    memcpy(exact, image, length);
    Run r;
    memset(&r.ui, 0, sizeof(r.ui));
    r.f.erases = erases;
    memset(r.f.mem, 0, sizeof(r.f.mem));
    firmware_changed = false;
    CHECK(flash_with_retry(&r.f, &scr, &r.ui, 0x400, header, exact, exact + length, "V1", "Exact"));
    CHECK(!r.ui.asked);
    int total = length + (header ? 16 : 0);
    int pages = (total + 255) / 256;
    const uint8_t *p = r.f.mem + 0x400;
    CHECK(!memcmp(p + total - length, exact, length));
    CHECK(r.f.written == pages);
    for (int i = total; i < pages * 256; i++) if (p[i] != 0xFF) { CHECK(!"tail is not 0xFF"); break; }
    free(exact);
}

// The same image once more, over itself
static void run2(Run &r, bool header)
{
    memset(r.f.erased, 0, sizeof(r.f.erased));
    run(r, header, 1);
    CHECK(r.ui.asked == 1);
}

int main()
{
    for (int i = 0; i < (int)sizeof(image); i++) image[i] = (uint8_t)(i * 7 + (i >> 8));
    for (int h = 0; h < 2; h++) {
        { Run r; run(r, h); CHECK(!r.ui.asked && !r.f.unlocked); }
        // two bad writes are repeated without a question
        { Run r; r.f.bad_write = 2; run(r, h); CHECK(!r.ui.asked); }
        // each kind of failure asks, says what failed, and writes the whole image again
        { Run r; r.f.bad_erase = 1; run(r, h, 1); CHECK(r.ui.asked == 1);
          CHECK(strstr(r.ui.last, "Dual Drive FPGA w/ RiscV")); CHECK(strstr(printed, "Erase failed on sector 2")); }
        { Run r; r.f.bad_write = 3; run(r, h, 1); CHECK(r.ui.asked == 1); CHECK(r.f.erased[1] == 2 && r.f.erased[2] == 2); }
        { Run r; r.f.bad_verify = 3; run(r, h, 1); CHECK(r.ui.asked == 1); CHECK(r.f.erased[1] == 2 && r.f.erased[2] == 2); }
        // it may fail more than once
        { Run r; r.f.bad_erase = 3; run(r, h, 1, 1, 1); CHECK(r.ui.asked == 3); }
        // the menu button (0) and a keyboard error (-1) don't start a new try
        { Run r; r.f.bad_erase = 1; run(r, h, 0, -1, 0, 1); CHECK(r.ui.asked == 4 && waits == 3); }
        // a flash that was still protected is unlocked before the next try
        { Run r; r.f.locked = true; run(r, h, 1); CHECK(r.ui.asked == 1 && r.f.unlocked == 1); CHECK(strstr(r.ui.last, "not changed")); }
        // the first erase fails: nothing was changed, and a new try works
        { Run r; r.f.bad_first = 1; run(r, h, 1); CHECK(r.ui.asked == 1); CHECK(strstr(r.ui.last, "not changed")); }
        // the first sector was erased, but not written completely
        { Run r; r.f.bad_early = 3; run(r, h, 1); CHECK(r.ui.asked == 1); CHECK(strstr(r.ui.last, "Do NOT")); }
        // later failures: half an image. The first sector may read as before then, if it was the same.
        { Run r; r.f.bad_erase = 1; run(r, h, 1); CHECK(strstr(r.ui.last, "Do NOT")); }
        { Run r; run(r, h); r.f.bad_erase = 1; run2(r, h); CHECK(strstr(r.ui.last, "Do NOT")); }
        { Run r; run(r, h); r.f.bad_write = 3; run2(r, h); CHECK(strstr(r.ui.last, "Do NOT")); }
        // first nothing changed, then half an image: no way out any more, and Cancel (2) does nothing
        { Run r; r.f.bad_first = 1; r.f.bad_erase = 1; run(r, h, 1, 2, 1); CHECK(r.ui.asked == 3); CHECK(strstr(r.ui.last, "Do NOT")); }
        // a flash that stays locked: each time the same, until Cancel
        {
            Run r; r.f.locked = r.f.stuck = true;
            memset(&r.ui, 0, sizeof(r.ui));
            r.ui.answers[0] = 1; r.ui.answers[1] = 0; r.ui.answers[2] = 2;
            firmware_changed = false;
            int before = live;
            CHECK(!flash_with_retry(&r.f, &scr, &r.ui, 0x400, h, image, image + LEN, "V1", "Runtime FPGA"));
            CHECK((r.ui.asked == 3) && !firmware_changed && (live == before));
            for (int i = 0; i < (int)sizeof(r.f.mem); i++) if (r.f.mem[i]) { CHECK(!"changed"); break; }
        }
        // without separate erase (AT45) a write error counts, and there is no verify
        { Run r; r.f.erases = false; r.f.bad_write = 3; run(r, h, 1); CHECK(r.ui.asked == 1); CHECK(!r.f.erased[1]); }
        // and nobody can tell what is in it then, also when it reads as before
        { Run r; r.f.erases = false; run(r, h); r.f.bad_early = 3; run2(r, h); CHECK(strstr(r.ui.last, "Do NOT")); }
    }
    // the last page: short, one byte, one byte missing, and full
    static const int lengths[] = { 6000, 1, 255, 257, 4095, 239, 241, 4096, 4080 };
    for (int i = 0; i < (int)(sizeof(lengths) / sizeof(lengths[0])); i++) {
        for (int k = 0; k < 4; k++) run_exact(k & 1, lengths[i], k & 2);
    }
    // the second image fails: the first one, right in front of it, stays whole
    {
        Run r;
        memset(&r.ui, 0, sizeof(r.ui));
        r.ui.answers[0] = 1;
        firmware_changed = false;
        flash_with_retry(&r.f, &scr, &r.ui, 0, false, image, image + 0x7F0, "", "One");
        CHECK(!r.ui.asked);
        r.f.bad_write = 3;
        flash_with_retry(&r.f, &scr, &r.ui, 0x800, false, image + 1000, image + 1000 + 0x900, "", "Two");
        CHECK(r.ui.asked == 1);
        CHECK(strstr(r.ui.last, "Do NOT"));
        CHECK(!memcmp(r.f.mem, image, 0x7F0) && !memcmp(r.f.mem + 0x800, image + 1000, 0x900));
    }
    printf("update_flash: %d failures\n", failures);
    return failures != 0;
}
