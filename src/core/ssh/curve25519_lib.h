#pragma once

/* The curve25519 library in /lib (curve25519_lib.c): wolfSSL's fast
 * Curve25519 and Ed25519 math. The firmware has only wolfSSL's small version,
 * over ten times slower, and uses this one when it is installed
 * (curve25519_fast.c). Every value is 32 bytes, little-endian, so neither side
 * depends on the other's wolfSSL types. */

#include <stdint.h>

/* Bump on any change below; Core ignores a library built for another. */
#define CURVE25519_LIB_ABI 1

typedef struct {
    uint32_t abi;
    /* out = scalar * point on Curve25519, blinded with 64 random bytes. 0 on success. */
    int (*x25519)(uint8_t *out, const uint8_t *scalar, const uint8_t *point, const uint8_t *random);
    /* (x, y) = a * B, with B Ed25519's base point. */
    void (*ed25519_base)(uint8_t *x, uint8_t *y, const uint8_t *a);
    /* (x, y) = a * (ax, ay) + b * B. 0 on success. Not constant time: public values only. */
    int (*ed25519_double)(
        uint8_t *x, uint8_t *y, const uint8_t *a, const uint8_t *ax, const uint8_t *ay, const uint8_t *b
    );
    /* (x, y) = the negated point of a public key. 0 on success. */
    int (*ed25519_negated_key)(uint8_t *x, uint8_t *y, const uint8_t *key);
} curve25519_lib_t;
