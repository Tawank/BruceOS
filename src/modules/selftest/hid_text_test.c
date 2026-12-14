#include "hid_text_test.h"

#include <stdio.h>

#include "core/hid/hid_keyboard.h"
#include "core/hid/hid_text.h"
#include "core_sdk/input.h"

/* Every printable ASCII character typed by hid_text__key() (USB HID mode)
 * reads back as itself through hid_keyboard__report() (USB host and
 * Bluetooth keyboards): the two US-layout tables agree. */
bool selftest__run_hid_text_round_trip_case(void) {
    (void)input__flush();
    hid_keyboard_t keyboard = {0};
    for (char c = 0x20; c < 0x7f; ++c) {
        uint8_t usage = 0;
        bool shift = false;
        if (!hid_text__key(c, &usage, &shift)) {
            printf("[selftest] hid-text/round-trip: FAIL, no key for '%c'\n", c);
            return false;
        }
        const uint8_t press[8] = {shift ? 0x02 : 0x00, 0, usage, 0, 0, 0, 0, 0};
        const uint8_t release[8] = {0};
        bruce_input_event_t event = {0};
        bool ok = hid_keyboard__report(&keyboard, press, sizeof(press)) == BRUCE_OK &&
                  hid_keyboard__report(&keyboard, release, sizeof(release)) == BRUCE_OK &&
                  input__read(&event, 0) == BRUCE_OK && event.action == BRUCE_INPUT_PRESS;
        int32_t code = event.code;
        (void)input__flush();
        if (!ok || code != c) {
            printf("[selftest] hid-text/round-trip: FAIL, '%c' read back as %ld\n", c, (long)code);
            return false;
        }
    }
    /* The \| key's other codes, on non-US keyboards. */
    static const uint8_t backslash[] = {0x32, 0x64};
    for (size_t i = 0; i < 2 * sizeof(backslash); ++i) {
        bool shift = i % 2 != 0;
        const uint8_t press[8] = {shift ? 0x02 : 0x00, 0, backslash[i / 2], 0, 0, 0, 0, 0};
        bruce_input_event_t event = {0};
        bool read = hid_keyboard__report(&keyboard, press, sizeof(press)) == BRUCE_OK &&
                    input__read(&event, 0) == BRUCE_OK && event.code == (shift ? '|' : '\\');
        hid_keyboard__release_all(&keyboard);
        (void)input__flush();
        if (!read) {
            printf("[selftest] hid-text/round-trip: FAIL, key 0x%02x\n", backslash[i / 2]);
            return false;
        }
    }
    uint8_t usage = 0;
    bool ok = hid_text__key('\n', &usage, NULL) && usage == 0x28 && !hid_text__key((char)0x80, &usage, NULL);
    printf("[selftest] hid-text/round-trip: %s\n", ok ? "OK" : "FAIL");
    return ok;
}
