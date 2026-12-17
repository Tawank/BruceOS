#include "device.h"

#include "hal/hal.h"
#include "hal/hal_battery.h"
#include "hal/hal_charger.h"
#include "hal/hal_gpio.h"

#include "core/display/display.h"
#include "core/cellular/cellular.h"
#include "core/event_loop/event_loop.h"
#include "core/gps/gps.h"
#include "core/led/led.h"

#include "core_sdk/device.h"
#include "core_sdk/permission.h"
#include "core_sdk/pubsub.h"  // IWYU pragma: keep
#include "core_sdk/runtime.h" // IWYU pragma: keep

#include <stdbool.h>
#include <string.h> // IWYU pragma: keep

#include "driver/gpio.h"             // IWYU pragma: keep
#include "esp_sleep.h"
#include "sdkconfig.h"
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include <stdio.h>
#include <stdlib.h>

#include "esp_core_dump.h"
#include "esp_flash.h"
#endif
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define DEVICE__VALID_EPOCH_MIN 1577836800

static void device__restart_task(void *context) {
    uint32_t delay_ms = (uint32_t)(uintptr_t)context;
    if (delay_ms > 0) vTaskDelay(pdMS_TO_TICKS(delay_ms));
    esp_restart();
}

/* A charger that can cut the battery off powers the whole board down, not
 * just the ESP. Not on USB: the battery would then stop charging until
 * the next plug. Touch is held in reset first, as LilyGO does, so it comes
 * back up clean. Returns only if the board is still powered. */
static void device__ship_mode(void) {
    const hal_device_t *charger = hal_device_first(HAL_CLASS_CHARGER);
    bruce_device_power_t power;
    if (charger == NULL || hal_charger_read(charger, false, &power) != BRUCE_OK || power.input != BRUCE_POWER_INPUT_NONE) {
        return;
    }
    const hal_pin_t *touch_reset = hal_device_pin(hal_device_first(HAL_CLASS_TOUCH), "reset");
    if (touch_reset != NULL) (void)hal_pin_set(touch_reset, true);
    if (hal_charger_ship_mode(charger) == BRUCE_OK) vTaskDelay(pdMS_TO_TICKS(500));
}

static void device__power_off_task(void *context) {
    uint32_t delay_ms = (uint32_t)(uintptr_t)context;
    if (delay_ms > 0) vTaskDelay(pdMS_TO_TICKS(delay_ms));
    /* An e-paper panel keeps its picture without power; don't let it change now. */
    display__freeze(true);
    led__suspend(true);
    gps__power_off();
    cellular__power_off();
    device__ship_mode();
    /* board.c's "power_hold" latches the power circuit on from boot; letting go turns it off. */
    if (hal_pin_set(hal_device_pin(hal_device_find("power_hold"), "hold"), false) == BRUCE_OK) {
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    esp_deep_sleep_start();
}

bruce_result_t device__restart(uint32_t delay_ms) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
    return xTaskCreate(device__restart_task, "device_restart", 2048, (void *)(uintptr_t)delay_ms, 5, NULL) ==
                   pdPASS
               ? BRUCE_OK
               : BRUCE_ERR_NO_MEMORY;
}

bruce_result_t device__power_off(uint32_t delay_ms) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
    return xTaskCreate(device__power_off_task, "device_power_off", 2048, (void *)(uintptr_t)delay_ms, 5, NULL) ==
                   pdPASS
               ? BRUCE_OK
               : BRUCE_ERR_NO_MEMORY;
}

