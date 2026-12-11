#include "mipi_dsi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "hal/hal_display.h"
#include "hal/hal_led.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_MIPI_DSI_SUPPORTED && SOC_PPA_SUPPORTED

#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_gpio.h"

#define TAG "mipi_dsi"

/* MIPI DCS commands. */
#define DCS_SLEEP_IN 0x10
#define DCS_INVERT_OFF 0x20
#define DCS_INVERT_ON 0x21
#define DCS_DISPLAY_OFF 0x28
#define DCS_DISPLAY_ON 0x29
#define DCS_BRIGHTNESS 0x51

/* Reset timing, as LilyGO's T-Display-P4 bring-up holds it. */
#define MIPI_DSI_RESET_MS 10
#define MIPI_DSI_BOOT_MS 120

typedef struct {
    hal_display_callbacks_t callbacks;
    uint8_t rotation;
    int16_t brightness; /* Last level a brightness device asked for; -1: none yet. */
    esp_lcd_dsi_bus_handle_t bus;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    uint16_t *framebuffer;
    size_t framebuffer_size;
    ppa_client_handle_t ppa;
    bool streaming; /* DEBUG (flash hunt): set once the video stream runs. */
} mipi_dsi_t;

/* From the PPA's ISR, which may run while flash is busy. */
static IRAM_ATTR bool mipi_dsi__on_ppa_done(ppa_client_handle_t client, ppa_event_data_t *event, void *context) {
    (void)client;
    (void)event;
    const mipi_dsi_t *dsi = context;
    return dsi->callbacks.draw_done != NULL && dsi->callbacks.draw_done(dsi->callbacks.context);
}

/* DEBUG (flash hunt): IDF's bridge ISR clears the DSI underrun flag and only
 * logs it through the ROM; this masks that interrupt and polls the raw flag
 * instead, logging each underrun with the last draw before it. */
#include "esp_timer.h"
#include "soc/mipi_dsi_bridge_struct.h"
static volatile int64_t mipi_dsi__dbg_draw_us;
static volatile int mipi_dsi__dbg_draw_x, mipi_dsi__dbg_draw_y, mipi_dsi__dbg_draw_w, mipi_dsi__dbg_draw_h;
static volatile uint32_t mipi_dsi__dbg_draws;
static void mipi_dsi__dbg_monitor(void *arg) {
    (void)arg;
    uint32_t underruns = 0;
    uint32_t min_depth = UINT32_MAX;
    int64_t last_report = esp_timer_get_time();
    MIPI_DSI_BRIDGE.int_ena.underrun_int_ena = 0;
    MIPI_DSI_BRIDGE.int_clr.underrun_int_clr = 1;
    ESP_LOGW(TAG, "DBG monitor running, fifo depth %lu", (unsigned long)MIPI_DSI_BRIDGE.fifo_flow_status.raw_buf_depth);
    for (;;) {
        uint32_t depth = MIPI_DSI_BRIDGE.fifo_flow_status.raw_buf_depth;
        if (depth < min_depth) min_depth = depth;
        if (MIPI_DSI_BRIDGE.int_raw.underrun_int_raw) {
            MIPI_DSI_BRIDGE.int_clr.underrun_int_clr = 1;
            int64_t now = esp_timer_get_time();
            ++underruns;
            ESP_LOGW(TAG, "DBG UNDERRUN #%lu at %lld ms; last draw %lld ms before, %d,%d %dx%d, draws %lu",
                     (unsigned long)underruns, now / 1000, (now - mipi_dsi__dbg_draw_us) / 1000, mipi_dsi__dbg_draw_x,
                     mipi_dsi__dbg_draw_y, mipi_dsi__dbg_draw_w, mipi_dsi__dbg_draw_h,
                     (unsigned long)mipi_dsi__dbg_draws);
        }
        int64_t now = esp_timer_get_time();
        if (now - last_report >= 10 * 1000 * 1000) {
            ESP_LOGW(TAG, "DBG monitor: %lu underruns, min fifo depth %lu, draws %lu", (unsigned long)underruns,
                     (unsigned long)min_depth, (unsigned long)mipi_dsi__dbg_draws);
            min_depth = UINT32_MAX;
            last_report = now;
        }
        vTaskDelay(1);
    }
}

