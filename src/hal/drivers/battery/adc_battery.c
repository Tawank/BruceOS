#include "adc_battery.h"

#include <stdlib.h>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/hal_battery.h"
#include "hal/hal_gpio.h"

#define ADC_BATTERY_DIVIDER 2
#define ADC_BATTERY_SAMPLES 8
#define ADC_BATTERY_CACHE_MS 30000

typedef struct {
    adc_oneshot_unit_handle_t adc;
    adc_cali_handle_t cali;
    adc_channel_t channel;
    SemaphoreHandle_t lock;
    bool read;
    int percent;
    TickType_t read_at;
} adc_battery_t;

static esp_err_t adc_battery__calibrate(adc_unit_t unit, adc_channel_t channel, adc_cali_handle_t *out) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t config = {
        .unit_id = unit, .chan = channel, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT
    };
    return adc_cali_create_scheme_curve_fitting(&config, out);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    (void)channel;
    adc_cali_line_fitting_config_t config = {
        .unit_id = unit, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT
    };
    return adc_cali_create_scheme_line_fitting(&config, out);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static bruce_result_t adc_battery__probe(const hal_device_t *device) {
    adc_unit_t unit;
    adc_channel_t channel;
    int gpio = hal_pin_soc_gpio(hal_device_pin(device, "sense"));
    if (gpio < 0 || adc_oneshot_io_to_channel(gpio, &unit, &channel) != ESP_OK)
        return BRUCE_ERR_INVALID_ARGUMENT;
    adc_battery_t *battery = calloc(1, sizeof(*battery));
    if (battery == NULL) return BRUCE_ERR_NO_MEMORY;
    battery->channel = channel;
    battery->lock = xSemaphoreCreateMutex();
    adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = unit, .ulp_mode = ADC_ULP_MODE_DISABLE};
    adc_oneshot_chan_cfg_t channel_config = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (battery->lock == NULL || adc_oneshot_new_unit(&unit_config, &battery->adc) != ESP_OK ||
        adc_oneshot_config_channel(battery->adc, channel, &channel_config) != ESP_OK ||
        adc_battery__calibrate(unit, channel, &battery->cali) != ESP_OK) {
        if (battery->adc != NULL) (void)adc_oneshot_del_unit(battery->adc);
        if (battery->lock != NULL) vSemaphoreDelete(battery->lock);
        free(battery);
        return BRUCE_ERR_IO;
    }
    device->state->data = battery;
    return BRUCE_OK;
}

static bool adc_battery__measure(adc_battery_t *battery) {
    int total = 0;
    for (int i = 0; i < ADC_BATTERY_SAMPLES; ++i) {
        int raw = 0;
        if (adc_oneshot_read(battery->adc, battery->channel, &raw) != ESP_OK) return false;
        total += raw;
    }
    int pin_mv = 0;
    if (adc_cali_raw_to_voltage(battery->cali, total / ADC_BATTERY_SAMPLES, &pin_mv) != ESP_OK) return false;
    battery->percent = hal_battery_percent_from_mv(pin_mv * ADC_BATTERY_DIVIDER);
    battery->read = true;
    battery->read_at = xTaskGetTickCount();
    return true;
}

static bruce_result_t adc_battery__read(const hal_device_t *device, hal_battery_reading_t *out) {
    adc_battery_t *battery = device->state->data;
    xSemaphoreTake(battery->lock, portMAX_DELAY);
    bool fresh =
        battery->read && xTaskGetTickCount() - battery->read_at < pdMS_TO_TICKS(ADC_BATTERY_CACHE_MS);
    bool ok = fresh || adc_battery__measure(battery);
    *out = (hal_battery_reading_t){.percent = battery->percent};
    xSemaphoreGive(battery->lock);
    return ok ? BRUCE_OK : BRUCE_ERR_IO;
}

static const hal_battery_api_t adc_battery__api = {.read = adc_battery__read, .on_demand = true};

const hal_driver_t adc_battery_driver = {
    .name = "adc-battery",
    .class_id = HAL_CLASS_BATTERY,
    .probe = adc_battery__probe,
    .api = &adc_battery__api,
};
