/*
 * trng_stats.c
 *
 * Statistical tests on a block of random words; see trng_stats.h.
 *
 * The limits are at about six times the standard deviation, so a perfect source
 * fails less than once in a million runs. These tests find a source that is biased,
 * stuck or repeating. They can NOT prove that the source is unpredictable.
 */
#include <string.h>
#include "trng_stats.h"

#define BITS         (16 * STATS_WORDS)
#define FIPS_WORDS   1250 // 20000 bits
#define FIPS_BLOCKS  (STATS_WORDS / FIPS_WORDS)

static uint8_t ones_in_byte[256];

static uint32_t isqrt(uint64_t v)
{
    uint64_t root = 0;
    for (uint64_t bit = 1ULL << 62; bit; bit >>= 2) {
        if (v >= root + bit) {
            v -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
    }
    return (uint32_t)root;
}

int32_t stats_neg_log2_milli(uint32_t num, uint32_t den)
{
    if (!num) {
        return 32000;
    }
    // x = den / num as 32.30 bits fixed point
    uint64_t x = ((uint64_t)den << 30) / num;
    uint32_t result = 0; // 16 bits fraction
    while (x >= (2ULL << 30)) {
        x >>= 1;
        result += 65536;
    }
    for (uint32_t bit = 32768; bit; bit >>= 1) {
        x = (x * x) >> 30;
        if (x >= (2ULL << 30)) {
            x >>= 1;
            result += bit;
        }
    }
    return (int32_t)(((uint64_t)result * 1000) >> 16);
}

int stats_passed(const stat_result_t *r)
{
    return (r->value >= r->low) && (r->value <= r->high);
}

static void set(stat_result_t *r, const char *name, int32_t value, int32_t low, int32_t high)
{
    r->name = name;
    r->value = value;
    r->low = low;
    r->high = high;
}

// The four tests of FIPS 140-2 on one block of 20000 bits. Returns 1 when one fails.
static int fips_block_fails(const uint16_t *words)
{
    uint32_t ones = 0;
    uint32_t nibbles[16];
    uint32_t runs[2][7];
    static const uint16_t low[7]  = { 0, 2315, 1114, 527, 240, 103, 103 };
    static const uint16_t high[7] = { 0, 2685, 1386, 723, 384, 209, 209 };
    uint32_t length = 0;
    int last = -1;
    int fail = 0;

    memset(nibbles, 0, sizeof(nibbles));
    memset(runs, 0, sizeof(runs));

    for (int i = 0; i < FIPS_WORDS; i++) {
        uint16_t w = words[i];
        ones += ones_in_byte[w & 0xFF] + ones_in_byte[w >> 8];
        for (int n = 0; n < 16; n += 4) {
            nibbles[(w >> n) & 15]++;
        }
        for (int b = 0; b < 16; b++, w >>= 1) {
            int bit = w & 1;
            if (bit != last) {
                if (last >= 0) {
                    runs[last][length > 6 ? 6 : length]++;
                }
                length = 0;
                last = bit;
            }
            if (++length >= 26) {
                fail = 1;
            }
        }
    }
    runs[last][length > 6 ? 6 : length]++;

    if ((ones <= 9725) || (ones >= 10275)) {
        fail = 1;
    }
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) {
        sum += nibbles[i] * nibbles[i];
    }
    // 2.16 < sum * 16 / 5000 - 5000 < 46.17
    if ((sum <= 1563175) || (sum >= 1576928)) {
        fail = 1;
    }
    for (int i = 1; i <= 6; i++) {
        for (int b = 0; b < 2; b++) {
            if ((runs[b][i] < low[i]) || (runs[b][i] > high[i])) {
                fail = 1;
            }
        }
    }
    return fail;
}