static bruce_result_t mipi_dsi__probe(const hal_device_t *device) {
    const mipi_dsi_config_t *config = device->config;
    if (config == NULL || config->width <= 2 * config->margin || config->height <= 2 * config->margin ||
        config->lanes == 0)
        return BRUCE_ERR_INVALID_ARGUMENT;
    mipi_dsi_t *dsi = calloc(1, sizeof(*dsi));
    if (dsi == NULL) return BRUCE_ERR_NO_MEMORY;
    dsi->brightness = -1;
    device->state->data = dsi;
    return BRUCE_OK;
}

static void mipi_dsi__set_callbacks(const hal_device_t *device, const hal_display_callbacks_t *callbacks) {
    mipi_dsi_t *dsi = device->state->data;
    dsi->callbacks = callbacks != NULL ? *callbacks : (hal_display_callbacks_t){0};
}

static bool mipi_dsi__command(mipi_dsi_t *dsi, uint8_t cmd, const uint8_t *data, size_t len) {
    /* DEBUG (flash hunt): commands sent while the video stream runs. */
    if (dsi->streaming) ESP_LOGW(TAG, "DBG cmd 0x%02X len %u data0 0x%02X", cmd, (unsigned)len, len ? data[0] : 0);
    return dsi->io != NULL && esp_lcd_panel_io_tx_param(dsi->io, cmd, data, len) == ESP_OK;
}

static void mipi_dsi__stop(const hal_device_t *device) {
    mipi_dsi_t *dsi = device->state->data;
    dsi->streaming = false; /* DEBUG (flash hunt) */
    (void)hal_device_power(device, false);
    if (dsi->ppa != NULL) {
        ppa_unregister_client(dsi->ppa);
        dsi->ppa = NULL;
    }
    if (dsi->io != NULL) {
        (void)mipi_dsi__command(dsi, DCS_DISPLAY_OFF, NULL, 0);
        (void)mipi_dsi__command(dsi, DCS_SLEEP_IN, NULL, 0);
    }
    if (dsi->panel != NULL) {
        esp_lcd_panel_del(dsi->panel);
        dsi->panel = NULL;
    }
    if (dsi->io != NULL) {
        esp_lcd_panel_io_del(dsi->io);
        dsi->io = NULL;
    }
    if (dsi->bus != NULL) {
        esp_lcd_del_dsi_bus(dsi->bus);
        dsi->bus = NULL;
    }
    dsi->framebuffer = NULL;
    (void)hal_pin_set(hal_device_pin(device, "reset"), true);
}

/* Reads the controller's ID; true when it is the one the config names. */
static bool mipi_dsi__check_id(const hal_device_t *device, mipi_dsi_t *dsi) {
    const mipi_dsi_config_t *config = device->config;
    if (config->id_len == 0) return true;
    uint16_t id = 0;
    for (uint8_t i = 0; i < config->id_len; ++i) {
        uint8_t byte = 0;
        if (esp_lcd_panel_io_rx_param(dsi->io, config->id_reg + i, &byte, 1) != ESP_OK) {
            ESP_LOGE(TAG, "%s: reading the panel ID failed", device->name);
            return false;
        }
        id = (uint16_t)(id << 8 | byte);
    }
    if (id != config->id) {
        ESP_LOGE(TAG, "%s: panel ID 0x%04X, this build is for 0x%04X", device->name, id, config->id);
        return false;
    }
    return true;
}

