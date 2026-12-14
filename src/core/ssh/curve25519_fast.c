/* Runs wolfSSL's Curve25519 and Ed25519 math in the curve25519 library
 * (curve25519_lib.h) when a task has it loaded. The linker sends wolfSSL's
 * calls to the functions here (--wrap, src/CMakeLists.txt). Targets
 * without /lib builds (RISC-V) keep the fast version in the firmware. */
#include "curve25519_fast.h"

#include <string.h>

#include "curve25519_lib.h"
#include "esp_log.h"
#include "esp_random.h"
#include "wolfssl/wolfcrypt/settings.h"

#include "wolfssl/wolfcrypt/fe_operations.h"
#include "wolfssl/wolfcrypt/ge_operations.h"

#ifdef CURVED25519_SMALL

#define CURVE25519_FAST__LIB "curve25519"

static const char *const TAG = "curve25519";

/* Per task: a task that is killed leaves nothing behind, and its process
 * closes the library. */
static __thread const curve25519_lib_t *t_api;

lib_handle_t *curve25519_fast__begin(void) {
    if (t_api != NULL) return NULL;
    lib_handle_t *lib = NULL;
    const void *api = NULL;
    if (lib__open(CURVE25519_FAST__LIB, &lib, &api) != BRUCE_OK) return NULL;
    const curve25519_lib_t *curve = api;
    if (curve->abi != CURVE25519_LIB_ABI) {
        ESP_LOGW(TAG, "/lib/%s is for another firmware version", CURVE25519_FAST__LIB);
        lib__close(lib);
        return NULL;
    }
    t_api = curve;
    return lib;
}

void curve25519_fast__end(lib_handle_t *lib) {
    if (lib == NULL) return;
    t_api = NULL;
    lib__close(lib);
}

int __real_curve25519(byte *q, const byte *n, const byte *p);
int __wrap_curve25519(byte *q, const byte *n, const byte *p);
int __wrap_curve25519(byte *q, const byte *n, const byte *p) {
    if (t_api == NULL) return __real_curve25519(q, n, p);
    uint8_t random[64];
    esp_fill_random(random, sizeof(random));
    return t_api->x25519(q, n, p, random);
}

/* The library gives x and y; wolfSSL's points also carry Z = 1 and T = x * y. */
static void curve25519_fast__complete(ge_p3 *point) {
    fe_load(point->Z, 1);
    fe_mul__distinct(point->T, point->X, point->Y);
}

void __real_ge_scalarmult_base(ge_p3 *h, const unsigned char *a);
void __wrap_ge_scalarmult_base(ge_p3 *h, const unsigned char *a);
void __wrap_ge_scalarmult_base(ge_p3 *h, const unsigned char *a) {
    if (t_api == NULL) {
        __real_ge_scalarmult_base(h, a);
        return;
    }
    t_api->ed25519_base(h->X, h->Y, a);
    curve25519_fast__complete(h);
}

int __real_ge_frombytes_negate_vartime(ge_p3 *h, const unsigned char *s);
int __wrap_ge_frombytes_negate_vartime(ge_p3 *h, const unsigned char *s);
int __wrap_ge_frombytes_negate_vartime(ge_p3 *h, const unsigned char *s) {
    if (t_api == NULL) return __real_ge_frombytes_negate_vartime(h, s);
    int rc = t_api->ed25519_negated_key(h->X, h->Y, s);
    if (rc == 0) curve25519_fast__complete(h);
    return rc;
}

int __real_ge_double_scalarmult_vartime(
    ge_p2 *r, const unsigned char *a, const ge_p3 *A, const unsigned char *b
);
int __wrap_ge_double_scalarmult_vartime(
    ge_p2 *r, const unsigned char *a, const ge_p3 *A, const unsigned char *b
);
int __wrap_ge_double_scalarmult_vartime(
    ge_p2 *r, const unsigned char *a, const ge_p3 *A, const unsigned char *b
) {
    if (t_api == NULL || memcmp(A->Z, f25519_one, F25519_SIZE) != 0) {
        return __real_ge_double_scalarmult_vartime(r, a, A, b);
    }
    byte x[F25519_SIZE];
    byte y[F25519_SIZE];
    lm_copy(x, A->X);
    lm_copy(y, A->Y);
    fe_normalize(x);
    fe_normalize(y);
    int rc = t_api->ed25519_double(r->X, r->Y, a, x, y, b);
    fe_load(r->Z, 1);
    return rc;
}

void __real_ge_tobytes(unsigned char *s, const ge_p2 *h);
void __wrap_ge_tobytes(unsigned char *s, const ge_p2 *h);
void __wrap_ge_tobytes(unsigned char *s, const ge_p2 *h) {
    if (memcmp(h->Z, f25519_one, F25519_SIZE) != 0) {
        __real_ge_tobytes(s, h);
        return;
    }
    /* Z = 1, as from the library: no slow division needed. */
    byte x[F25519_SIZE];
    lm_copy(x, h->X);
    fe_normalize(x);
    lm_copy(s, h->Y);
    fe_normalize(s);
    s[31] |= (byte)((x[0] & 1) << 7);
}

#else

lib_handle_t *curve25519_fast__begin(void) { return NULL; }
void curve25519_fast__end(lib_handle_t *lib) { (void)lib; }

#endif