bruce_result_t device__sleep(void) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
    /* Select ends the sleep: none without one. */
    int select = hal_pin_soc_gpio(hal_device_pin(hal_device_find("buttons"), "select"));
    if (select < 0) return BRUCE_ERR_UNSUPPORTED;
    while (device__pm_select_pressed()) vTaskDelay(pdMS_TO_TICKS(20));
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    return device__pm_sleep();
#else
    gpio_num_t pin = (gpio_num_t)select;
    /* An incoming call or text wakes the device too. */
    int ring_pin = cellular__sleep_prepare();
    event_loop__set_input_blocked(true);
    display__freeze(true);
    display__light_off(true);
    device__keyboard_light_apply(false);
    led__suspend(true);
    hal_pin_irq_wake_all(false); /* Keys and touch don't wake it. */
    gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL);
    if (ring_pin >= 0) gpio_wakeup_enable((gpio_num_t)ring_pin, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    /* Everything pauses, so a timer or alarm due now could not wake it itself. */
    uint64_t wake_ms = device__next_wake_ms();
    if (wake_ms != 0) {
        uint64_t now_ms = runtime__now();
        esp_sleep_enable_timer_wakeup(wake_ms > now_ms ? (wake_ms - now_ms) * 1000u : 1000u);
    }
    esp_light_sleep_start();
    if (wake_ms != 0) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    /* RI stays low for 60 ms or more, far longer than waking takes. */
    bool ring = ring_pin >= 0 && gpio_get_level((gpio_num_t)ring_pin) == 0;
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    gpio_wakeup_disable(pin);
    if (ring_pin >= 0) gpio_wakeup_disable((gpio_num_t)ring_pin);
    hal_pin_irq_wake_all(true);
    display__light_off(false);
    device__keyboard_light_apply(true);
    led__suspend(false);
    event_loop__note_input();
    display__freeze(false);
    /* The press that woke the device is not input: drop it until the input
     * poller has debounced the release. */
    while (device__pm_select_pressed()) vTaskDelay(pdMS_TO_TICKS(20));
    vTaskDelay(pdMS_TO_TICKS(CONFIG_BRUCE_INPUT_DEBOUNCE_MS + 2 * CONFIG_BRUCE_INPUT_POLL_PERIOD_MS + 20));
    event_loop__set_input_blocked(false);
    cellular__sleep_done(ring);
    return BRUCE_OK;
#endif
}

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
/* BRUCE_ERR_NOT_FOUND: blank partition (nothing was ever written).
 * BRUCE_ERR_INVALID_STATE: something was written but its header is
 * damaged, or (when require_valid) its checksum doesn't match -- typically a
 * crash handler that didn't finish writing the dump. */
static bruce_result_t device__coredump_locate(size_t *out_address, size_t *out_size, bool require_valid) {
    size_t address = 0;
    size_t size = 0;
    esp_err_t err = esp_core_dump_image_get(&address, &size);
    if (err == ESP_ERR_NOT_FOUND) return BRUCE_ERR_NOT_FOUND;
    if (err != ESP_OK || size == 0) return BRUCE_ERR_INVALID_STATE;
    if (require_valid && esp_core_dump_image_check() != ESP_OK) return BRUCE_ERR_INVALID_STATE;
    *out_address = address;
    *out_size = size;
    return BRUCE_OK;
}
#endif

bruce_result_t device__coredump_get_size(size_t *out_size) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
    if (out_size == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    size_t address = 0;
    return device__coredump_locate(&address, out_size, false);
#else
    return BRUCE_ERR_UNSUPPORTED;
#endif
}

