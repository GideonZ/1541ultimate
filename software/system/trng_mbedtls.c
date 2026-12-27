/*
 * trng_mbedtls.c
 *
 * Entropy source for mbedTLS. Build mbedTLS with these settings:
 *
 *   #define MBEDTLS_ENTROPY_HARDWARE_ALT
 *   #define MBEDTLS_NO_PLATFORM_ENTROPY
 *
 * mbedtls_entropy_init() then adds this function as a strong source, and
 * mbedtls_entropy_func() uses it to seed the CTR_DRBG or HMAC_DRBG.
 */
#include "trng.h"
#include "trng_mbedtls.h"

#define ERR_ENTROPY_SOURCE_FAILED (-0x003C) // MBEDTLS_ERR_ENTROPY_SOURCE_FAILED

int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    *olen = 0;
    if (trng_read(output, len) != TRNG_OK) {
        return ERR_ENTROPY_SOURCE_FAILED;
    }
    *olen = len;
    return 0;
}
