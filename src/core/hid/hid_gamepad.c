#include "core/hid/hid_gamepad.h"

#include <stdlib.h>
#include <string.h>

#include "core_sdk/input.h"

#define HID_GAMEPAD__STILL 8         /* Of 127: a stick at rest isn't quite centered. */
#define HID_GAMEPAD__TRIGGER_DOWN 40 /* Of 127: an analog trigger also counts as L2 or R2. */
#define HID_GAMEPAD__BIT(button) (1u << HID_GAMEPAD_##button)

/* ---- Events ---------------------------------------------------------------- */

static int32_t hid_gamepad__code(int button) {
    switch (button) {
        case HID_GAMEPAD_HOME: return BRUCE_INPUT_CODE_HOME;
        case HID_GAMEPAD_UP: return BRUCE_INPUT_CODE_UP;
        case HID_GAMEPAD_RIGHT: return BRUCE_INPUT_CODE_RIGHT;
        case HID_GAMEPAD_DOWN: return BRUCE_INPUT_CODE_DOWN;
        case HID_GAMEPAD_LEFT: return BRUCE_INPUT_CODE_LEFT;
        default: return BRUCE_INPUT_CODE_BUTTON_A + button;
    }
}

static bool hid_gamepad__send(bruce_input_action_t action, int32_t code, int32_t value) {
    const bruce_input_event_t event = {
        .type = BRUCE_INPUT_BUTTON,
        .action = action,
        .code = code,
        .value = value,
    };
    return input__inject(&event) != BRUCE_ERR_BUSY;
}

void hid_gamepad__inject(hid_gamepad_state_t *shown, const hid_gamepad_state_t *now, bool axes) {
    uint32_t changed = shown->buttons ^ now->buttons;
    for (int i = 0; changed != 0 && i < HID_GAMEPAD_BUTTONS; ++i) {
        uint32_t bit = 1u << i;
        if ((changed & bit) == 0) continue;
        bool down = (now->buttons & bit) != 0;
        if (!hid_gamepad__send(down ? BRUCE_INPUT_PRESS : BRUCE_INPUT_RELEASE, hid_gamepad__code(i), down))
            return;
        shown->buttons ^= bit;
    }
    for (int i = 0; axes && i < HID_GAMEPAD_AXES; ++i) {
        if (shown->axes[i] == now->axes[i]) continue;
        if (!hid_gamepad__send(BRUCE_INPUT_CHANGE, BRUCE_INPUT_CODE_GAMEPAD_AXIS_X + i, now->axes[i])) return;
        shown->axes[i] = now->axes[i];
    }
}

/* ---- Values ---------------------------------------------------------------- */

uint32_t hid_gamepad__hat(uint32_t hat) {
    static const uint32_t directions[] = {
        HID_GAMEPAD__BIT(UP),
        HID_GAMEPAD__BIT(UP) | HID_GAMEPAD__BIT(RIGHT),
        HID_GAMEPAD__BIT(RIGHT),
        HID_GAMEPAD__BIT(RIGHT) | HID_GAMEPAD__BIT(DOWN),
        HID_GAMEPAD__BIT(DOWN),
        HID_GAMEPAD__BIT(DOWN) | HID_GAMEPAD__BIT(LEFT),
        HID_GAMEPAD__BIT(LEFT),
        HID_GAMEPAD__BIT(LEFT) | HID_GAMEPAD__BIT(UP),
    };
    return hat < 8 ? directions[hat] : 0;
}

/* `value` between min and max, as from..127. */
static int8_t hid_gamepad__scale(int32_t value, int32_t min, int32_t max, int from) {
    if (max <= min) return 0;
    if (value < min) value = min;
    if (value > max) value = max;
    int scaled = (int)(((int64_t)value - min) * (127 - from) / ((int64_t)max - min)) + from;
    return (int8_t)(from < 0 && abs(scaled) < HID_GAMEPAD__STILL ? 0 : scaled);
}

