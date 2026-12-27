#ifndef TRNG_MBEDTLS_H
#define TRNG_MBEDTLS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Same declaration as in entropy_poll.h of mbedTLS
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen);

#ifdef __cplusplus
}
#endif

#endif
