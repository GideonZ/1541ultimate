// Host test of the hand-over of the answers to an unattended updater: the
// marker and the pair of words behind it.
#include <stdio.h>
#include <string.h>
#include "update_options.h"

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

int main(void)
{
    printf("The options an updater is built with\n");
    const t_update_options built = { UPDATE_OPTIONS_MARKER_INIT, UPDATE_OPTIONS_UNSET_INIT };
    check(memcmp(built.marker, "UPDATE-OPTIONS-1", UPDATE_OPTIONS_MARKER_LEN) == 0, "start with the marker");
    check(built.flags == 0 && update_options_valid(built.flags, built.flags_inverted), "and carry no flag, as a valid pair");

    printf("The flags\n");
    uint32_t pair[2] = { 0, 0xFFFFFFFF };
    check(update_options_valid(pair[0], pair[1]), "the pair an updater is built with is valid, with no flag set");
    pair[0] = UPDATE_UNATTENDED | UPDATE_REFORMAT_FLASH;
    pair[1] = ~pair[0];
    check(update_options_valid(pair[0], pair[1]), "a pair as the application writes it is valid");
    pair[1] ^= 0x100;
    check(!update_options_valid(pair[0], pair[1]), "a pair with one bit off is not");
    check(!update_options_valid(UPDATE_UNATTENDED, 0), "nor flags without their complement");

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
