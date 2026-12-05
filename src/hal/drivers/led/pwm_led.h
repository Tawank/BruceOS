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
