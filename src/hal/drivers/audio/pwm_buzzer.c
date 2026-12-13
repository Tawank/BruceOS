#include "hal/drivers/audio/pwm_buzzer.h"

#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal_audio.h"
#include "soc/soc_caps.h"

#define PWM_BUZZER_MODE LEDC_LOW_SPEED_MODE
#define PWM_BUZZER_TIMER LEDC_TIMER_1
#define PWM_BUZZER_CHANNEL LEDC_CHANNEL_6
#define PWM_BUZZER_MAX_13_BIT_HZ 9765u

static bruce_result_t pwm_buzzer_probe(const hal_device_t *device) {
    const hal_pin_t *pin = hal_device_pin(device, "output");
    return pin != NULL && pin->controller == NULL ? BRUCE_OK : BRUCE_ERR_INVALID_ARGUMENT;
}

static bruce_result_t pwm_buzzer_tone(const hal_device_t *device, uint32_t hz, uint32_t ms, uint32_t volume) {
    const hal_pin_t *pin = hal_device_pin(device, "output");
    ledc_timer_bit_t resolution =
        hz <= PWM_BUZZER_MAX_13_BIT_HZ ? LEDC_TIMER_13_BIT : LEDC_TIMER_10_BIT;
    uint32_t half_duty = resolution == LEDC_TIMER_13_BIT ? 4096u : 512u;
    ledc_timer_config_t timer = {
        .speed_mode = PWM_BUZZER_MODE,
        .duty_resolution = resolution,
        .timer_num = PWM_BUZZER_TIMER,
        .freq_hz = hz,
#if SOC_LEDC_SUPPORT_APB_CLOCK
        .clk_cfg = LEDC_USE_APB_CLK,
#else
        .clk_cfg = LEDC_USE_PLL_DIV_CLK, /* The ESP32-P4's 80 MHz; its LEDC has no APB clock. */
#endif
    };
    ledc_channel_config_t channel = {
        .gpio_num = pin->number,
        .speed_mode = PWM_BUZZER_MODE,
        .channel = PWM_BUZZER_CHANNEL,
        .timer_sel = PWM_BUZZER_TIMER,
        .duty = (half_duty * volume) / 100u,
        .hpoint = 0,
    };
    bruce_result_t result = BRUCE_OK;
    if (ledc_timer_config(&timer) != ESP_OK || ledc_channel_config(&channel) != ESP_OK) {
        result = BRUCE_ERR_INTERNAL;
    } else {
        vTaskDelay(pdMS_TO_TICKS(ms));
        ledc_stop(PWM_BUZZER_MODE, PWM_BUZZER_CHANNEL, 0);
    }
    ledc_timer_rst(PWM_BUZZER_MODE, PWM_BUZZER_TIMER);
    return result;
}

static const hal_audio_api_t pwm_buzzer_api = {.tone = pwm_buzzer_tone};

const hal_driver_t pwm_buzzer_driver = {
    .name = "pwm-buzzer",
    .class_id = HAL_CLASS_AUDIO,
    .probe = pwm_buzzer_probe,
    .api = &pwm_buzzer_api,
};
