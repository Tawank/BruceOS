#include "hosted.h"

#include <stdio.h>

#include "sdkconfig.h"

#if CONFIG_ESP_HOSTED_ENABLED

#include "esp_hosted.h"

#include "esp_hosted_transport_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal_coprocessor.h"
#include "hal/hal_gpio.h"

#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "soc/soc_caps.h"
#endif

#define TAG "esp-hosted"

/* As esp-serial-flasher's own ports: EN held low this long, then the boot
 * strap held this long after EN goes high. */
#define ESP_HOSTED__RESET_HOLD_MS 100
#define ESP_HOSTED__BOOT_HOLD_MS 50

/* ESP-Hosted's link (s_running: started for hal_device_get()) and the ROM
 * loader (s_loader: hal_coprocessor.h) never hold the coprocessor at once. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_running;
static bool s_loader;
/* esp_hosted_init() done and not undone: its transport holds the SDIO slot. */
static bool s_hosted_init;
#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
static bool s_slot_ready;
static sdmmc_host_t s_sdio_host;
static sdmmc_card_t s_sdio_card;
#endif

/* ESP-Hosted's reset sequence gives electrical levels. */
static esp_err_t esp_hosted__set_enable(void *context, bool level) {
    const hal_pin_t *enable = context;
    bool active = level != ((enable->flags & HAL_PIN_ACTIVE_LOW) != 0);
    return hal_pin_set(enable, active) == BRUCE_OK ? ESP_OK : ESP_FAIL;
}

static bruce_result_t esp_hosted__probe(const hal_device_t *device) {
    const hal_pin_t *enable = hal_device_pin(device, "enable");
    if (enable == NULL) return BRUCE_OK;
#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
    if (esp_hosted_sdio_set_reset_callback(esp_hosted__set_enable, (void *)enable) != ESP_TRANSPORT_OK)
        return BRUCE_ERR_IO;
#endif
    /* Held in reset until its first user. */
    return hal_pin_set(enable, false);
}

static bruce_result_t esp_hosted__start(const hal_device_t *device) {
    portENTER_CRITICAL(&s_mux);
    bool busy = s_loader;
    if (!busy) s_running = true;
    portEXIT_CRITICAL(&s_mux);
    if (busy) return BRUCE_ERR_BUSY;

    (void)hal_device_power(device, true);
    /* esp_hosted_init() sets the transport up; esp_wifi_init() would connect
     * by itself, but the Bluetooth controller calls need the link already
     * up. Connecting resets the coprocessor first. */
    int error = esp_hosted_init();
    if (error == ESP_OK) {
        s_hosted_init = true;
        error = esp_hosted_connect_to_slave();
    }
    if (error != ESP_OK) {
        /* The transport stays set up (esp_hosted_init() is done once until
         * esp_hosted_deinit()); the next start connects again. */
        ESP_LOGE(TAG, "%s: link did not come up (%d)", device->name, error);
        (void)hal_pin_set(hal_device_pin(device, "enable"), false);
        (void)hal_device_power(device, false);
        s_running = false;
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

static void esp_hosted__stop(const hal_device_t *device) {
    (void)esp_hosted_deinit();
    s_hosted_init = false;
    (void)hal_pin_set(hal_device_pin(device, "enable"), false);
    (void)hal_device_power(device, false);
    s_running = false;
}

/* ---- ROM loader (hal_coprocessor.h) ------------------------------------- */

#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE

static bruce_result_t esp_hosted__esp_result(esp_err_t error) {
    if (error == ESP_OK) return BRUCE_OK;
    if (error == ESP_ERR_TIMEOUT) return BRUCE_ERR_TIMEOUT;
    if (error == ESP_ERR_INVALID_ARG || error == ESP_ERR_INVALID_SIZE) return BRUCE_ERR_INVALID_ARGUMENT;
    if (error == ESP_ERR_NO_MEM) return BRUCE_ERR_NO_MEMORY;
    if (error == ESP_ERR_NOT_SUPPORTED) return BRUCE_ERR_UNSUPPORTED;
    return BRUCE_ERR_IO;
}

static void esp_hosted__loader_end(const hal_device_t *device);

/* The SDIO slot ESP-Hosted uses, set up as esp-serial-flasher's own ESP32
 * SDIO port does (internal pull-ups, 20 MHz) for the ROM loader. */
static bruce_result_t esp_hosted__loader_begin(const hal_device_t *device) {
    portENTER_CRITICAL(&s_mux);
    bool busy = s_running || s_loader || device->state->users > 0;
    if (!busy) s_loader = true;
    portEXIT_CRITICAL(&s_mux);
    if (busy) return BRUCE_ERR_BUSY;

    /* A link that failed to come up leaves ESP-Hosted's transport on the slot. */
    if (s_hosted_init) {
        (void)esp_hosted_deinit();
        s_hosted_init = false;
    }
    (void)hal_device_power(device, true);

    /* Already there (ESP-Hosted leaves the controller up) is fine. */
    esp_err_t error = sdmmc_host_init();
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "%s: SDMMC host init failed (%s)", device->name, esp_err_to_name(error));
        esp_hosted__loader_end(device);
        return esp_hosted__esp_result(error);
    }
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    slot_config.width = CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH;
#if SOC_SDMMC_USE_GPIO_MATRIX
    slot_config.clk = CONFIG_ESP_HOSTED_SDIO_PIN_CLK;
    slot_config.cmd = CONFIG_ESP_HOSTED_SDIO_PIN_CMD;
    slot_config.d0 = CONFIG_ESP_HOSTED_SDIO_PIN_D0;
#if CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH == 4
    slot_config.d1 = CONFIG_ESP_HOSTED_SDIO_PIN_D1;
    slot_config.d2 = CONFIG_ESP_HOSTED_SDIO_PIN_D2;
    slot_config.d3 = CONFIG_ESP_HOSTED_SDIO_PIN_D3;
#endif
#endif
    error = sdmmc_host_init_slot(CONFIG_ESP_HOSTED_SDIO_SLOT, &slot_config);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "%s: SDIO slot init failed (%s)", device->name, esp_err_to_name(error));
        esp_hosted__loader_end(device);
        return esp_hosted__esp_result(error);
    }
    s_slot_ready = true;

    s_sdio_host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    s_sdio_host.flags = (CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH == 4 ? SDMMC_HOST_FLAG_4BIT : SDMMC_HOST_FLAG_1BIT) |
                        SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
    s_sdio_host.slot = CONFIG_ESP_HOSTED_SDIO_SLOT;
    s_sdio_host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    s_sdio_card = (sdmmc_card_t){0};
    return BRUCE_OK;
}

