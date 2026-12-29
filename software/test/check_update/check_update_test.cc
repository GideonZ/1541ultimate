// check_update.h against the values that tools/checksum.c writes at build time.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "check_update.h"
#include "checksums.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

typedef std::vector<uint8_t> Bytes;

static Bytes load(const char *name)
{
    Bytes b;
    FILE *f = fopen(name, "rb");
    if (f) {
        int c;
        while ((c = fgetc(f)) != EOF) b.push_back(c);
        fclose(f);
    }
    CHECK(b.size());
    return b;
}

static const char *check(Bytes &a, Bytes &b)
{
    static uint8_t top[25] = { 0x80 }; // one shift for each byte after the first
    const t_update_part parts[] = {
        { "one", a.data(), a.data() + a.size(), CHK_1541_bin },
        { "two", b.data(), b.data() + b.size(), CHK_snds1541_bin },
        { "top bit", top, top + 25, 0x80000000 }, // has to compile, too
    };
    return find_damaged_part(parts, 3);
}

int main(int argc, char **argv)
{
    Bytes a = load(argv[1]), b = load(argv[2]);
    CHECK(!check(a, b));

    // every single wrong bit is found, and the right part is named
    int missed = 0;
    for (size_t i = 0; i < a.size(); i += 7) {
        for (int bit = 0; bit < 8; bit++) {
            a[i] ^= 1 << bit;
            const char *d = check(a, b);
            if (!d || strcmp(d, "one")) missed++;
            a[i] ^= 1 << bit;
        }
    }
    CHECK(!missed);
    Bytes c = b;
    c.back() ^= 1;
    const char *d = check(a, c);
    CHECK(d && !strcmp(d, "two"));

    // what a bad stick does: a 512 byte sector that is empty, repeated or from somewhere else
    for (size_t s = 0; s + 1024 <= b.size(); s += 512) {
        static const uint8_t fill[] = { 0x00, 0xFF };
        for (int k = 0; k < 3; k++) {
            c = b;
            if (k < 2) memset(&c[s], fill[k], 512);
            else memcpy(&c[s], &b[s + 512], 512);
            CHECK((c == b) == !check(a, c));
        }
    }
    // two sectors that changed places
    c = b;
    memcpy(&c[0x1000], &b[0x4000], 512);
    memcpy(&c[0x4000], &b[0x1000], 512);
    CHECK((c == b) == !check(a, c));

    printf("check_update: %d failures\n", failures);
    return failures != 0;
}
