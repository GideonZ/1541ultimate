/*
 * trng_stats.h
 *
 * Statistical tests on a block of random words. Integers only, so that they give
 * the same result on the PC and on the RiscV.
 */
#ifndef TRNG_STATS_H
#define TRNG_STATS_H

#include <stdint.h>

#define STATS_MAX_LAG 32

typedef struct {
    const char *name;
    int32_t value; // the measured value that is the furthest off
    int32_t low;   // limits, both allowed
    int32_t high;
} stat_result_t;

// Number of words the limits of the tests are made for
#define STATS_WORDS (512 * 1024)
#define STATS_TESTS 10

// Runs all tests on STATS_WORDS words. 'scratch' has room for 65536 uint16_t's.
// 'progress' is called after each part of the work. Returns the number of failures.
int stats_run(const uint16_t *words, uint16_t *scratch, stat_result_t results[STATS_TESTS], void (*progress)(void));

// -log2(num / den) * 1000, for num <= den and den < 2^32
int32_t stats_neg_log2_milli(uint32_t num, uint32_t den);

int stats_passed(const stat_result_t *result);

#endif