static void hid_gamepad__set_triggers(hid_gamepad_state_t *state, int8_t left, int8_t right) {
    state->axes[HID_GAMEPAD_LEFT_TRIGGER] = left;
    state->axes[HID_GAMEPAD_RIGHT_TRIGGER] = right;
    if (left > HID_GAMEPAD__TRIGGER_DOWN) state->buttons |= HID_GAMEPAD__BIT(L2);
    if (right > HID_GAMEPAD__TRIGGER_DOWN) state->buttons |= HID_GAMEPAD__BIT(R2);
}

static uint32_t hid_gamepad__map(uint32_t bits, const uint8_t *buttons, size_t count) {
    uint32_t mapped = 0;
    for (size_t i = 0; i < count; ++i) {
        if ((bits & (1u << i)) && buttons[i] < HID_GAMEPAD_BUTTONS) mapped |= 1u << buttons[i];
    }
    return mapped;
}

/* ---- HID gamepads ------------------------------------------------------------ */

/* hid_gamepad_layout_t.fields. The first six are in the order of their usages. */
enum {
    HID_GAMEPAD__X,
    HID_GAMEPAD__Y,
    HID_GAMEPAD__Z,
    HID_GAMEPAD__RX,
    HID_GAMEPAD__RY,
    HID_GAMEPAD__RZ,
    HID_GAMEPAD__HAT,
    HID_GAMEPAD__GAS,
    HID_GAMEPAD__BRAKE,
};

#define HID_GAMEPAD__USAGE(page, id) ((uint32_t)(page) << 16 | (id))
#define HID_GAMEPAD__MAX_USAGES 16

static hid_gamepad__field_t *hid_gamepad__field(hid_gamepad_layout_t *layout, uint32_t usage) {
    if (usage >= HID_GAMEPAD__USAGE(0x01, 0x30) && usage <= HID_GAMEPAD__USAGE(0x01, 0x35)) {
        return &layout->fields[usage - HID_GAMEPAD__USAGE(0x01, 0x30)];
    }
    if (usage == HID_GAMEPAD__USAGE(0x01, 0x39)) return &layout->fields[HID_GAMEPAD__HAT];
    if (usage == HID_GAMEPAD__USAGE(0x02, 0xc4)) return &layout->fields[HID_GAMEPAD__GAS];
    if (usage == HID_GAMEPAD__USAGE(0x02, 0xc5)) return &layout->fields[HID_GAMEPAD__BRAKE];
    if (usage > HID_GAMEPAD__USAGE(0x09, 0) &&
        usage <= HID_GAMEPAD__USAGE(0x09, HID_GAMEPAD__LAYOUT_BUTTONS)) {
        return &layout->buttons[usage - HID_GAMEPAD__USAGE(0x09, 1)];
    }
    return NULL;
}

