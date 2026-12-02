#include "hid_text.h"

/* US layout, the reverse of hid_keyboard__code(). */
bool hid_text__key(char c, uint8_t *out_usage, bool *out_shift) {
    uint8_t usage = 0;
    bool shift = false;
    if (c >= 'a' && c <= 'z') {
        usage = (uint8_t)(0x04 + c - 'a');
    } else if (c >= 'A' && c <= 'Z') {
        usage = (uint8_t)(0x04 + c - 'A');
        shift = true;
    } else if (c >= '1' && c <= '9') {
        usage = (uint8_t)(0x1e + c - '1');
    } else if (c == '0') {
        usage = 0x27;
    } else {
        static const char shifted_digits[] = "!@#$%^&*()";
        for (int i = 0; shifted_digits[i] != '\0'; ++i) {
            if (c == shifted_digits[i]) {
                usage = (uint8_t)(0x1e + i);
                shift = true;
            }
        }
        /* Punctuation keys 0x2d..0x38 (0x32 is the non-US '#' key): unshifted, shifted. */
        static const char plain[] = "-=[]\\\0;'`,./";
        static const char shifted[] = "_+{}|\0:\"~<>?";
        for (int i = 0; usage == 0 && i < (int)sizeof(plain) - 1; ++i) {
            if (plain[i] == '\0') continue;
            if (c == plain[i]) usage = (uint8_t)(0x2d + i);
            if (c == shifted[i]) {
                usage = (uint8_t)(0x2d + i);
                shift = true;
            }
        }
        switch (c) {
            case '\n': usage = 0x28; break;
            case 0x1b: usage = 0x29; break;
            case '\b': usage = 0x2a; break;
            case '\t': usage = 0x2b; break;
            case ' ': usage = 0x2c; break;
            default: break;
        }
    }
    if (usage == 0) return false;
    if (out_usage != NULL) *out_usage = usage;
    if (out_shift != NULL) *out_shift = shift;
    return true;
}
