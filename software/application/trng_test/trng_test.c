/*
 * trng_test.c
 *
 * Stand alone test of the TRNG in the rvlite CPU, with output on the UART. It is
 * loaded into memory by 'Run Update' of the running firmware, and writes nothing to
 * flash. Switch the machine off and on to return to the normal firmware.
 *
 * It needs no input. While it waits between two passes, 'd' gives a hex dump of the
 * last block of data, and 'r' of the raw samples, for tests on the PC. The raw samples
 * are only there when the FPGA is built with g_trng_raw. See doc/trng_test.md.
 */
#include <stdint.h>
#include <string.h>
#include "itu.h"
#include "small_printf.h"
#include "trng.h"
#include "trng_mbedtls.h"
#include "trng_stats.h"

#ifndef CLOCK_FREQ
#error "CLOCK_FREQ is needed to check the speed"
#endif

#define WAIT_SECONDS 10

static uint16_t words[STATS_WORDS];
static uint16_t scratch[65536];

// Raw samples: the XOR of all rings, followed by each ring. One word of the CSR has 30
// samples; see trng.vhd. This gives a bit more than the 1 million that NIST asks for.
#define RAW_SOURCES 7
#define RAW_WORDS   34000
#define RAW_VALID   0x80000000
#define RAW_LOST    0x40000000 // samples are missing before this word

static uint32_t raw[RAW_SOURCES][RAW_WORDS];

static uint32_t health_alarms;

// The timer has only 16 bits, so this has to be called at least once per minute
static uint32_t elapsed_ms(int restart)
{
    static uint16_t last;
    static uint32_t total;
    uint16_t now = getMsTimer();
    if (restart) {
        total = 0;
    } else {
        total += (uint16_t)(now - last);
    }
    last = now;
    return total;
}

static void progress(void)
{
    console_outbyte('.');
}

static const char *state_name(uint32_t seed)
{
    static const char *names[] = { "BIST", "WAIT", "ES16", "DEAD" };
    return names[TRNG_STATE(seed)];
}

static int check_present(void)
{
    uint16_t first[16];
    uint32_t seed = trng_read_seed();
    printf("State of the seed CSR: %s (%08x)\n", state_name(seed), seed);

    trng_result_t result = trng_read(first, sizeof(first));
    if (result == TRNG_FAILURE) {
        printf("FAIL: the health tests in the FPGA report that the noise source is broken.\n");
        return 0;
    }
    if (result != TRNG_OK) {
        printf("FAIL: no random word in time (CSR = %08x). Does this FPGA have a TRNG?\n", trng_read_seed());
        return 0;
    }
    printf("First words:");
    for (int i = 0; i < 16; i++) {
        printf(" %04x", first[i]);
    }
    printf("\n");
    return 1;
}

// Same call as mbedtls_entropy_gather() makes
static int test_mbedtls_hook(void)
{
    uint8_t buffer[130];
    size_t olen = 0;
    memset(buffer, 0xA5, sizeof(buffer));
    int result = mbedtls_hardware_poll(NULL, buffer + 1, 128, &olen);
    int touched = 0;
    for (int i = 1; i <= 128; i++) {
        touched += (buffer[i] != 0xA5);
    }
    int ok = (result == 0) && (olen == 128) && (touched > 110) && (buffer[0] == 0xA5) && (buffer[129] == 0xA5);
    printf("%s  mbedtls_hardware_poll: result %d, %d bytes\n", ok ? "ok  " : "FAIL", result, (int)olen);
    return ok;
}

// Fills the block. This does not use trng_read(), to be able to count the alarms.
static int collect(uint32_t *ms)
{
    int alarm = 0;
    int i = 0;

    trng_read_seed(); // start with a fresh word
    elapsed_ms(1);
    while (i < STATS_WORDS) {
        uint32_t seed = trng_read_seed();
        switch (TRNG_STATE(seed)) {
        case TRNG_ES16:
            words[i++] = (uint16_t)seed;
            alarm = 0;
            if (!(i & 0x3FFF)) {
                elapsed_ms(0);
                progress();
            }
            break;
        case TRNG_BIST:
            if (!alarm) { // count each interruption once
                health_alarms++;
                alarm = 1;
            }
            break;
        case TRNG_DEAD:
            printf("\nFAIL: the noise source stopped after %d words\n", i);
            return 0;
        default:
            break;
        }
    }
    *ms = elapsed_ms(0);
    return 1;
}

static int report_speed(uint32_t ms)
{
    uint32_t expected = CLOCK_FREQ / TRNG_CLOCKS_PER_WORD;
    uint32_t speed = (uint32_t)((STATS_WORDS * 1000ULL) / (ms ? ms : 1));
    int ok = (speed > expected - expected / 50) && (speed < expected + expected / 50);
    printf("%s  Words per second: %d (expected %d)\n", ok ? "ok  " : "FAIL", speed, expected);
    printf("%s  Health test failures since start: %d\n", health_alarms ? "FAIL" : "ok  ", health_alarms);
    return ok && !health_alarms;
}