/* Held in reset again, as after probe(); its next user resets it. */
static void esp_hosted__loader_end(const hal_device_t *device) {
    if (!s_loader) return;
    if (s_slot_ready) {
        /* The slot only, as ESP-Hosted's own teardown: the controller stays. */
        (void)sdmmc_host_deinit_slot(CONFIG_ESP_HOSTED_SDIO_SLOT);
        s_slot_ready = false;
    }
    (void)hal_pin_set(hal_device_pin(device, "boot"), false);
    (void)hal_pin_set(hal_device_pin(device, "enable"), false);
    (void)hal_device_power(device, false);
    s_loader = false;
}

static bruce_result_t esp_hosted__reset(const hal_device_t *device, bool download) {
    if (!s_loader) return BRUCE_ERR_BUSY;
    const hal_pin_t *enable = hal_device_pin(device, "enable");
    const hal_pin_t *boot = download ? hal_device_pin(device, "boot") : NULL;
    if (enable == NULL) return BRUCE_ERR_UNSUPPORTED;
    if (boot != NULL) (void)hal_pin_set(boot, true);
    bruce_result_t result = hal_pin_set(enable, false);
    vTaskDelay(pdMS_TO_TICKS(ESP_HOSTED__RESET_HOLD_MS));
    if (result == BRUCE_OK) result = hal_pin_set(enable, true);
    if (boot != NULL) {
        vTaskDelay(pdMS_TO_TICKS(ESP_HOSTED__BOOT_HOLD_MS));
        (void)hal_pin_set(boot, false);
    }
    return result;
}

static bruce_result_t esp_hosted__sdio_card_init(const hal_device_t *device) {
    (void)device;
    if (!s_slot_ready) return BRUCE_ERR_BUSY;
    return esp_hosted__esp_result(sdmmc_card_init(&s_sdio_host, &s_sdio_card));
}

static bruce_result_t esp_hosted__sdio_read(const hal_device_t *device, uint8_t function, uint32_t address,
                                            void *data, size_t size) {
    (void)device;
    if (!s_slot_ready) return BRUCE_ERR_BUSY;
    return esp_hosted__esp_result(sdmmc_io_read_bytes(&s_sdio_card, function, address, data, size));
}

static bruce_result_t esp_hosted__sdio_write(const hal_device_t *device, uint8_t function, uint32_t address,
                                             const void *data, size_t size) {
    (void)device;
    if (!s_slot_ready) return BRUCE_ERR_BUSY;
    return esp_hosted__esp_result(sdmmc_io_write_bytes(&s_sdio_card, function, address, data, size));
}

static const hal_coprocessor_api_t esp_hosted__api = {
    .loader_begin = esp_hosted__loader_begin,
    .loader_end = esp_hosted__loader_end,
    .reset = esp_hosted__reset,
    .sdio_card_init = esp_hosted__sdio_card_init,
    .sdio_read = esp_hosted__sdio_read,
    .sdio_write = esp_hosted__sdio_write,
};

#define ESP_HOSTED__API (&esp_hosted__api)

#else

#define ESP_HOSTED__API NULL

#endif

static void esp_hosted__describe(const hal_device_t *device, char *out, size_t size) {
    if (s_loader) {
        snprintf(out, size, "ROM loader (flashing)");
    } else if (device->state->users > 0) {
        snprintf(out, size, "link up, %d users", device->state->users);
    } else {
        snprintf(out, size, "off");
    }
}

#else

#define ESP_HOSTED__API NULL

static bruce_result_t esp_hosted__probe(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static bruce_result_t esp_hosted__start(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static void esp_hosted__stop(const hal_device_t *device) { (void)device; }

static void esp_hosted__describe(const hal_device_t *device, char *out, size_t size) {
    (void)device;
    snprintf(out, size, "ESP-Hosted not built in");
}

#endif

const hal_driver_t esp_hosted_driver = {
    .name = "esp-hosted",
    .class_id = HAL_CLASS_COPROCESSOR,
    .probe = esp_hosted__probe,
    .start = esp_hosted__start,
    .stop = esp_hosted__stop,
    .describe = esp_hosted__describe,
    .api = ESP_HOSTED__API,
};
