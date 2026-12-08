#include "lcd.h"

#include <stdlib.h>

#include "esp_attr.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_io_i80.h" // IWYU pragma: keep
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h" // IWYU pragma: keep
#include "esp_log.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "hal/hal_display.h"
#include "hal/hal_gpio.h"
#include "hal/hal_spi.h"
#include "soc/soc_caps.h"

#define TAG "lcd"

typedef struct {
    hal_display_callbacks_t callbacks;
    bool spi; /* Else i80. */
    uint8_t rotation;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
#if SOC_LCD_I80_SUPPORTED
    esp_lcd_i80_bus_handle_t i80;
#endif
} lcd_t;

static int lcd__gpio(const hal_device_t *device, const char *role) {
    return hal_pin_soc_gpio(hal_device_pin(device, role));
}

/* In the transfer ISR, which may run while flash is busy. */
static IRAM_ATTR bool
lcd__on_color_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context) {
    (void)io;
    (void)event;
    const lcd_t *lcd = context;
    bool woken = lcd->callbacks.draw_done != NULL && lcd->callbacks.draw_done(lcd->callbacks.context);
    /* The i80 ISR yields on the return value; the SPI one doesn't. */
    if (woken && lcd->spi) portYIELD_FROM_ISR();
    return woken;
}

static bruce_result_t lcd__probe(const hal_device_t *device) {
    const lcd_config_t *config = device->config;
    if (config == NULL || lcd__gpio(device, "cs") < 0 || lcd__gpio(device, "dc") < 0)
        return BRUCE_ERR_INVALID_ARGUMENT;
    bool spi = hal_spi_bus_config(device) != NULL;
#if SOC_LCD_I80_SUPPORTED
    bool i80 = device->bus == NULL && lcd__gpio(device, "wr") >= 0 && config->i80_max_transfer > 0;
#else
    bool i80 = false;
#endif
    if (!spi && !i80) return BRUCE_ERR_INVALID_ARGUMENT;
    lcd_t *lcd = calloc(1, sizeof(*lcd));
    if (lcd == NULL) return BRUCE_ERR_NO_MEMORY;
    lcd->spi = spi;
    device->state->data = lcd;
    return BRUCE_OK;
}

static void lcd__set_callbacks(const hal_device_t *device, const hal_display_callbacks_t *callbacks) {
    lcd_t *lcd = device->state->data;
    lcd->callbacks = callbacks != NULL ? *callbacks : (hal_display_callbacks_t){0};
}

