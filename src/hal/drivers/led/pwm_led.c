#include "pwm_led.h"

#include "sdkconfig.h"
#include "soc/soc_caps.h"

#include "hal/hal_gpio.h"
#include "hal/hal_led.h"

static unsigned pwm_led__bits(const pwm_led_config_t *config) {
    return config->resolution_bits != 0 ? config->resolution_bits : 8;
}

/* Off until set. Every LED on one clock (the S3's timers share one source):
 * RC_FAST where the chip light-sleeps by itself, which keeps the LED lit
 * through it, else APB. */
static bruce_result_t pwm_led__probe(const hal_device_t *device) {
    const pwm_led_config_t *config = device->config;
    const hal_pin_t *pin = hal_device_pin(device, "led");
    int gpio = hal_pin_soc_gpio(pin);
    if (config == NULL || gpio < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = (ledc_timer_bit_t)pwm_led__bits(config),
        .timer_num = config->timer,
        .freq_hz = config->freq_hz,
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
        .clk_cfg = LEDC_USE_RC_FAST_CLK,
#elif SOC_LEDC_SUPPORT_APB_CLOCK
        .clk_cfg = LEDC_USE_APB_CLK,
#else
        .clk_cfg = LEDC_USE_PLL_DIV_CLK, /* The ESP32-P4's 80 MHz; its LEDC has no APB clock. */
#endif
    };
    ledc_channel_config_t channel = {
        .gpio_num = gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = config->channel,
        .timer_sel = config->timer,
        .flags.output_invert = (pin->flags & HAL_PIN_ACTIVE_LOW) != 0,
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
        .sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE,
#endif
    };
    if (ledc_timer_config(&timer) != ESP_OK || ledc_channel_config(&channel) != ESP_OK) return BRUCE_ERR_IO;
    /* Shared by every channel; another LED may have installed it already. */
    if (config->fade) {
        esp_err_t error = ledc_fade_func_install(0);
        if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

/* The cap below 255 is scaled, not clamped, so every step still differs.
 * A plain LED's 255 is 2^bits, always on. A fading one (a backlight) tops
 * out one step short, at 2^bits - 1, as Core's backlight code always did:
 * driven to 2^bits its light flashed at full brightness. */
static uint32_t pwm_led__duty(const pwm_led_config_t *config, uint8_t brightness) {
    if (config->max != 0 && config->max < 255) brightness = (uint8_t)((brightness * config->max + 254) / 255);
    uint32_t top = 1u << pwm_led__bits(config);
    if (config->fade) return (uint32_t)brightness * (top - 1) / 255;
    return brightness == 255 ? top : (uint32_t)brightness * top / 256;
}

static bruce_result_t pwm_led__set(const hal_device_t *device, uint8_t brightness) {
    const pwm_led_config_t *config = device->config;
    if (ledc_set_duty(LEDC_LOW_SPEED_MODE, config->channel, pwm_led__duty(config, brightness)) != ESP_OK ||
        ledc_update_duty(LEDC_LOW_SPEED_MODE, config->channel) != ESP_OK) {
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

static bruce_result_t pwm_led__fade(const hal_device_t *device, uint8_t brightness, uint32_t duration_ms) {
    const pwm_led_config_t *config = device->config;
    if (!config->fade) return BRUCE_ERR_UNSUPPORTED;
    uint32_t duty = pwm_led__duty(config, brightness);
    if (ledc_set_fade_with_time(LEDC_LOW_SPEED_MODE, config->channel, duty, (int)duration_ms) != ESP_OK ||
        ledc_fade_start(LEDC_LOW_SPEED_MODE, config->channel, LEDC_FADE_NO_WAIT) != ESP_OK) {
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

static const hal_led_api_t pwm_led__api = {.set = pwm_led__set, .fade = pwm_led__fade};

const hal_driver_t pwm_led_driver = {
    .name = "pwm-led",
    .class_id = HAL_CLASS_LED,
    .probe = pwm_led__probe,
    .api = &pwm_led__api,
};