bool hid_gamepad__parse(hid_gamepad_layout_t *layout, const uint8_t *descriptor, size_t length) {
    memset(layout, 0, sizeof(*layout));
    uint32_t page = 0, size = 0, count = 0, bit = 0;
    int32_t min = 0, max = 0;
    uint32_t max_unsigned = 0;
    uint8_t report_id = 0;
    uint32_t usages[HID_GAMEPAD__MAX_USAGES], usage_count = 0, usage_min = 0, usage_max = 0;
    int depth = 0, gamepad_depth = 0; /* Inside a gamepad's collection while gamepad_depth > 0. */

    for (size_t at = 0; at < length;) {
        uint8_t prefix = descriptor[at++];
        if (prefix == 0xfe) { /* A long item: none are defined. */
            if (at >= length) break;
            at += 2u + descriptor[at];
            continue;
        }
        size_t bytes = (prefix & 3) == 3 ? 4 : prefix & 3;
        if (at + bytes > length) break;
        uint32_t value = 0;
        for (size_t i = 0; i < bytes; ++i) value |= (uint32_t)descriptor[at + i] << (8 * i);
        int32_t number = bytes == 1 ? (int8_t)value : bytes == 2 ? (int16_t)value : (int32_t)value;
        at += bytes;

        switch (prefix & 0xfc) {
            case 0x04: page = value; break;
            case 0x14: min = number; break;
            case 0x24:
                max = number;
                max_unsigned = value;
                break;
            case 0x74: size = value; break;
            case 0x94: count = value; break;
            case 0x84:
                layout->report_ids = true;
                if (report_id != value) bit = 0;
                report_id = (uint8_t)value;
                break;
            case 0x08:
                if (usage_count < HID_GAMEPAD__MAX_USAGES) {
                    usages[usage_count++] = bytes == 4 ? value : HID_GAMEPAD__USAGE(page, value);
                }
                break;
            case 0x18: usage_min = bytes == 4 ? value : HID_GAMEPAD__USAGE(page, value); break;
            case 0x28: usage_max = bytes == 4 ? value : HID_GAMEPAD__USAGE(page, value); break;
            case 0xa0:
                ++depth;
                if (gamepad_depth == 0 && value == 1 && usage_count > 0 &&
                    (usages[0] == HID_GAMEPAD__USAGE(0x01, 0x04) ||
                     usages[0] == HID_GAMEPAD__USAGE(0x01, 0x05))) {
                    gamepad_depth = depth;
                }
                break;
            case 0xc0:
                if (depth == gamepad_depth) gamepad_depth = 0;
                if (depth > 0) --depth;
                break;
            case 0x80: { /* Input */
                if (size > 32 || count > 4096) return false;
                bool variable = (value & 0x03) == 0x02; /* Not a constant, nor an array. */
                for (uint32_t i = 0; gamepad_depth > 0 && variable && i < count; ++i) {
                    uint32_t usage = usage_count > 0 ? usages[i < usage_count ? i : usage_count - 1]
                                     : usage_min + i <= usage_max ? usage_min + i
                                                                  : 0;
                    hid_gamepad__field_t *field = hid_gamepad__field(layout, usage);
                    if (field == NULL) continue;
                    *field = (hid_gamepad__field_t){
                        .bit = (uint16_t)(bit + i * size),
                        .size = (uint8_t)size,
                        .report_id = report_id,
                        .min = min,
                        /* Some write 255 in one byte, which reads as -1. */
                        .max = max < min ? (int32_t)max_unsigned : max,
                    };
                }
                bit += size * count;
                break;
            }
            default: break;
        }
        if ((prefix & 0x0c) == 0x00) usage_count = usage_min = usage_max = 0; /* Main items end the usages. */
    }
    return layout->fields[HID_GAMEPAD__X].size > 0 && layout->fields[HID_GAMEPAD__Y].size > 0;
}

size_t hid_gamepad__report_size(const hid_gamepad_layout_t *layout, uint8_t report_id) {
    size_t bits = 0;
    for (size_t i = 0; i < HID_GAMEPAD__FIELDS + HID_GAMEPAD__LAYOUT_BUTTONS; ++i) {
        const hid_gamepad__field_t *field = i < HID_GAMEPAD__FIELDS ? &layout->fields[i] :
                                           &layout->buttons[i - HID_GAMEPAD__FIELDS];
        if (!field->size || field->report_id != report_id) {
            if (i == HID_GAMEPAD__X || i == HID_GAMEPAD__Y) return 0;
            continue;
        }
        size_t end = (size_t)field->bit + field->size;
        if (end > bits) bits = end;
    }
    return (bits + 7) / 8;
}

/* False if the gamepad has none, or not in this report. `data` is without the ID. */
static bool hid_gamepad__value(
    const hid_gamepad__field_t *field, uint8_t report_id, const uint8_t *data, size_t length, int32_t *out
) {
    if (field->size == 0 || field->report_id != report_id || (size_t)field->bit + field->size > length * 8)
        return false;
    uint32_t value = 0;
    for (int i = 0; i < field->size; ++i) {
        int bit = field->bit + i;
        if (data[bit / 8] & (1u << (bit % 8))) value |= 1u << i;
    }
    if (field->min < 0 && field->size < 32 && (value & (1u << (field->size - 1))))
        value |= ~0u << field->size;
    *out = (int32_t)value;
    return true;
}