static bruce_result_t lcd__new_io(const hal_device_t *device, lcd_t *lcd) {
    const lcd_config_t *config = device->config;
    if (lcd->spi) {
        esp_lcd_panel_io_spi_config_t io_config = {
            .dc_gpio_num = lcd__gpio(device, "dc"),
            .cs_gpio_num = lcd__gpio(device, "cs"),
            .pclk_hz = config->pclk_hz,
            .spi_mode = 0,
            /* Direct rendering ping-pongs two DMA buffers: keeping both
             * queued lets Core pack the next while the last two go out. */
            .trans_queue_depth = 2,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
        };
        esp_lcd_spi_bus_handle_t host = (esp_lcd_spi_bus_handle_t)(uintptr_t)hal_spi_bus_config(device)->host;
        return esp_lcd_new_panel_io_spi(host, &io_config, &lcd->io) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
#if SOC_LCD_I80_SUPPORTED
    esp_lcd_i80_bus_config_t bus_config = {
        .dc_gpio_num = lcd__gpio(device, "dc"),
        .wr_gpio_num = lcd__gpio(device, "wr"),
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .bus_width = 8,
        .max_transfer_bytes = config->i80_max_transfer,
        .dma_burst_size = 64,
    };
    static const char *const data_roles[8] = {"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7"};
    for (int i = 0; i < 8; ++i) {
        bus_config.data_gpio_nums[i] = lcd__gpio(device, data_roles[i]);
        if (bus_config.data_gpio_nums[i] < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (esp_lcd_new_i80_bus(&bus_config, &lcd->i80) != ESP_OK) return BRUCE_ERR_IO;
    esp_lcd_panel_io_i80_config_t io_config = {
        .cs_gpio_num = lcd__gpio(device, "cs"),
        .pclk_hz = config->pclk_hz,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels = {.dc_idle_level = 0, .dc_cmd_level = 0, .dc_dummy_level = 0, .dc_data_level = 1},
    };
    return esp_lcd_new_panel_io_i80(lcd->i80, &io_config, &lcd->io) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
#else
    return BRUCE_ERR_UNSUPPORTED;
#endif
}

static void lcd__stop(const hal_device_t *device) {
    lcd_t *lcd = device->state->data;
    (void)hal_device_power(device, false);
    if (lcd->panel != NULL) {
        esp_lcd_panel_disp_on_off(lcd->panel, false);
        esp_lcd_panel_del(lcd->panel);
        lcd->panel = NULL;
    }
    if (lcd->io != NULL) {
        esp_lcd_panel_io_del(lcd->io);
        lcd->io = NULL;
    }
#if SOC_LCD_I80_SUPPORTED
    if (lcd->i80 != NULL) {
        esp_lcd_del_i80_bus(lcd->i80);
        lcd->i80 = NULL;
    }
#endif
}

static void lcd__apply_rotation(const hal_device_t *device, lcd_t *lcd) {
    static const struct {
        bool swap_xy, mirror_x, mirror_y;
    } turns[4] = {
        {false, false, false},
        {true,  true,  false},
        {false, true,  true },
        {true,  false, true }
    };
    const lcd_config_t *config = device->config;
    uint8_t r = lcd->rotation;
    esp_lcd_panel_swap_xy(lcd->panel, turns[r].swap_xy);
    esp_lcd_panel_mirror(lcd->panel, turns[r].mirror_x, turns[r].mirror_y);
    esp_lcd_panel_set_gap(lcd->panel, config->gap[r].x, config->gap[r].y);
}

/* Its rails (a backlight enable) come on once the panel is set up and showing. */
static bruce_result_t lcd__start(const hal_device_t *device) {
    lcd_t *lcd = device->state->data;
    bruce_result_t result = lcd__new_io(device, lcd);
    esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = lcd__on_color_trans_done};
    if (result == BRUCE_OK && esp_lcd_panel_io_register_event_callbacks(lcd->io, &callbacks, lcd) != ESP_OK) {
        result = BRUCE_ERR_IO;
    }
    const lcd_config_t *config = device->config;
    if (result == BRUCE_OK) {
        const hal_pin_t *reset = hal_device_pin(device, "reset");
        esp_lcd_panel_dev_config_t panel_config = {
            .reset_gpio_num = hal_pin_soc_gpio(reset),
            .rgb_ele_order = config->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
            .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,
            .bits_per_pixel = 16,
            .flags.reset_active_high = reset != NULL && (reset->flags & HAL_PIN_ACTIVE_LOW) == 0,
        };
        esp_err_t error = device->driver == &ili9341_driver
                              ? esp_lcd_new_panel_ili9341(lcd->io, &panel_config, &lcd->panel)
                              : esp_lcd_new_panel_st7789(lcd->io, &panel_config, &lcd->panel);
        if (error != ESP_OK) result = BRUCE_ERR_IO;
    }
    if (result != BRUCE_OK) {
        ESP_LOGE(TAG, "%s: panel setup failed", device->name);
        lcd__stop(device);
        return result;
    }
    esp_lcd_panel_reset(lcd->panel);
    esp_lcd_panel_init(lcd->panel);
    for (size_t i = 0; i < config->init_count; ++i) {
        const lcd_init_cmd_t *command = &config->init[i];
        esp_lcd_panel_io_tx_param(
            lcd->io, command->cmd, command->len > 0 ? command->data : NULL, command->len
        );
    }
    lcd__apply_rotation(device, lcd);
    esp_lcd_panel_invert_color(lcd->panel, true);
    esp_lcd_panel_disp_on_off(lcd->panel, true);
    (void)hal_device_power(device, true);
    return BRUCE_OK;
}

static bruce_result_t
lcd__draw(const hal_device_t *device, int x0, int y0, int x1, int y1, const uint16_t *pixels) {
    lcd_t *lcd = device->state->data;
    if (lcd->panel == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    return esp_lcd_panel_draw_bitmap(lcd->panel, x0, y0, x1, y1, pixels) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static void lcd__set_rotation(const hal_device_t *device, uint8_t rotation) {
    lcd_t *lcd = device->state->data;
    lcd->rotation = rotation & 3;
    if (lcd->panel != NULL) lcd__apply_rotation(device, lcd);
}

static bruce_result_t lcd__invert(const hal_device_t *device, bool invert) {
    lcd_t *lcd = device->state->data;
    if (lcd->panel == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    return esp_lcd_panel_invert_color(lcd->panel, invert) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static bruce_result_t lcd__set_enabled(const hal_device_t *device, bool enabled) {
    lcd_t *lcd = device->state->data;
    if (lcd->panel == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    return esp_lcd_panel_disp_on_off(lcd->panel, enabled) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static const hal_display_api_t lcd__api = {
    .set_callbacks = lcd__set_callbacks,
    .draw = lcd__draw,
    .set_rotation = lcd__set_rotation,
    .invert = lcd__invert,
    .set_enabled = lcd__set_enabled,
};

const hal_driver_t st7789_driver = {
    .name = "st7789",
    .class_id = HAL_CLASS_DISPLAY,
    .probe = lcd__probe,
    .start = lcd__start,
    .stop = lcd__stop,
    .api = &lcd__api,
};

const hal_driver_t ili9341_driver = {
    .name = "ili9341",
    .class_id = HAL_CLASS_DISPLAY,
    .probe = lcd__probe,
    .start = lcd__start,
    .stop = lcd__stop,
    .api = &lcd__api,
};
