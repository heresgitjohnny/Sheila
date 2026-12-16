// The client side of Cognito's SRP sign-in, so the password never leaves the device.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "mbedtls/bignum.h"

#define SRP_HEX 776  // 768 digits plus the working space that mbedTLS asks for

typedef struct {
    mbedtls_mpi N, g, a, A;
} srp_t;

// secret_a is 128 random bytes. Fills A_hex with SRP_A. Returns 0 on success.
int srp_begin(srp_t *srp, const uint8_t secret_a[128], char A_hex[SRP_HEX]);

// Writes PASSWORD_CLAIM_SIGNATURE as base64. pool is the part of the user pool ID after "_".
int srp_sign(srp_t *srp, const char *pool, const char *user, const char *password,
             const char *salt_hex, const char *B_hex, const char *secret_block_b64,
             const char *timestamp, char signature[64]);

void srp_free(srp_t *srp);
