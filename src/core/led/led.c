#include "led.h"

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/config.h"
#include "core_sdk/device.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal_encoder.h"
#include "hal/hal_led_strip.h"

#define TAG "bruce_led"

/* The legacy Bruce effects (core/led_control.cpp) and their numbers, which
 * the saved "effect" setting keeps. */
enum {
    LED__SOLID,
    LED__BREATHE,
    LED__COLOR_CYCLE,
    LED__COLOR_WHEEL,
    LED__CHASE,
    LED__CHASE_TAIL,
    LED__RAINBOW_CHASE,
    LED__RAINBOW_BREATHE,
    LED__DISCO,
    LED__FIRE,
};

#define LED__FRAME_MS 50
#define LED__SPEED_ENCODER 11  /* The "speed" that steps the effect by the encoder instead of time. */
#define LED__SPEED_ROTATION 12 /* The one where a full turn of the knob is a full turn of the effect. */
#define LED__STACK 3072

typedef struct {
    uint8_t r, g, b;
} led__rgb_t;

static const hal_device_t *s_strip;
static size_t s_count;
static led__rgb_t *s_leds; /* The effect's frame, before brightness. */
static uint8_t *s_shown;   /* What the LEDs show, after it. */
static TaskHandle_t s_task;
static atomic_int s_encoder;
static atomic_bool s_off;
static int s_turn;     /* The encoder's detents in a turn; 0 when not known. */
static int s_position; /* Its detents from where it started, 0 to s_turn - 1. */

/* Effect state, kept between frames as the legacy task kept it. */
static int s_offset, s_current, s_frame;

static int led__random(int from, int to) { return from + (int)(esp_random() % (uint32_t)(to - from)); }

/* `h` 0-359, `s` and `v` 0-255, as legacy hsvToRgb(). */
static led__rgb_t led__hsv(int h, uint8_t s, uint8_t v) {
    uint8_t f = (uint8_t)((h % 60) * 255 / 60);
    uint8_t p = (uint8_t)((255 - s) * (uint16_t)v / 255);
    uint8_t q = (uint8_t)((255 - f * (uint16_t)s / 255) * (uint16_t)v / 255);
    uint8_t t = (uint8_t)((255 - (255 - f) * (uint16_t)s / 255) * (uint16_t)v / 255);
    switch ((h / 60) % 6) {
        case 0: return (led__rgb_t){v, t, p};
        case 1: return (led__rgb_t){q, v, p};
        case 2: return (led__rgb_t){p, v, t};
        case 3: return (led__rgb_t){p, q, v};
        case 4: return (led__rgb_t){t, p, v};
        default: return (led__rgb_t){v, p, q};
    }
}

static led__rgb_t led__scale(led__rgb_t c, float by) {
    return (led__rgb_t){(uint8_t)(c.r * by), (uint8_t)(c.g * by), (uint8_t)(c.b * by)};
}

static void led__fill(led__rgb_t c) {
    for (size_t i = 0; i < s_count; ++i) s_leds[i] = c;
}

static int led__wrap(int value, int range) { return ((value % range) + range) % range; }

/* One frame of `effect`. `step` is the encoder's turn since the last frame
 * when synced to it, else 0; synced effects move only when it isn't 0.
 * `rotation` (synced too): the effect stands where the knob does,
 * s_position of s_turn, so a full turn of the knob is a full turn of it. */
static void led__effect(int effect, led__rgb_t base, int speed, int direction, bool sync, bool rotation, int step) {
    int count = (int)s_count;
    int hue_step = 360 / count;
    float seconds = (float)(esp_timer_get_time() / 1000) / 1000.0f;
    int cycle_frames = sync ? 1 : 11 - speed;
    bool move = sync ? step != 0 : s_frame % cycle_frames == 0;
    switch (effect) {
        case LED__COLOR_CYCLE:
        case LED__COLOR_WHEEL:
            if (rotation) s_offset = s_position * 360 / s_turn;
            else if (sync) s_offset = (s_offset + 7 * step) % 360; /* 20 ms worth per detent. */
            else s_offset = (s_offset + (int)(0.2f * speed * LED__FRAME_MS / 1000.0f * 360.0f)) % 360;
            if (effect == LED__COLOR_CYCLE) {
                led__fill(led__hsv(led__wrap(s_offset * -direction, 360), 255, 255));
            } else {
                for (int i = 0; i < count; ++i)
                    s_leds[i] = led__hsv(led__wrap(s_offset + i * -direction * hue_step, 360), 255, 255);
            }
            break;
        case LED__BREATHE:
        case LED__RAINBOW_BREATHE: {
            float phase;
            if (rotation) {
                phase = sinf((float)s_position / (float)s_turn * 2.0f * (float)M_PI);
            } else if (sync) {
                if (step == 0) break;
                phase = sinf((float)s_frame / 20.0f * (float)M_PI);
                s_frame += step;
            } else {
                phase = sinf(seconds * 0.2f * speed * (float)M_PI);
                if (effect == LED__RAINBOW_BREATHE) s_offset = (s_offset + (int)(0.2f * speed)) % 360;
            }
            float value = (phase + 1.0f) / 2.0f;
            if (effect == LED__BREATHE) {
                led__fill(led__scale(base, value));
            } else {
                for (int i = 0; i < count; ++i) {
                    s_leds[i] = led__scale(
                        led__hsv(led__wrap(s_offset + i * -direction * hue_step, 360), 255, 255), value
                    );
                }
            }
            break;
        }
        case LED__CHASE:
        case LED__CHASE_TAIL:
        case LED__RAINBOW_CHASE:
            if (rotation) {
                s_current = led__wrap(direction * s_position * count / s_turn, count);
                move = true;
            }
            if (move) {
                if (!rotation) s_current = led__wrap(s_current + (sync ? step : direction), count);
                led__fill((led__rgb_t){0, 0, 0});
                for (int i = 0; i < count; ++i) {
                    if (effect == LED__CHASE) {
                        s_leds[s_current] = base;
                        break;
                    }
                    if (effect == LED__CHASE_TAIL) {
                        s_leds[led__wrap(s_current - direction * i, count)] =
                            led__scale(base, powf(0.6f, (float)i));
                    } else {
                        led__rgb_t rainbow = led__hsv(i * 360 / count % 360, 255, 255);
                        s_leds[led__wrap(s_current + i, count)] = led__scale(rainbow, powf(0.7f, (float)i));
                    }
                }
            }
            s_frame++;
            break;
        case LED__DISCO:
            if (move) {
                for (int i = 0; i < count; ++i) s_leds[i] = led__hsv(led__random(0, 360), 255, 255);
            }
            s_frame++;
            break;
        case LED__FIRE:
            if (move) {
                for (int i = 0; i < count; ++i) {
                    int flicker = led__random(150, 255);
                    s_leds[i] = led__random(0, 2)
                                    ? (led__rgb_t){(uint8_t)flicker, (uint8_t)led__random(0, flicker / 3), 0}
                                    : (led__rgb_t){255, (uint8_t)led__random(flicker / 2, flicker), 0};
                }
            }
            s_frame++;
            break;
        default: led__fill(base); break;
    }
}

