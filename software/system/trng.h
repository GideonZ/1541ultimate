/*
 * trng.h
 *
 * Driver for the true random number generator in the rvlite CPU, which is read
 * through the 'seed' CSR of the RiscV Zkr extension (see trng.vhd). The FPGA has
 * to be built with g_trng. When it is not, all functions time out.
 */
#ifndef TRNG_H
#define TRNG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The hardware makes one 16 bit word from this number of CPU clock cycles
#define TRNG_CLOCKS_PER_WORD 4096

// State of the generator; bits 31..30 of the CSR
#define TRNG_STATE(seed) ((seed) >> 30)
#define TRNG_BIST 0 // start up, or a health test failed since the last read
#define TRNG_WAIT 1 // no new word yet
#define TRNG_ES16 2 // bits 15..0 are a random word
#define TRNG_DEAD 3 // the health tests keep failing; this only ends with a reset

typedef enum {
    TRNG_OK = 0,
    TRNG_TIMEOUT = -1, // no random word in time: not in this FPGA, or never healthy
    TRNG_FAILURE = -2, // the hardware reports that the noise source is broken
} trng_result_t;

// Reads the CSR once. A random word is given only once: reading clears it. As this
// is a single instruction, two tasks never get the same word.
uint32_t trng_read_seed(void);

// Fills the buffer. When the result is not TRNG_OK, the buffer is cleared.
trng_result_t trng_read(void *buffer, size_t length);

#ifdef __cplusplus
}
#endif

#endif