bool hid_gamepad__read(
    const hid_gamepad_layout_t *layout, const uint8_t *data, size_t length, hid_gamepad_state_t *state
) {
    uint8_t report_id = 0;
    if (layout->report_ids) {
        if (length == 0) return false;
        report_id = *data++;
        --length;
    }
    const hid_gamepad__field_t *fields = layout->fields;
    int8_t axes[HID_GAMEPAD__FIELDS] = {0};
    /* Two ways to lay them out: Android's has the triggers as gas and brake;
     * PlayStation's has them as Rx and Ry. Both have the right stick as Z and
     * Rz. Pads without those have it as Rx and Ry. */
    bool pedals = fields[HID_GAMEPAD__GAS].size > 0 && fields[HID_GAMEPAD__BRAKE].size > 0;
    bool z_stick = fields[HID_GAMEPAD__Z].size > 0 && fields[HID_GAMEPAD__RZ].size > 0;
    for (int i = 0; i < HID_GAMEPAD__FIELDS; ++i) {
        int32_t value;
        if (i == HID_GAMEPAD__HAT) continue;
        if (!hid_gamepad__value(&fields[i], report_id, data, length, &value)) {
            if (i <= HID_GAMEPAD__Y) return false;
            continue;
        }
        bool trigger = i == HID_GAMEPAD__GAS || i == HID_GAMEPAD__BRAKE ||
                       (z_stick && (i == HID_GAMEPAD__RX || i == HID_GAMEPAD__RY));
        axes[i] = hid_gamepad__scale(value, fields[i].min, fields[i].max, trigger ? 0 : -127);
    }

    uint32_t pressed = 0;
    for (int i = 0; i < HID_GAMEPAD__LAYOUT_BUTTONS; ++i) {
        int32_t value;
        if (hid_gamepad__value(&layout->buttons[i], report_id, data, length, &value) && value != 0)
            pressed |= 1u << i;
    }
    static const uint8_t android[] = {
        HID_GAMEPAD_A,
        HID_GAMEPAD_B,
        HID_GAMEPAD_C,
        HID_GAMEPAD_X,
        HID_GAMEPAD_Y,
        UINT8_MAX,
        HID_GAMEPAD_L1,
        HID_GAMEPAD_R1,
        HID_GAMEPAD_L2,
        HID_GAMEPAD_R2,
        HID_GAMEPAD_SELECT,
        HID_GAMEPAD_START,
        HID_GAMEPAD_HOME,
        HID_GAMEPAD_THUMB_L,
        HID_GAMEPAD_THUMB_R,
    };
    /* By place: X, A, B, Y are Square, Cross, Circle, Triangle. */
    static const uint8_t playstation[] = {
        HID_GAMEPAD_X,
        HID_GAMEPAD_A,
        HID_GAMEPAD_B,
        HID_GAMEPAD_Y,
        HID_GAMEPAD_L1,
        HID_GAMEPAD_R1,
        HID_GAMEPAD_L2,
        HID_GAMEPAD_R2,
        HID_GAMEPAD_SELECT,
        HID_GAMEPAD_START,
        HID_GAMEPAD_THUMB_L,
        HID_GAMEPAD_THUMB_R,
        HID_GAMEPAD_HOME,
    };
    *state = (hid_gamepad_state_t){
        .buttons = pedals ? hid_gamepad__map(pressed, android, sizeof(android))
                          : hid_gamepad__map(pressed, playstation, sizeof(playstation)),
        .axes = {
                 axes[HID_GAMEPAD__X],
                 axes[HID_GAMEPAD__Y],
                 z_stick ? axes[HID_GAMEPAD__Z] : axes[HID_GAMEPAD__RX],
                 z_stick ? axes[HID_GAMEPAD__RZ] : axes[HID_GAMEPAD__RY]
        },
    };
    const hid_gamepad__field_t *hat_field = &fields[HID_GAMEPAD__HAT];
    int32_t hat;
    if (hid_gamepad__value(hat_field, report_id, data, length, &hat) && hat >= hat_field->min &&
        hat <= hat_field->max) {
        hat -= hat_field->min;
        state->buttons |= hid_gamepad__hat(hat_field->max - hat_field->min == 3 ? hat * 2 : hat);
    }
    if (pedals) hid_gamepad__set_triggers(state, axes[HID_GAMEPAD__BRAKE], axes[HID_GAMEPAD__GAS]);
    else if (z_stick) hid_gamepad__set_triggers(state, axes[HID_GAMEPAD__RX], axes[HID_GAMEPAD__RY]);
    return true;
}