int stats_run(const uint16_t *words, uint16_t *scratch, stat_result_t results[STATS_TESTS], void (*progress)(void))
{
    static uint32_t bytes[256];
    int32_t bias[16];
    int count = 0;

    for (int i = 0; i < 256; i++) {
        ones_in_byte[i] = (uint8_t)((i & 1) + ones_in_byte[i >> 1]);
    }

    // One in 1250 blocks of a perfect source fails
    int fails = 0;
    for (int i = 0; i < FIPS_BLOCKS; i++) {
        fails += fips_block_fails(words + i * FIPS_WORDS);
        if ((i & 31) == 31) {
            progress();
        }
    }
    set(&results[count++], "FIPS 140-2, failed blocks", fails, 0, 6);

    memset(bytes, 0, sizeof(bytes));
    memset(bias, 0, sizeof(bias));
    memset(scratch, 0, 65536 * sizeof(uint16_t));
    uint32_t saturated = 0;
    for (int i = 0; i < STATS_WORDS; i++) {
        uint32_t w = words[i];
        bytes[w & 0xFF]++;
        bytes[w >> 8]++;
        if (scratch[w] != 0xFFFF) {
            scratch[w]++;
        } else {
            saturated = 1;
        }
        for (int b = 0; b < 16; b++) {
            bias[b] += (w >> b) & 1;
        }
    }
    progress();

    int32_t total = 0, worst = 0;
    for (int b = 0; b < 16; b++) {
        int32_t d = bias[b] - STATS_WORDS / 2;
        total += d;
        if ((d < 0 ? -d : d) > (worst < 0 ? -worst : worst)) {
            worst = d;
        }
    }
    set(&results[count++], "Bias of all bits (ones - N/2)", total, -8689, 8689);  // s = 1448
    set(&results[count++], "Bias of the worst bit position", worst, -2172, 2172); // s = 362

    // Chi squared, bytes: 255 degrees of freedom, s = 22.6
    uint64_t sum = 0;
    uint32_t max = 0, max16 = 0, unseen = 0;
    for (int i = 0; i < 256; i++) {
        sum += (uint64_t)bytes[i] * bytes[i];
        if (bytes[i] > max) {
            max = bytes[i];
        }
    }
    uint64_t chi = sum / (2 * STATS_WORDS / 256) - 2 * STATS_WORDS;
    set(&results[count++], "Chi squared of the bytes", chi > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)chi, 140, 410);

    // Chi squared, words: 65535 degrees of freedom, s = 362
    sum = 0;
    for (int i = 0; i < 65536; i++) {
        uint32_t c = scratch[i];
        sum += (uint64_t)c * c;
        if (c > max16) {
            max16 = c;
        }
        unseen += (c == 0);
    }
    chi = sum / (STATS_WORDS / 65536) - STATS_WORDS;
    if (saturated || (chi > 0x7FFFFFFF)) {
        chi = 0x7FFFFFFF;
    }
    set(&results[count++], "Chi squared of the words", (int32_t)chi, 63363, 67707);
    set(&results[count++], "Word values that never occur", (int32_t)unseen, 0, 60); // 22 expected

    // Min-entropy with the most common value estimate of NIST SP 800-90B, 6.3.1
    // p + 2.576 * sqrt(p * (1 - p) / (n - 1)), here all multiplied by n
    uint32_t n = 2 * STATS_WORDS;
    uint32_t upper = max + (uint32_t)((2576ULL * isqrt((uint64_t)max * (n - max) / n * 256)) / 16000);
    if (upper > n) {
        upper = n;
    }
    set(&results[count++], "Min-entropy per byte, x 1000", stats_neg_log2_milli(upper, n), 7780, 8000);
    n = STATS_WORDS;
    upper = max16 + (uint32_t)((2576ULL * isqrt((uint64_t)max16 * (n - max16) / n * 256)) / 16000);
    if (saturated || (upper > n)) {
        upper = n;
    }
    // With 8 of each expected, the most common word occurs 22 to 32 times
    set(&results[count++], "Min-entropy per word, x 1000", stats_neg_log2_milli(upper, n), 13300, 16000);
    progress();

    // Autocorrelation: compare the stream of bits with itself, 1 to 32 bits later
    worst = 0;
    for (int lag = 1; lag <= STATS_MAX_LAG; lag++) {
        uint32_t differ = 0;
        uint32_t window = words[0] | ((uint32_t)words[1] << 16);
        for (int i = 2; i < STATS_WORDS; i++) {
            // window holds words i-2 and i-1
            uint32_t later;
            if (lag < 16) {
                later = window >> lag;
            } else if (lag < 32) {
                later = ((window >> 16) | ((uint32_t)words[i] << 16)) >> (lag - 16);
            } else {
                later = words[i];
            }
            uint32_t x = (window ^ later) & 0xFFFF;
            differ += ones_in_byte[x & 0xFF] + ones_in_byte[x >> 8];
            window = (window >> 16) | ((uint32_t)words[i] << 16);
        }
        int32_t d = (int32_t)differ - (BITS - 32) / 2;
        if ((d < 0 ? -d : d) > (worst < 0 ? -worst : worst)) {
            worst = d;
        }
        progress();
    }
    set(&results[count++], "Autocorrelation, worst lag", worst, -8689, 8689); // s = 1448

    // Does the sequence repeat? Look for the first 64 bits in the rest.
    int repeats = 0;
    for (int i = 1; i <= STATS_WORDS - 4; i++) {
        if ((words[i] == words[0]) && !memcmp(words + i, words, 8)) {
            repeats++;
        }
    }
    set(&results[count++], "Repeats of the first 64 bits", repeats, 0, 0);

    int failed = 0;
    for (int i = 0; i < count; i++) {
        failed += !stats_passed(&results[i]);
    }
    return failed;
}
