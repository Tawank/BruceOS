#include "device_bus_app.h"

#include <string.h>

#include "core/device/device.h"

#include "core_sdk/device.h"
#include "core_sdk/process.h"
#include "core_sdk/pubsub.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

#include "hal/hal_battery.h"
#include "hal/hal_charger.h"
#include "hal/hal_touch.h"
#include "sdkconfig.h"

#define DEVICE_BUS__POLL_PERIOD_MS 20
#define DEVICE_BUS__BATTERY_POLL_PERIOD_MS 5000
#define DEVICE_BUS__BATTERY_RETRY_MS 2000
#define DEVICE_BUS__CHARGER_POLL_PERIOD_MS 1000

#if CONFIG_BRUCE_TOUCH_ENABLED

static bool s_touch_prev_pressed;
static int32_t s_touch_prev_x;
static int32_t s_touch_prev_y;
static int32_t s_touch_prev_key = -1;

static void device_bus__touch_publish(bruce_input_action_t action, int32_t x, int32_t y, int32_t key) {
    bruce_device_touch_message_t message = {.action = action, .x = x, .y = y, .key = key};
    (void)pubsub__publish(BRUCE_DEVICE_TOPIC_TOUCH, &message, sizeof(message));
    device__wake_waiter(DEVICE__WAITER_INPUT);
}

static void device_bus__touch_poll(const hal_device_t *touch) {
    hal_touch_report_t report;
    (void)hal_touch_read(touch, &report);

    if (report.pressed && !s_touch_prev_pressed) {
        device_bus__touch_publish(BRUCE_INPUT_PRESS, report.x, report.y, -1);
    } else if (report.pressed && (report.x != s_touch_prev_x || report.y != s_touch_prev_y)) {
        device_bus__touch_publish(BRUCE_INPUT_CHANGE, report.x, report.y, -1);
    } else if (!report.pressed && s_touch_prev_pressed) {
        device_bus__touch_publish(BRUCE_INPUT_RELEASE, s_touch_prev_x, s_touch_prev_y, -1);
    }

    if (report.key != s_touch_prev_key) {
        if (s_touch_prev_key >= 0) device_bus__touch_publish(BRUCE_INPUT_RELEASE, 0, 0, s_touch_prev_key);
        if (report.key >= 0) device_bus__touch_publish(BRUCE_INPUT_PRESS, 0, 0, report.key);
        s_touch_prev_key = report.key;
    }

    s_touch_prev_pressed = report.pressed;
    if (report.pressed) {
        s_touch_prev_x = report.x;
        s_touch_prev_y = report.y;
    }
}

static bool device_bus__touch_busy(void) { return s_touch_prev_pressed || s_touch_prev_key >= 0; }

#else

static void device_bus__touch_poll(const hal_device_t *touch) { (void)touch; }
static bool device_bus__touch_busy(void) { return false; }

#endif

static int s_charger_plugged = -1; /* -1 until the charger chip has been read. */

/* A charger chip knows external power better than the gauge, which only
 * sees the battery not discharging. Its status is one register, read every
 * second so a cable shows at once; it measures with the battery level. */
static void device_bus__charger_poll(const hal_device_t *charger, bool measure) {
    bruce_device_power_t power;
    if (hal_charger_read(charger, measure, &power) != BRUCE_OK) return;
    device__set_power_internal(&power);
    int plugged = power.power_good && power.input != BRUCE_POWER_INPUT_NONE && power.input != BRUCE_POWER_INPUT_OTG;
    if (plugged == s_charger_plugged) return;
    s_charger_plugged = plugged;
    int percent = device__get_battery();
    if (percent >= 0) device__set_battery_internal(percent, plugged);
}

static bool device_bus__battery_poll(const hal_device_t *battery) {
    hal_battery_reading_t reading;
    if (hal_battery_read(battery, &reading) != BRUCE_OK) return false;
    device__set_battery_internal(reading.percent, s_charger_plugged >= 0 ? s_charger_plugged : reading.charging);
    bruce_device_battery_message_t message = {.percent = reading.percent};
    (void)pubsub__publish(BRUCE_DEVICE_TOPIC_BATTERY, &message, sizeof(message));
    return true;
}

int device_bus_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf("Inspect device buses.\n");
        return BRUCE_OK;
    }

#if CONFIG_BRUCE_TOUCH_ENABLED
    const hal_device_t *touch = hal_device_first(HAL_CLASS_TOUCH);
#else
    const hal_device_t *touch = NULL;
#endif
    const hal_device_t *battery = hal_device_first(HAL_CLASS_BATTERY);
    if (hal_battery_on_demand(battery)) battery = NULL; /* device__get_battery() reads it itself. */
    const hal_device_t *charger = hal_device_first(HAL_CLASS_CHARGER);
    if (touch == NULL && battery == NULL && charger == NULL) return BRUCE_OK;

    /* The first reading at once, so the level shows right after boot; a failed one is tried again soon. */
    uint64_t next_battery_poll_at = 0;
    uint64_t next_charger_poll_at = 0;
    while (process__current_signal() == 0) {
        if (touch != NULL) device_bus__touch_poll(touch);
        uint64_t now = runtime__now();
        bool battery_due = now >= next_battery_poll_at;
        if (charger != NULL && now >= next_charger_poll_at) {
            device_bus__charger_poll(charger, battery_due);
            next_charger_poll_at = now + DEVICE_BUS__CHARGER_POLL_PERIOD_MS;
        }
        if (battery_due) {
            bool read = battery == NULL || device_bus__battery_poll(battery);
            next_battery_poll_at = now + (read ? DEVICE_BUS__BATTERY_POLL_PERIOD_MS : DEVICE_BUS__BATTERY_RETRY_MS);
        }
        /* Polls while touched; otherwise, where the chip light-sleeps, waits for the touch interrupt. */
        bruce_result_t result = device__wait(DEVICE__WAITER_BUS, device_bus__touch_busy(), DEVICE_BUS__POLL_PERIOD_MS);
        if (result != BRUCE_OK && process__current_signal() == 0) break;
    }
    return BRUCE_OK;
}
