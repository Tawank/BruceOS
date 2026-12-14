#pragma once

#include "driver/ledc.h"
#include "hal/hal.h"

/* An LED dimmed by PWM on its SoC "led" pin (Linux's leds-pwm), such as a
 * keyboard light or a display backlight. The board gives it an LEDC timer
 * and channel no other user has. */
typedef struct {
    ledc_timer_t timer;
    ledc_channel_t channel;
    uint32_t freq_hz;
    uint8_t resolution_bits; /* 0: 8. More gives a smoother fade at a lower frequency. */
    /* The level 255 turns into; 0: 255. Below 255 the light never stays fully
     * on, for backlight boost converters that flicker without some off-time. */
    uint8_t max;
    bool fade; /* Installs LEDC's fade service for hal_led_fade(). */
} pwm_led_config_t;

extern const hal_driver_t pwm_led_driver;

/* A display's PWM-dimmed `backlight` as most boards have it: a smooth fade
 * on LEDC timer 0, channel 7. More pwm_led_config_t fields may follow. */
#define PWM_LED_BACKLIGHT(gpio, ...)                                                              \
    static const pwm_led_config_t backlight_config = {                                            \
        .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13,  \
        .fade = true, __VA_ARGS__                                                                 \
    };                                                                                            \
    HAL_DEVICE(backlight, .driver = &pwm_led_driver, .config = &backlight_config,                 \
               HAL_PINS({"led", HAL_SOC_PIN(gpio)}))