static int raw_present(void)
{
    uint32_t value = 0;
    __asm__ volatile ("csrrw x0, 0x7C0, x0");
    for (int i = 0; (i < 100) && !(value & RAW_VALID); i++) {
        __asm__ volatile ("csrrs %0, 0x7C0, x0" : "=r" (value));
    }
    return (value & RAW_VALID) != 0;
}

// There are only 30 clock cycles for each word, thus the loop is in assembly
static void raw_capture(uint32_t source, uint32_t *dest)
{
    uint32_t value;
    uint32_t *end = dest + RAW_WORDS;
    __asm__ volatile (
        "   csrrw x0, 0x7C0, %[source] \n"
        "1: csrrs %[value], 0x7C0, x0  \n"
        "   bgez  %[value], 1b         \n"
        "   sw    %[value], 0(%[dest]) \n"
        "   addi  %[dest], %[dest], 4  \n"
        "   bne   %[dest], %[end], 1b  \n"
        : [value] "=&r" (value), [dest] "+r" (dest)
        : [source] "r" (source), [end] "r" (end)
        : "memory");
}

static void raw_test(void)
{
    printf("\nRaw samples:   ones %  toggles %  gaps\n");
    for (int source = 0; source < RAW_SOURCES; source++) {
        uint32_t ones = 0, toggles = 0, gaps = 0, last = 0;
        raw_capture(source, raw[source]);
        for (int i = 0; i < RAW_WORDS; i++) {
            uint32_t w = raw[source][i];
            gaps += (w & RAW_LOST) != 0;
            for (int b = 0; b < 30; b++, w >>= 1) {
                ones += w & 1;
                toggles += (w ^ last) & 1;
                last = w;
            }
        }
        // in 1/1000
        ones /= RAW_WORDS * 30 / 1000;
        toggles /= RAW_WORDS * 30 / 1000;
        if (source) {
            printf("Ring %d         ", source);
        } else {
            printf("All, XORed     ");
        }
        printf("%4d.%d     %4d.%d  %4d%s\n", ones / 10, ones % 10, toggles / 10, toggles % 10, gaps,
                toggles ? "" : "  <- does not run");
    }
}

static void raw_dump(void)
{
    for (int source = 0; source < RAW_SOURCES; source++) {
        printf("\n--- RAW %d ---\n", source);
        for (int i = 0; i < RAW_WORDS; i++) {
            printf("%08x%s", raw[source][i], ((i & 7) == 7) ? "\n" : "");
        }
    }
    printf("--- END ---\n");
}

static void dump(void)
{
    const uint8_t *p = (const uint8_t *)words;
    printf("\n--- BEGIN %d bytes ---\n", (int)sizeof(words));
    for (uint32_t i = 0; i < sizeof(words); i++) {
        uart_write_hex(p[i]);
        if ((i & 31) == 31) {
            printf("\n");
        }
    }
    printf("--- END ---\n");
}

int main(int argc, char *argv[])
{
    static stat_result_t results[STATS_TESTS];
    uint32_t pass = 0, bad = 0;
    int has_raw;

    printf("\n\n*** TRNG test. Built for a CPU clock of %d MHz ***\n", CLOCK_FREQ / 1000000);
    printf("Nothing is written to flash. Switch off to return to the normal firmware.\n\n");

    while (!check_present()) {
        wait_ms(5000);
    }
    has_raw = raw_present();
    printf("Readout of raw samples: %s\n", has_raw ? "yes" : "not in this FPGA");

    while (1) {
        uint32_t ms = 0;
        printf("\nPass %d: collecting %d kB ", ++pass, (int)(sizeof(words) / 1024));
        if (!collect(&ms)) {
            bad++;
            wait_ms(5000);
            continue;
        }
        printf("\nCalculating ");
        int failed = stats_run(words, scratch, results, progress);
        printf("\n\n");
        for (int i = 0; i < STATS_TESTS; i++) {
            const stat_result_t *r = &results[i];
            printf("%s  %32s %d (%d to %d)\n", stats_passed(r) ? "ok  " : "FAIL", r->name,
                    r->value, r->low, r->high);
        }
        failed += !report_speed(ms);
        failed += !test_mbedtls_hook();
        bad += (failed != 0);
        if (has_raw) {
            raw_test();
        }
        printf("\nPass %d: %s. Total: %d of %d passes with a failure.\n", pass, failed ? "FAILED" : "all tests ok", bad, pass);
        printf("These tests find a bad source, but do not prove that the output is unpredictable.\n");
        printf("Press within %d seconds: 'd' for a hex dump%s (takes about 3 minutes).\n", WAIT_SECONDS,
                has_raw ? ", 'r' for a dump of the raw samples" : "");

        for (int i = 0; i < WAIT_SECONDS * 100; i++) {
            if (uart_data_available()) {
                int c = uart_get_byte(1);
                if ((c == 'd') || (c == 'D')) {
                    dump();
                } else if (has_raw && ((c == 'r') || (c == 'R'))) {
                    raw_dump();
                }
                break;
            }
            wait_ms(10);
        }
    }
    return 0;
}
