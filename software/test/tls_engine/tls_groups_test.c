/* tls_groups_test.c: host test of the key-exchange groups tls_engine.c offers in its ClientHello.
 *
 * The unit under test is tls_engine.c itself, included below. The test opens a client session, takes the ClientHello
 * the engine produces and reads two extensions out of it:
 *   - supported_groups: the exact list and order the engine offers;
 *   - key_share: Mbed TLS 4 sends a key share only for the first supported group, so that group is the one every
 *     handshake does its ECDHE with (a server that wants another group answers with a HelloRetryRequest).
 * Expected: X25519, P-384, P-256, P-521, and an X25519 key share. Build and run with target/pc/linux/tlsguard (make groups).
 * Usage: tlsgroups     exit status 0 only when every check passes */

#include TLS_ENGINE_SRC // the engine under test (default: the tree's own tls_engine.c)

#include <stdio.h>
#include <string.h>
#include "mbedtls/ssl.h"
#include "psa/crypto.h"

int tlsguard_verbose;
char tlsguard_last_error[160];
static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
                              else { printf("  ok:   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define U16(p) ((unsigned)(((p)[0] << 8) | (p)[1]))

// Finds extension `type` in a ClientHello record; returns a pointer to its data and sets *len, or NULL
static const uint8_t *find_ext(const uint8_t *rec, size_t rec_len, unsigned type, size_t *len)
{
    const uint8_t *p = rec + 5 + 4;                // record header, handshake header
    const uint8_t *end = rec + rec_len;
    p += 2 + 32;                                   // legacy_version, random
    p += 1 + p[0];                                 // session id
    p += 2 + U16(p);                               // cipher suites
    p += 1 + p[0];                                 // compression methods
    size_t ext_total = U16(p);
    p += 2;
    if (p + ext_total > end) {
        return NULL;
    }
    end = p + ext_total;
    while (p + 4 <= end) {
        unsigned t = U16(p), l = U16(p + 2);
        if (t == type) {
            *len = l;
            return p + 4;
        }
        p += 4 + l;
    }
    return NULL;
}

int main(void)
{
    uint8_t ch[TLS_STEP_OUT_MAX], pin[TLS_PIN_LEN] = { 0 }, reason = 0;
    uint16_t ch_len = 0, pt = 0;
    tls_step_result_t r;
    printf("Mbed TLS %s\n", MBEDTLS_VERSION_STRING);
    if (psa_crypto_init() != PSA_SUCCESS) {
        return 2;
    }
    tls_open_params_t p = { .trust = TLS_TRUST_PIN, .opts = 0, .time_source = TLS_TIME_NONE, .pin = pin, .sni = "example.test", .sni_len = 12 };
    tls_close_all();
    CHECK(tls_open(0, 1, &p, &reason) == ESP_OK, "client opened (TLS 1.2 + 1.3 offered)");
    int ret = tls_step(0, 1, TLS_STEP_NO_READ, ch, 0, NULL, 0, ch, &ch_len, &pt, &r);
    CHECK(ret == 0 && ch_len > 9 && ch[0] == 22 && ch[5] == 1, "ClientHello produced (%u bytes)", ch_len);

    static const unsigned want[] = { 0x001d, 0x0018, 0x0017, 0x0019 };   // X25519, P-384, P-256, P-521
    size_t n = 0;
    const uint8_t *g = find_ext(ch, ch_len, 0x000a, &n);
    CHECK(g != NULL && n >= 2, "supported_groups extension present");
    if (g && n >= 2) {
        size_t cnt = U16(g) / 2;
        printf("  offered groups:");
        for (size_t i = 0; i < cnt && 2 + 2 * i + 2 <= n; i++) {
            printf(" 0x%04x", U16(g + 2 + 2 * i));
        }
        printf("\n");
        CHECK(cnt == 4, "exactly four groups offered (%u)", (unsigned)cnt);
        for (size_t i = 0; i < 4 && i < cnt; i++) {
            CHECK(U16(g + 2 + 2 * i) == want[i], "group #%u is 0x%04x (got 0x%04x)", (unsigned)i, want[i], U16(g + 2 + 2 * i));
        }
    }
    const uint8_t *ks = find_ext(ch, ch_len, 0x0033, &n);
    CHECK(ks != NULL && n >= 6, "key_share extension present");
    if (ks && n >= 6) {
        printf("  first key share group: 0x%04x, %u shares bytes\n", U16(ks + 2), U16(ks));
        CHECK(U16(ks + 2) == 0x001d, "the first key share is X25519 (0x001d), got 0x%04x", U16(ks + 2));
        CHECK(U16(ks + 4) == 32, "the X25519 share is one 32-byte point (got %u)", U16(ks + 4));
    }
    tls_close_all();
    printf("%s (%d failed checks)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
