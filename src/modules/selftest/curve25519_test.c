/* wolfSSL's Curve25519 and Ed25519 against RFC 7748 and RFC 8032 vectors, in
 * the firmware's small version and through the curve25519 library
 * (core/ssh/curve25519_fast.c). */
#include "curve25519_test.h"

#include <string.h>

/* selftest_output.h's printf would break the log headers wolfSSL includes. */
#undef printf
#include "wolfssl/wolfcrypt/settings.h"

#include "wolfssl/wolfcrypt/curve25519.h"
#include "wolfssl/wolfcrypt/ed25519.h"

#include "core/ssh/curve25519_fast.h"
#include "core/storage/storage.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"
#include "sdkconfig.h"

/* RFC 7748 6.1: Alice's private key (clamped), Bob's public key, the shared secret. */
static const uint8_t s_alice[32] = {
    0x70, 0x07, 0x6d, 0x0a, 0x73, 0x18, 0xa5, 0x7d, 0x3c, 0x16, 0xc1, 0x72, 0x51, 0xb2, 0x66, 0x45,
    0xdf, 0x4c, 0x2f, 0x87, 0xeb, 0xc0, 0x99, 0x2a, 0xb1, 0x77, 0xfb, 0xa5, 0x1d, 0xb9, 0x2c, 0x6a,
};
static const uint8_t s_bob[32] = {
    0xde, 0x9e, 0xdb, 0x7d, 0x7b, 0x7d, 0xc1, 0xb4, 0xd3, 0x5b, 0x61, 0xc2, 0xec, 0xe4, 0x35, 0x37,
    0x3f, 0x83, 0x43, 0xc8, 0x5b, 0x78, 0x67, 0x4d, 0xad, 0xfc, 0x7e, 0x14, 0x6f, 0x88, 0x2b, 0x4f,
};
static const uint8_t s_shared[32] = {
    0x4a, 0x5d, 0x9d, 0x5b, 0xa4, 0xce, 0x2d, 0xe1, 0x72, 0x8e, 0x3b, 0xf4, 0x80, 0x35, 0x0f, 0x25,
    0xe0, 0x7e, 0x21, 0xc9, 0x47, 0xd1, 0x9e, 0x33, 0x76, 0xf0, 0x9b, 0x3c, 0x1e, 0x16, 0x17, 0x42,
};
/* RFC 8032 7.1, test 2: the one-byte message 0x72. */
static const uint8_t s_secret[32] = {
    0x4c, 0xcd, 0x08, 0x9b, 0x28, 0xff, 0x96, 0xda, 0x9d, 0xb6, 0xc3, 0x46, 0xec, 0x11, 0x4e, 0x0f,
    0x5b, 0x8a, 0x31, 0x9f, 0x35, 0xab, 0xa6, 0x24, 0xda, 0x8c, 0xf6, 0xed, 0x4f, 0xb8, 0xa6, 0xfb,
};
static const uint8_t s_public[32] = {
    0x3d, 0x40, 0x17, 0xc3, 0xe8, 0x43, 0x89, 0x5a, 0x92, 0xb7, 0x0a, 0xa7, 0x4d, 0x1b, 0x7e, 0xbc,
    0x9c, 0x98, 0x2c, 0xcf, 0x2e, 0xc4, 0x96, 0x8c, 0xc0, 0xcd, 0x55, 0xf1, 0x2a, 0xf4, 0x66, 0x0c,
};
static const uint8_t s_signature[64] = {
    0x92, 0xa0, 0x09, 0xa9, 0xf0, 0xd4, 0xca, 0xb8, 0x72, 0x0e, 0x82, 0x0b, 0x5f, 0x64, 0x25, 0x40,
    0xa2, 0xb2, 0x7b, 0x54, 0x16, 0x50, 0x3f, 0x8f, 0xb3, 0x76, 0x22, 0x23, 0xeb, 0xdb, 0x69, 0xda,
    0x08, 0x5a, 0xc1, 0xe4, 0x3e, 0x15, 0x99, 0x6e, 0x45, 0x8f, 0x36, 0x13, 0xd0, 0xf1, 0x1d, 0x8c,
    0x38, 0x7b, 0x2e, 0xae, 0xb4, 0x30, 0x2a, 0xee, 0xb0, 0x0d, 0x29, 0x16, 0x12, 0xbb, 0x0c, 0x00,
};
static const uint8_t s_message[1] = {0x72};

