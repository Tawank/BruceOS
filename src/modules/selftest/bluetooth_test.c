#include "bluetooth_test.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/bluetooth.h"

#include "core/bluetooth/bluetooth_internal.h"
#include "core/hid/hid_gamepad.h"
#include "core_sdk/input.h"

bool selftest__run_bluetooth_hid_keyboard_translation_case(void) {
    (void)input__flush();
    bluetooth_hid_host__reset_input_state();
    const uint8_t press[8] = {0x02, 0, 0x04, 0, 0, 0, 0, 0};
    const uint8_t release[8] = {0};
    if (bluetooth_hid_host__translate_keyboard_report(press, sizeof(press)) != BRUCE_OK ||
        bluetooth_hid_host__translate_keyboard_report(release, sizeof(release)) != BRUCE_OK) {
        printf("[selftest] bluetooth-hid/keyboard: FAIL, translation error\n");
        return false;
    }
    bruce_input_event_t event;
    bool press_ok = input__read(&event, 0) == BRUCE_OK && event.type == BRUCE_INPUT_KEY &&
                    event.action == BRUCE_INPUT_PRESS && event.code == 'A';
    bool release_ok = input__read(&event, 0) == BRUCE_OK && event.type == BRUCE_INPUT_KEY &&
                      event.action == BRUCE_INPUT_RELEASE && event.code == 'A';
    bool ok = press_ok && release_ok;
    printf("[selftest] bluetooth-hid/keyboard: %s\n", ok ? "OK" : "FAIL");
    return ok;
}

bool selftest__run_bluetooth_hid_validation_case(void) {
    uint8_t short_report[2] = {0};
    bool ok = bluetooth_hid_host__translate_keyboard_report(NULL, 8) == BRUCE_ERR_INVALID_ARGUMENT &&
              bluetooth_hid_host__translate_keyboard_report(short_report, sizeof(short_report)) ==
                  BRUCE_ERR_INVALID_ARGUMENT &&
              bluetooth_hid_host__translate_gamepad_report(NULL, 7) == BRUCE_ERR_INVALID_ARGUMENT &&
              bluetooth_hid_host__translate_gamepad_report(short_report, sizeof(short_report)) ==
                  BRUCE_ERR_INVALID_ARGUMENT;
    printf("[selftest] bluetooth-hid/validation: %s\n", ok ? "OK" : "FAIL");
    return ok;
}

bool selftest__run_bluetooth_ble_address_case(void) {
    bluetooth__device_t device = {0};
    const uint8_t expected[] = {0xaa, 0x00, 0x1b, 0x02, 0x33, 0xff};
    bool ok = bluetooth__parse_address("Aa:00:1b:02:33:FF", device.address) == BRUCE_OK &&
              memcmp(device.address, expected, sizeof(expected)) == 0 &&
              bluetooth__parse_address("AA:00:1B:02:33:FG", device.address) == BRUCE_ERR_INVALID_ARGUMENT &&
              bluetooth__parse_address("AA:00:1B:02:33:FF!", device.address) == BRUCE_ERR_INVALID_ARGUMENT &&
              bluetooth__parse_address("AA-00-1B-02-33-FF", device.address) == BRUCE_ERR_INVALID_ARGUMENT &&
              bluetooth__parse_address(NULL, device.address) == BRUCE_ERR_INVALID_ARGUMENT;
    printf("[selftest] bluetooth/ble-address: %s\n", ok ? "OK" : "FAIL");
    return ok;
}

bool selftest__run_bluetooth_ble_gamepad_case(void) {
    /* Generic Desktop Game Pad, signed X/Y and two buttons. GATT gives the
     * report ID separately, so the minimum notification size excludes it. */
    static const uint8_t descriptor[] = {
        0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x03,
        0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f,
        0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x02, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0xc0,
    };
    hid_gamepad_layout_t layout;
    hid_gamepad_state_t state;
    const uint8_t report[] = {3, 0x7f, 0x81, 2};
    bool ok = hid_gamepad__parse(&layout, descriptor, sizeof(descriptor)) &&
              hid_gamepad__report_size(&layout, 1) == 0 && hid_gamepad__report_size(&layout, 3) == 3 &&
              hid_gamepad__read(&layout, report, sizeof(report), &state) &&
              state.axes[0] == 127 && state.axes[1] == -127 && state.buttons == (1u << HID_GAMEPAD_A);
    uint8_t unnumbered[sizeof(descriptor) - 2];
    memcpy(unnumbered, descriptor, 6);
    memcpy(unnumbered + 6, descriptor + 8, sizeof(descriptor) - 8);
    ok = ok && hid_gamepad__parse(&layout, unnumbered, sizeof(unnumbered)) &&
         hid_gamepad__report_size(&layout, 0) == 3 && hid_gamepad__report_size(&layout, 3) == 0 &&
         hid_gamepad__read(&layout, report + 1, sizeof(report) - 1, &state) &&
         state.axes[0] == 127 && state.axes[1] == -127 && state.buttons == (1u << HID_GAMEPAD_A);
    printf("[selftest] bluetooth/ble-gamepad: %s\n", ok ? "OK" : "FAIL");
    return ok;
}
