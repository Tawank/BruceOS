#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A gamepad (USB or Bluetooth) as Bruce's input events. */

/* Bits of hid_gamepad_state_t.buttons: first the buttons, in the order of
 * BRUCE_INPUT_CODE_BUTTON_A and up, then the one in the middle and the D-pad. */
enum {
    HID_GAMEPAD_A,
    HID_GAMEPAD_B,
    HID_GAMEPAD_C,
    HID_GAMEPAD_X,
    HID_GAMEPAD_Y,
    HID_GAMEPAD_L1,
    HID_GAMEPAD_R1,
    HID_GAMEPAD_L2,
    HID_GAMEPAD_R2,
    HID_GAMEPAD_START,
    HID_GAMEPAD_SELECT,
    HID_GAMEPAD_THUMB_L,
    HID_GAMEPAD_THUMB_R,
    HID_GAMEPAD_HOME,
    HID_GAMEPAD_UP,
    HID_GAMEPAD_RIGHT,
    HID_GAMEPAD_DOWN,
    HID_GAMEPAD_LEFT,
    HID_GAMEPAD_BUTTONS,
};

/* Of hid_gamepad_state_t.axes: the sticks -127..127, right and down
 * positive, and the triggers 0..127. In the order of BRUCE_INPUT_CODE_GAMEPAD_AXIS_X and up. */
enum {
    HID_GAMEPAD_LEFT_X,
    HID_GAMEPAD_LEFT_Y,
    HID_GAMEPAD_RIGHT_X,
    HID_GAMEPAD_RIGHT_Y,
    HID_GAMEPAD_LEFT_TRIGGER,
    HID_GAMEPAD_RIGHT_TRIGGER,
    HID_GAMEPAD_AXES,
};

typedef struct {
    uint32_t buttons;
    int8_t axes[HID_GAMEPAD_AXES];
} hid_gamepad_state_t;

/* The D-pad's bits for a hat: 0 is up, then clockwise to 7; none above. */
uint32_t hid_gamepad__hat(uint32_t hat);

/* Injects what changed from `shown` to `now`, the axes only with `axes`, and
 * notes it in `shown`. What the input queue had no room for stays for the next call. */
void hid_gamepad__inject(hid_gamepad_state_t *shown, const hid_gamepad_state_t *now, bool axes);

/* One value in a report. */
typedef struct {
    uint16_t bit;
    uint8_t size; /* In bits; 0 if the gamepad has none. */
    uint8_t report_id;
    int32_t min, max;
} hid_gamepad__field_t;

#define HID_GAMEPAD__FIELDS 9 /* See hid_gamepad.c. */
#define HID_GAMEPAD__LAYOUT_BUTTONS 16

/* Where a HID gamepad's report has what, from its report descriptor. */
typedef struct {
    bool report_ids;
    hid_gamepad__field_t fields[HID_GAMEPAD__FIELDS];
    hid_gamepad__field_t buttons[HID_GAMEPAD__LAYOUT_BUTTONS];
} hid_gamepad_layout_t;

/* False if the descriptor has no gamepad or joystick. */
bool hid_gamepad__parse(hid_gamepad_layout_t *layout, const uint8_t *descriptor, size_t length);

/* Number of payload bytes needed for this report, excluding its ID.
 * Zero if it does not carry both stick axes. */
size_t hid_gamepad__report_size(const hid_gamepad_layout_t *layout, uint8_t report_id);

/* Reads one report into `state`; false if it is another one. */
bool hid_gamepad__read(
    const hid_gamepad_layout_t *layout, const uint8_t *data, size_t length, hid_gamepad_state_t *state
);

/* The same for the USB reports of Xbox gamepads, which aren't HID: the
 * Xbox 360's (XInput, as most others' "X" mode), and the Xbox One's and later. */
bool hid_gamepad__read_xbox360(const uint8_t *data, size_t length, hid_gamepad_state_t *state);
bool hid_gamepad__read_xbox_one(const uint8_t *data, size_t length, hid_gamepad_state_t *state);