/* The brightness setting as the LEDs' 0-255: squared, as the eye sees
 * light, so 50% looks half as bright, not barely dimmer. The bottom is held
 * apart (1% 1, 5% 2, 10% 3), the dimmest steps the LEDs have. */
static int led__level(int percent) {
    if (percent <= 0) return 0;
    if (percent >= 100) return 255;
    int level = (255 * percent * percent + 5000) / 10000;
    int floor = (percent + 3) / 4;
    return level > floor ? level : floor;
}

/* A channel at `level`, rounded up so a dim colour keeps every part of it lit. */
static uint8_t led__channel(uint8_t value, int level) { return (uint8_t)((value * level + 254) / 255); }

/* The frame at the brightness setting, sent only when it changed. */
static void led__show(bool on, int percent) {
    uint8_t frame[s_count * 3];
    int level = on ? led__level(percent) : 0;
    for (size_t i = 0; i < s_count; ++i) {
        frame[i * 3] = led__channel(s_leds[i].r, level);
        frame[i * 3 + 1] = led__channel(s_leds[i].g, level);
        frame[i * 3 + 2] = led__channel(s_leds[i].b, level);
    }
    if (memcmp(frame, s_shown, sizeof(frame)) == 0) return;
    if (hal_led_strip_show(s_strip, frame, s_count) == BRUCE_OK) memcpy(s_shown, frame, sizeof(frame));
}

static void led__task(void *arg) {
    (void)arg;
    for (;;) {
        bool off = atomic_load(&s_off);
        int effect = config__get_led_effect();
        int speed = config__get_led_effect_speed();
        bool rotation = speed == LED__SPEED_ROTATION && s_turn > 0;
        bool sync = speed == LED__SPEED_ENCODER || rotation;
        if (speed < 1 || speed > 10) speed = sync ? 1 : 5;
        int direction = config__get_led_effect_direction() < 0 ? -1 : 1;
        /* Taken in every mode, so a switch to a synced one doesn't jump. */
        int step = atomic_exchange(&s_encoder, 0);
        if (s_turn > 0) s_position = led__wrap(s_position + step, s_turn);
        if (!sync) step = 0;
        uint32_t color = config__get_led_color();
        led__rgb_t base = {(uint8_t)(color >> 16), (uint8_t)(color >> 8), (uint8_t)color};
        if (!off) led__effect(effect, base, speed, direction, sync, rotation, step);
        led__show(!off && config__get_led_enabled(), config__get_led_brightness());
        /* Asleep: dark until woken. */
        TickType_t wait = off ? portMAX_DELAY : pdMS_TO_TICKS(LED__FRAME_MS);
        (void)ulTaskNotifyTake(pdTRUE, wait);
    }
}

void led__init(void) {
    if (s_task != NULL) return;
    const hal_device_t *strip = hal_device_first(HAL_CLASS_LED_STRIP);
    size_t count = hal_led_strip_count(strip);
    if (count == 0) return;
    s_leds = calloc(count, sizeof(*s_leds));
    s_shown = calloc(count, 3);
    if (s_leds == NULL || s_shown == NULL) {
        free(s_leds);
        free(s_shown);
        s_leds = NULL;
        s_shown = NULL;
        return;
    }
    s_strip = strip;
    s_count = count;
    s_turn = hal_encoder_detents_per_turn(hal_device_first(HAL_CLASS_ENCODER));
    if (xTaskCreate(led__task, "led", LED__STACK, NULL, 1, &s_task) != pdPASS) {
        s_task = NULL;
        s_count = 0;
        ESP_LOGW(TAG, "no memory for the LED task");
    }
}

void led__suspend(bool off) {
    atomic_store(&s_off, off);
    if (s_task == NULL) return;
    xTaskNotifyGive(s_task);
    /* Powering off: let the task put the LEDs out before the rail goes. */
    if (off) vTaskDelay(pdMS_TO_TICKS(LED__FRAME_MS));
}

void led__encoder_step(int detents) { atomic_fetch_add(&s_encoder, detents); }

size_t device__led_count(void) { return s_count; }