static bruce_result_t mipi_dsi__setup(const hal_device_t *device, mipi_dsi_t *dsi) {
    const mipi_dsi_config_t *config = device->config;
    const hal_pin_t *reset = hal_device_pin(device, "reset");
    if (reset != NULL) {
        (void)hal_pin_set(reset, true);
        vTaskDelay(pdMS_TO_TICKS(MIPI_DSI_RESET_MS));
        (void)hal_pin_set(reset, false);
        vTaskDelay(pdMS_TO_TICKS(MIPI_DSI_BOOT_MS));
    }

    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = config->lanes,
        /* 0: IDF's default for the chip revision built for. P4s before v3.0
         * have no XTAL reference (MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT) and
         * abort on it; they take PLL_F20M. */
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = config->lane_mbps,
    };
    if (esp_lcd_new_dsi_bus(&bus_config, &dsi->bus) != ESP_OK) return BRUCE_ERR_IO;
    esp_lcd_dbi_io_config_t io_config = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    if (esp_lcd_new_panel_io_dbi(dsi->bus, &io_config, &dsi->io) != ESP_OK) return BRUCE_ERR_IO;
    esp_lcd_dpi_panel_config_t panel_config = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = config->dpi_clock_mhz,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 1,
        .video_timing = {
            .h_size = config->width,
            .v_size = config->height,
            .hsync_pulse_width = config->hsync,
            .hsync_back_porch = config->hbp,
            .hsync_front_porch = config->hfp,
            .vsync_pulse_width = config->vsync,
            .vsync_back_porch = config->vbp,
            .vsync_front_porch = config->vfp,
        },
    };
    if (esp_lcd_new_panel_dpi(dsi->bus, &panel_config, &dsi->panel) != ESP_OK) return BRUCE_ERR_IO;
    if (!mipi_dsi__check_id(device, dsi)) return BRUCE_ERR_NOT_FOUND;

    for (size_t i = 0; i < config->init_count; ++i) {
        const mipi_dsi_init_cmd_t *command = &config->init[i];
        if (!mipi_dsi__command(dsi, command->cmd, command->data, command->len)) return BRUCE_ERR_IO;
        if (command->delay_ms > 0) vTaskDelay(pdMS_TO_TICKS(command->delay_ms));
    }
    /* Starts the video stream from the framebuffer. */
    if (esp_lcd_panel_init(dsi->panel) != ESP_OK) return BRUCE_ERR_IO;
    void *framebuffer = NULL;
    if (esp_lcd_dpi_panel_get_frame_buffer(dsi->panel, 1, &framebuffer) != ESP_OK) return BRUCE_ERR_IO;
    dsi->framebuffer = framebuffer;
    dsi->framebuffer_size = (size_t)config->width * config->height * sizeof(uint16_t);
    /* esp_lcd allocates it zeroed and written back: black, so the margin
     * around the screen stays dark (an AMOLED's off). */

    /* Direct rendering ping-pongs two buffers and queues both, as for lcd.c's panel IO. */
    ppa_client_config_t ppa_config = {.oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 2};
    if (ppa_register_client(&ppa_config, &dsi->ppa) != ESP_OK) return BRUCE_ERR_IO;
    ppa_event_callbacks_t ppa_callbacks = {.on_trans_done = mipi_dsi__on_ppa_done};
    if (ppa_client_register_event_callbacks(dsi->ppa, &ppa_callbacks) != ESP_OK) return BRUCE_ERR_IO;

    dsi->streaming = true; /* DEBUG (flash hunt) */
    static bool dbg_monitor_started; /* DEBUG (flash hunt) */
    if (!dbg_monitor_started) {
        dbg_monitor_started = true;
        xTaskCreate(mipi_dsi__dbg_monitor, "dsi_dbg", 3072, NULL, 2, NULL);
    }
    /* The init table leaves a self-dimming panel dark; bring back its level. */
    if (dsi->brightness >= 0) {
        uint8_t level = (uint8_t)dsi->brightness;
        (void)mipi_dsi__command(dsi, DCS_BRIGHTNESS, &level, 1);
    }
    return BRUCE_OK;
}

/* Its rails come on once the panel is set up and showing. */
static bruce_result_t mipi_dsi__start(const hal_device_t *device) {
    mipi_dsi_t *dsi = device->state->data;
    bruce_result_t result = mipi_dsi__setup(device, dsi);
    if (result != BRUCE_OK) {
        ESP_LOGE(TAG, "%s: panel setup failed", device->name);
        mipi_dsi__stop(device);
        return result;
    }
    (void)hal_device_power(device, true);
    return BRUCE_OK;
}

