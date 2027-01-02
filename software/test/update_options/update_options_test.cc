// Host test of the hand-over of the answers to an unattended updater: the
// marker, the search for it in an update file, and the pair of words written
// behind it.
#include <stdio.h>
#include <stdlib.h>
#include "update_unattended.h"

static int checks = 0;
static int failures = 0;

static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
    }
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

static const uint32_t BASE = 0x03000000;
static const uint32_t SIZE = 3 * 4096 + 100;
static uint8_t image[SIZE];

static void blank(void)
{
    // Filled with the first letter of the marker, so that a search which
    // loses its place after a partial match is caught.
    memset(image, 'U', SIZE);
}

// An updater's options as it is built: the marker and the unset pair of flags.
// `len` cuts them short.
static void put(uint32_t offset, uint32_t len = sizeof(t_update_options))
{
    const t_update_options built = { UPDATE_OPTIONS_MARKER_INIT, UPDATE_OPTIONS_UNSET_INIT };
    memcpy(image + offset, &built, len);
}

static bool scan(int *found, uint32_t *options, uint32_t size = SIZE, uint32_t fail_at = 0xFFFFFFFF)
{
    File file(image, size);
    file.fail_at = fail_at;
    *found = 0;
    *options = 0;
    return update_scan_options(&file, BASE, size, found, options);
}

int main(void)
{
    int found;
    uint32_t options;
    char text[96];

    printf("The application's own copy of the marker\n");
    blank();
    memcpy(image + 100, &update_options_wanted, sizeof(update_options_wanted));
    check(scan(&found, &options) && found == 0, "is passed over, since its flags are set");
    put(5000);
    check(scan(&found, &options) && found == 1 && options == BASE + 5000 + UPDATE_OPTIONS_MARKER_LEN,
          "and the updater's next to it is the one found");

    printf("An updater that carries the marker once\n");
    // Around the ends of the 4096 byte reads, where a match lies in two of them.
    const uint32_t offsets[] = { 0, 1, 4072, 4073, 4079, 4080, 4081, 4088, 4095, 4096, 4097, 8191, 8192,
                                 SIZE - sizeof(t_update_options) };
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        blank();
        put(offsets[i]);
        bool ok = scan(&found, &options);
        snprintf(text, sizeof(text), "is found at offset %u, flags right behind it", (unsigned)offsets[i]);
        check(ok && found == 1 && options == BASE + offsets[i] + UPDATE_OPTIONS_MARKER_LEN, text);
    }

    printf("An updater from before unattended updates\n");
    blank();
    check(scan(&found, &options) && found == 0, "has none");
    put(SIZE - 10, 10);
    check(scan(&found, &options) && found == 0, "and the start of one at the end of the file does not count");
    blank();
    put(4090, UPDATE_OPTIONS_MARKER_LEN - 1);
    check(scan(&found, &options) && found == 0, "nor one that lacks its last letter");

    printf("A file with the marker more than once\n");
    blank();
    put(100);
    put(4090);
    check(scan(&found, &options) && found == 2, "reports both, so that it can be refused");
    blank();
    put(200);
    put(200 + sizeof(t_update_options));
    check(scan(&found, &options) && found == 2, "also when one follows the other directly");

    printf("A file that cannot be read to its end\n");
    blank();
    put(100);
    check(!scan(&found, &options, SIZE, 5000), "is reported as unreadable");

    printf("A file shorter than the marker\n");
    blank();
    check(scan(&found, &options, 7) && found == 0, "has none");

    printf("The flags\n");
    uint32_t pair[2] = { 0, 0xFFFFFFFF };
    check(update_options_valid(pair[0], pair[1]), "the pair an updater is built with is valid, with no flag set");
    pair[0] = UPDATE_UNATTENDED | UPDATE_REFORMAT_FLASH;
    pair[1] = ~pair[0];
    check(update_options_valid(pair[0], pair[1]), "a pair as the application writes it is valid");
    pair[1] ^= 0x100;
    check(!update_options_valid(pair[0], pair[1]), "a pair with one bit off is not");
    check(!update_options_valid(UPDATE_UNATTENDED, 0), "nor flags without their complement");

    printf("The updater that was loaded\n");
    blank();
    put(100);
    uint8_t *flags_at = image + 100 + UPDATE_OPTIONS_MARKER_LEN;
    check(update_options_in_place(flags_at), "has its flags where the file had them");
    check(!update_options_in_place(flags_at + 1), "and not one byte on");
    image[100] ^= 1;
    check(!update_options_in_place(flags_at), "nor when another file was loaded than was read");
    image[100] ^= 1;
    update_write_options(flags_at, UPDATE_UNATTENDED | UPDATE_RESET_CONFIG);
    memcpy(pair, flags_at, sizeof(pair));
    check(pair[0] == (UPDATE_UNATTENDED | UPDATE_RESET_CONFIG) && update_options_valid(pair[0], pair[1]),
          "takes the flags as a valid pair");

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
