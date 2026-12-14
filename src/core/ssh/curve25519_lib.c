/* The curve25519 library (curve25519_lib.h). Not part of the firmware:
 * src/CMakeLists.txt compiles it with wolfSSL's fast fe_operations.c and
 * ge_operations.c for tools/build_libs.py. */
#include "curve25519_lib.h"

#include <stdlib.h>
#include <string.h>

#include "wolfssl/wolfcrypt/settings.h"

#include "wolfssl/wolfcrypt/fe_operations.h"
#include "wolfssl/wolfcrypt/ge_operations.h"

#if defined(CURVE25519_SMALL) || defined(ED25519_SMALL) || !defined(WOLFSSL_CURVE25519_BLINDING)
#error "the curve25519 library needs wolfSSL's fast, blinded version"
#endif

/* What wolfSSL's XMALLOC() and XFREE() call on ESP-IDF, for libraries. */
void *wc_debug_pvPortMalloc(size_t size, const char *file, int line, const char *function) {
    (void)file;
    (void)line;
    (void)function;
    return malloc(size);
}
void vPortFree(void *pointer);
void vPortFree(void *pointer) { free(pointer); }

/* curve25519_smul_blind() of wolfSSL's curve25519.c, with the random bytes given. */
static int curve25519_lib__x25519(
    uint8_t *out, const uint8_t *scalar, const uint8_t *point, const uint8_t *random
) {
    uint8_t mask[32];
    uint8_t blinded[32];
    uint8_t z[32];
    memcpy(mask, random, sizeof(mask));
    memcpy(z, random + sizeof(mask), sizeof(z));
    mask[31] &= 0x7f;
    /* Any z from 1 to p - 1 will do. */
    z[0] |= 1;
    z[31] &= 0x3f;
    /* blinded = scalar ^ 2 * scalar ^ mask */
    uint8_t carry = 0;
    for (int i = 0; i < 32; ++i) {
        blinded[i] = (uint8_t)(scalar[i] ^ (uint8_t)(scalar[i] << 1) ^ carry ^ mask[i]);
        carry = scalar[i] >> 7;
    }
    return curve25519_blind(out, blinded, mask, point, z);
}

static void curve25519_lib__affine(uint8_t *x, uint8_t *y, const fe X, const fe Y, const fe Z) {
    fe inverse;
    fe value;
    fe_invert(inverse, Z);
    fe_mul(value, X, inverse);
    fe_tobytes(x, value);
    fe_mul(value, Y, inverse);
    fe_tobytes(y, value);
}

static void curve25519_lib__base(uint8_t *x, uint8_t *y, const uint8_t *a) {
    ge_p3 point;
    ge_scalarmult_base(&point, a);
    curve25519_lib__affine(x, y, point.X, point.Y, point.Z);
}

static int curve25519_lib__double(
    uint8_t *x, uint8_t *y, const uint8_t *a, const uint8_t *ax, const uint8_t *ay, const uint8_t *b
) {
    ge_p3 key;
    ge_p2 point;
    fe_frombytes(key.X, ax);
    fe_frombytes(key.Y, ay);
    fe_1(key.Z);
    fe_mul(key.T, key.X, key.Y);
    int rc = ge_double_scalarmult_vartime(&point, a, &key, b);
    if (rc == 0) curve25519_lib__affine(x, y, point.X, point.Y, point.Z);
    return rc;
}

static int curve25519_lib__negated_key(uint8_t *x, uint8_t *y, const uint8_t *key) {
    ge_p3 point;
    int rc = ge_frombytes_negate_vartime(&point, key);
    if (rc == 0) curve25519_lib__affine(x, y, point.X, point.Y, point.Z);
    return rc;
}

static const curve25519_lib_t s_lib = {
    .abi = CURVE25519_LIB_ABI,
    .x25519 = curve25519_lib__x25519,
    .ed25519_base = curve25519_lib__base,
    .ed25519_double = curve25519_lib__double,
    .ed25519_negated_key = curve25519_lib__negated_key,
};

const curve25519_lib_t *lib_main(void);
const curve25519_lib_t *lib_main(void) { return &s_lib; }