/* Copies a block into the framebuffer, turned for the rotation. Core's
 * rotation r shows the frame turned r quarter turns clockwise from the
 * panel's own orientation: its point (x, y) lands at (W-1-y, x) for 1,
 * (W-1-x, H-1-y) for 2 and (y, H-1-x) for 3, W and H being the screen's
 * (the panel's less the margin), then moved in by the margin. The PPA
 * turns counter-clockwise, so 1 is its 270 degrees and 3 its 90. */
static bruce_result_t
mipi_dsi__draw(const hal_device_t *device, int x0, int y0, int x1, int y1, const uint16_t *pixels) {
    mipi_dsi_t *dsi = device->state->data;
    const mipi_dsi_config_t *config = device->config;
    if (dsi->ppa == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    int w = x1 - x0, h = y1 - y0;
    int margin = config->margin;
    int width = config->width - 2 * margin, height = config->height - 2 * margin;
    bool swapped = (dsi->rotation & 1) != 0;
    if (w <= 0 || h <= 0 || x0 < 0 || y0 < 0 || x1 > (swapped ? height : width) || y1 > (swapped ? width : height))
        return BRUCE_ERR_INVALID_ARGUMENT;

    static const ppa_srm_rotation_angle_t angles[4] = {
        PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_270, PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_90
    };
    int out_x, out_y;
    switch (dsi->rotation) {
        case 1: out_x = width - y1; out_y = x0; break;
        case 2: out_x = width - x1; out_y = height - y1; break;
        case 3: out_x = y0; out_y = height - x1; break;
        default: out_x = x0; out_y = y0; break;
    }
    out_x += margin;
    out_y += margin;
    /* DEBUG (flash hunt): the last draw, for the underrun monitor. */
    mipi_dsi__dbg_draw_x = out_x;
    mipi_dsi__dbg_draw_y = out_y;
    mipi_dsi__dbg_draw_w = w;
    mipi_dsi__dbg_draw_h = h;
    mipi_dsi__dbg_draw_us = esp_timer_get_time();
    ++mipi_dsi__dbg_draws;
    ppa_srm_oper_config_t operation = {
        .in = {
            .buffer = pixels,
            .pic_w = (uint32_t)w,
            .pic_h = (uint32_t)h,
            .block_w = (uint32_t)w,
            .block_h = (uint32_t)h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = dsi->framebuffer,
            .buffer_size = (uint32_t)dsi->framebuffer_size,
            .pic_w = config->width,
            .pic_h = config->height,
            .block_offset_x = (uint32_t)out_x,
            .block_offset_y = (uint32_t)out_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = angles[dsi->rotation & 3],
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
        /* mipi_dsi__on_ppa_done()'s context: the PPA takes it per transaction. */
        .user_data = dsi,
    };
    esp_err_t error = ppa_do_scale_rotate_mirror(dsi->ppa, &operation);
    /* DEBUG (flash hunt): large draws and any the PPA refuses. */
    if (error != ESP_OK || w * h >= width * height / 8) {
        ESP_LOGW(TAG, "DBG draw %d,%d-%d,%d rot %u out %d,%d: %s", x0, y0, x1, y1, dsi->rotation, out_x, out_y,
                 esp_err_to_name(error));
    }
    return error == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static void mipi_dsi__set_rotation(const hal_device_t *device, uint8_t rotation) {
    mipi_dsi_t *dsi = device->state->data;
    dsi->rotation = rotation & 3;
}

static bruce_result_t mipi_dsi__invert(const hal_device_t *device, bool invert) {
    mipi_dsi_t *dsi = device->state->data;
    if (dsi->io == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    return mipi_dsi__command(dsi, invert ? DCS_INVERT_ON : DCS_INVERT_OFF, NULL, 0) ? BRUCE_OK : BRUCE_ERR_IO;
}

static bruce_result_t mipi_dsi__set_enabled(const hal_device_t *device, bool enabled) {
    mipi_dsi_t *dsi = device->state->data;
    if (dsi->io == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    return mipi_dsi__command(dsi, enabled ? DCS_DISPLAY_ON : DCS_DISPLAY_OFF, NULL, 0) ? BRUCE_OK : BRUCE_ERR_IO;
}

static void mipi_dsi__describe(const hal_device_t *device, char *out, size_t size) {
    const mipi_dsi_config_t *config = device->config;
    const mipi_dsi_t *dsi = device->state->data;
    snprintf(
        out, size, "%ux%u, %u lanes at %u Mbps, %s", config->width, config->height, config->lanes,
        config->lane_mbps, dsi->panel != NULL ? "on" : "off"
    );
}

/* ---- Brightness ---------------------------------------------------------- */

static bruce_result_t mipi_dsi_brightness__probe(const hal_device_t *device) {
    const hal_device_t *display = device->bus;
    return display != NULL && display->driver == &mipi_dsi_driver ? BRUCE_OK : BRUCE_ERR_INVALID_ARGUMENT;
}

static bruce_result_t mipi_dsi_brightness__set(const hal_device_t *device, uint8_t brightness) {
    mipi_dsi_t *dsi = device->bus->state->data;
    dsi->brightness = brightness;
    if (dsi->io == NULL) return BRUCE_OK; /* Sent when the panel starts. */
    return mipi_dsi__command(dsi, DCS_BRIGHTNESS, &brightness, 1) ? BRUCE_OK : BRUCE_ERR_IO;
}

#else

static bruce_result_t mipi_dsi__probe(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static bruce_result_t mipi_dsi_brightness__probe(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

/* Never called: probe fails, so the device is never ready. */
static void mipi_dsi__set_callbacks(const hal_device_t *device, const hal_display_callbacks_t *callbacks) {
    (void)device;
    (void)callbacks;
}

static bruce_result_t
mipi_dsi__draw(const hal_device_t *device, int x0, int y0, int x1, int y1, const uint16_t *pixels) {
    (void)device;
    (void)x0;
    (void)y0;
    (void)x1;
    (void)y1;
    (void)pixels;
    return BRUCE_ERR_UNSUPPORTED;
}

static void mipi_dsi__set_rotation(const hal_device_t *device, uint8_t rotation) {
    (void)device;
    (void)rotation;
}

static bruce_result_t mipi_dsi__invert(const hal_device_t *device, bool invert) {
    (void)device;
    (void)invert;
    return BRUCE_ERR_UNSUPPORTED;
}

static bruce_result_t mipi_dsi__set_enabled(const hal_device_t *device, bool enabled) {
    (void)device;
    (void)enabled;
    return BRUCE_ERR_UNSUPPORTED;
}

static bruce_result_t mipi_dsi__start(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static void mipi_dsi__stop(const hal_device_t *device) { (void)device; }

static void mipi_dsi__describe(const hal_device_t *device, char *out, size_t size) {
    (void)device;
    snprintf(out, size, "no MIPI-DSI on this chip");
}

static bruce_result_t mipi_dsi_brightness__set(const hal_device_t *device, uint8_t brightness) {
    (void)device;
    (void)brightness;
    return BRUCE_ERR_UNSUPPORTED;
}

#endif

static const hal_display_api_t mipi_dsi__api = {
    .set_callbacks = mipi_dsi__set_callbacks,
    .draw = mipi_dsi__draw,
    .set_rotation = mipi_dsi__set_rotation,
    .invert = mipi_dsi__invert,
    .set_enabled = mipi_dsi__set_enabled,
#if CONFIG_SPIRAM
    /* The PPA reads draw's pixels from anywhere and writes the cache back
     * itself; a panel-sized transfer buffer doesn't fit in internal RAM. */
    .transfer_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
#endif
};

const hal_driver_t mipi_dsi_driver = {
    .name = "mipi-dsi",
    .class_id = HAL_CLASS_DISPLAY,
    .probe = mipi_dsi__probe,
    .start = mipi_dsi__start,
    .stop = mipi_dsi__stop,
    .describe = mipi_dsi__describe,
    .api = &mipi_dsi__api,
};

static const hal_led_api_t mipi_dsi_brightness__api = {.set = mipi_dsi_brightness__set};

const hal_driver_t mipi_dsi_brightness_driver = {
    .name = "mipi-dsi-brightness",
    .class_id = HAL_CLASS_LED,
    .probe = mipi_dsi_brightness__probe,
    .api = &mipi_dsi_brightness__api,
};