/* 0, or the number of the step that failed. */
static int curve25519_test__vectors(void) {
    uint8_t shared[32] = {0};
    if (wc_curve25519_generic(32, shared, 32, s_alice, 32, s_bob) != 0 || memcmp(shared, s_shared, 32) != 0) {
        return 1;
    }
    ed25519_key key;
    if (wc_ed25519_init(&key) != 0) return 2;
    int failed = 0;
    uint8_t public_key[32] = {0};
    uint8_t signature[64] = {0};
    word32 size = sizeof(signature);
    int valid = 0;
    if (wc_ed25519_import_private_only(s_secret, 32, &key) != 0 ||
        wc_ed25519_make_public(&key, public_key, 32) != 0 || memcmp(public_key, s_public, 32) != 0) {
        failed = 3;
    } else if (wc_ed25519_import_private_key(s_secret, 32, s_public, 32, &key) != 0) {
        failed = 4;
    } else if (wc_ed25519_sign_msg(s_message, 1, signature, &size, &key) != 0 ||
               memcmp(signature, s_signature, 64) != 0) {
        failed = 5;
    } else if (wc_ed25519_verify_msg(s_signature, 64, s_message, 1, &valid, &key) != 0 || valid != 1) {
        failed = 6;
    } else {
        signature[3] ^= 1;
        (void)wc_ed25519_verify_msg(signature, 64, s_message, 1, &valid, &key);
        if (valid != 0) failed = 7;
    }
    wc_ed25519_free(&key);
    return failed;
}

#if CONFIG_BRUCE_QEMU_TEST_MODE
extern const uint8_t _binary_selftest_curve25519_lib_start[];
extern const uint8_t _binary_selftest_curve25519_lib_end[];

static bool curve25519_test__install(const char *path) {
    size_t size = (size_t)(_binary_selftest_curve25519_lib_end - _binary_selftest_curve25519_lib_start);
    (void)storage__mkdir_internal("/lib");
    bruce_file_id_t file;
    uint32_t flags = BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_TRUNCATE;
    if (storage__open(path, flags, &file) != BRUCE_OK) return false;
    size_t written = 0;
    bool ok = storage__write(file, _binary_selftest_curve25519_lib_start, size, &written) == BRUCE_OK &&
              written == size;
    storage__close(file);
    return ok;
}
#endif

bool selftest__run_curve25519_case(void) {
    uint64_t start = runtime__now();
    int small = curve25519_test__vectors();
    unsigned small_ms = (unsigned)(runtime__now() - start);
    bool ok = small == 0;
#if CONFIG_BRUCE_QEMU_TEST_MODE
    static const char path[] = "/lib/curve25519_" CONFIG_IDF_TARGET ".so";
    ok = curve25519_test__install(path) && ok;
#endif
    lib_handle_t *lib = curve25519_fast__begin();
    bool loaded = lib != NULL;
    int fast = 0;
    unsigned fast_ms = 0;
    if (loaded) {
        ok = curve25519_fast__begin() == NULL && ok; /* no nesting */
        start = runtime__now();
        fast = curve25519_test__vectors();
        fast_ms = (unsigned)(runtime__now() - start);
        curve25519_fast__end(lib);
    }
    ok = ok && fast == 0;
#if CONFIG_BRUCE_QEMU_TEST_MODE
    ok = ok && loaded;
    (void)storage__remove(path);
#endif
    stdio__printf(
        "[selftest] ssh/curve25519: %s (firmware step %d, %u ms; library %s, step %d, %u ms)\n",
        ok ? "OK" : "FAIL", small, small_ms, loaded ? "loaded" : "not loaded", fast, fast_ms
    );
    return ok;
}