/* ---- Xbox gamepads ------------------------------------------------------------- */

static int hid_gamepad__le16(const uint8_t *data) { return (int16_t)(data[0] | data[1] << 8); }

/* Left x, y, right x, y; up is positive there. */
static void hid_gamepad__xbox_sticks(hid_gamepad_state_t *state, const uint8_t *data) {
    for (int i = 0; i < 4; ++i) {
        int value = hid_gamepad__le16(&data[2 * i]);
        state->axes[HID_GAMEPAD_LEFT_X + i] =
            hid_gamepad__scale((i & 1) ? -value : value, -32767, 32767, -127);
    }
}

bool hid_gamepad__read_xbox360(const uint8_t *data, size_t length, hid_gamepad_state_t *state) {
    if (length < 14 || data[0] != 0x00 || data[1] < 14) return false; /* Others are about its LEDs. */
    static const uint8_t buttons[] = {
        HID_GAMEPAD_UP,
        HID_GAMEPAD_DOWN,
        HID_GAMEPAD_LEFT,
        HID_GAMEPAD_RIGHT,
        HID_GAMEPAD_START,
        HID_GAMEPAD_SELECT,
        HID_GAMEPAD_THUMB_L,
        HID_GAMEPAD_THUMB_R,
        HID_GAMEPAD_L1,
        HID_GAMEPAD_R1,
        HID_GAMEPAD_HOME,
        UINT8_MAX,
        HID_GAMEPAD_A,
        HID_GAMEPAD_B,
        HID_GAMEPAD_X,
        HID_GAMEPAD_Y,
    };
    *state =
        (hid_gamepad_state_t){.buttons = hid_gamepad__map(data[2] | data[3] << 8, buttons, sizeof(buttons))};
    hid_gamepad__set_triggers(state, (int8_t)(data[4] / 2), (int8_t)(data[5] / 2));
    hid_gamepad__xbox_sticks(state, &data[6]);
    return true;
}

bool hid_gamepad__read_xbox_one(const uint8_t *data, size_t length, hid_gamepad_state_t *state) {
    if (length < 18 || data[0] != 0x20) return false;
    static const uint8_t buttons[] = {
        UINT8_MAX,
        UINT8_MAX,
        HID_GAMEPAD_START,
        HID_GAMEPAD_SELECT,
        HID_GAMEPAD_A,
        HID_GAMEPAD_B,
        HID_GAMEPAD_X,
        HID_GAMEPAD_Y,
        HID_GAMEPAD_UP,
        HID_GAMEPAD_DOWN,
        HID_GAMEPAD_LEFT,
        HID_GAMEPAD_RIGHT,
        HID_GAMEPAD_L1,
        HID_GAMEPAD_R1,
        HID_GAMEPAD_THUMB_L,
        HID_GAMEPAD_THUMB_R,
    };
    *state =
        (hid_gamepad_state_t){.buttons = hid_gamepad__map(data[4] | data[5] << 8, buttons, sizeof(buttons))};
    hid_gamepad__set_triggers(
        state,
        hid_gamepad__scale(hid_gamepad__le16(&data[6]), 0, 1023, 0),
        hid_gamepad__scale(hid_gamepad__le16(&data[8]), 0, 1023, 0)
    );
    hid_gamepad__xbox_sticks(state, &data[10]);
    return true;
}