bruce_result_t device__coredump_get_summary(bruce_device_coredump_summary_t *out_summary) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
    if (out_summary == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    size_t address = 0;
    size_t size = 0;
    bruce_result_t result = device__coredump_locate(&address, &size, true);
    if (result != BRUCE_OK) return result;

    /* ~300 bytes; heap rather than the caller's (often default-sized) stack. */
    esp_core_dump_summary_t *summary = calloc(1, sizeof(*summary));
    if (summary == NULL) return BRUCE_ERR_NO_MEMORY;
    if (esp_core_dump_get_summary(summary) != ESP_OK) {
        free(summary);
        return BRUCE_ERR_IO;
    }

    memset(out_summary, 0, sizeof(*out_summary));
    snprintf(out_summary->task, sizeof(out_summary->task), "%.*s", (int)sizeof(summary->exc_task), summary->exc_task);
    out_summary->pc = summary->exc_pc;
    uint32_t depth = summary->exc_bt_info.depth;
    if (depth > BRUCE_DEVICE_COREDUMP_BACKTRACE_MAX) depth = BRUCE_DEVICE_COREDUMP_BACKTRACE_MAX;
    for (uint32_t i = 0; i < depth; ++i) out_summary->backtrace[i] = summary->exc_bt_info.bt[i];
    out_summary->backtrace_depth = depth;
    out_summary->backtrace_corrupted = summary->exc_bt_info.corrupted;
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    out_summary->exception_cause = summary->ex_info.exc_cause;
    out_summary->exception_address = summary->ex_info.exc_vaddr;
#endif
    snprintf(
        out_summary->app_elf_sha256,
        sizeof(out_summary->app_elf_sha256),
        "%.*s",
        (int)sizeof(summary->app_elf_sha256),
        (const char *)summary->app_elf_sha256
    );
    free(summary);
    if (esp_core_dump_get_panic_reason(out_summary->reason, sizeof(out_summary->reason)) != ESP_OK) {
        out_summary->reason[0] = '\0';
    }
    return BRUCE_OK;
#else
    return BRUCE_ERR_UNSUPPORTED;
#endif
}

bruce_result_t device__coredump_read(size_t offset, void *buffer, size_t size) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
    if (buffer == NULL && size > 0) return BRUCE_ERR_INVALID_ARGUMENT;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    size_t address = 0;
    size_t image_size = 0;
    bruce_result_t result = device__coredump_locate(&address, &image_size, false);
    if (result != BRUCE_OK) return result;
    if (offset > image_size || size > image_size - offset) return BRUCE_ERR_INVALID_ARGUMENT;
    if (size == 0) return BRUCE_OK;
    return esp_flash_read(NULL, buffer, (uint32_t)(address + offset), (uint32_t)size) == ESP_OK ? BRUCE_OK
                                                                                                : BRUCE_ERR_IO;
#else
    (void)offset;
    (void)size;
    return BRUCE_ERR_UNSUPPORTED;
#endif
}

bruce_result_t device__coredump_erase(void) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_PROCESS);
    if (permission != BRUCE_OK) return permission;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    return esp_core_dump_image_erase() == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
#else
    return BRUCE_ERR_UNSUPPORTED;
#endif
}

/* -1 until device_bus has read the gauge once. Kept here rather than in a
 * subscription of the caller's: that would close with the process that
 * happened to ask first, and miss every reading after it. */
static volatile int s_cached_battery = -1;
static volatile bool s_charging;

void device__set_battery_internal(int percent, bool charging) {
    s_charging = charging;
    s_cached_battery = percent;
}

bool device__is_charging(void) { return s_charging; }

static bruce_device_power_t s_power;
static bool s_power_read;
static portMUX_TYPE s_power_lock = portMUX_INITIALIZER_UNLOCKED;

void device__set_power_internal(const bruce_device_power_t *power) {
    portENTER_CRITICAL(&s_power_lock);
    s_power = *power;
    s_power_read = true;
    portEXIT_CRITICAL(&s_power_lock);
}

bruce_result_t device__get_power(bruce_device_power_t *out) {
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (hal_device_first(HAL_CLASS_CHARGER) == NULL) return BRUCE_ERR_UNSUPPORTED;
    portENTER_CRITICAL(&s_power_lock);
    bool read = s_power_read;
    *out = s_power;
    portEXIT_CRITICAL(&s_power_lock);
    return read ? BRUCE_OK : BRUCE_ERR_NOT_FOUND;
}

int device__get_battery(void) {
    const hal_device_t *battery = hal_device_first(HAL_CLASS_BATTERY);
    if (battery == NULL) return BRUCE_ERR_UNSUPPORTED;
    int percent = s_cached_battery;
    if (hal_battery_on_demand(battery)) {
        hal_battery_reading_t reading;
        bruce_result_t result = hal_battery_read(battery, &reading);
        if (result != BRUCE_OK) return result;
        percent = reading.percent;
    }
    return percent >= 0 ? percent : BRUCE_ERR_NOT_FOUND;
}
