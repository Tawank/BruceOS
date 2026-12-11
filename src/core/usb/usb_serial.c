#include "core_sdk/usb_serial.h"

#include "sdkconfig.h"

#include "core/usb/usb_internal.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "usb/cdc_acm_host.h"
#include "usb/vcp_ch34x.h"
#include "usb/vcp_cp210x.h"
#include "usb/vcp_ftdi.h"

/* Received bytes the app hasn't read yet; more are dropped. */
#define USB_SERIAL__RX_BUFFER 4096
#define USB_SERIAL__TX_BUFFER 512
#define USB_SERIAL__TX_TIMEOUT_MS 1000
/* How long an open looks for its device: it's plugged in already (0 would
 * wait forever). */
#define USB_SERIAL__FIND_MS 1
#define USB_SERIAL__DRIVER_STACK 4096
/* Above the apps reading it, as the driver asks, and the USB host task (5). */
#define USB_SERIAL__DRIVER_PRIORITY 6

static const char *const TAG = "usb_serial";

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_lock_mux = portMUX_INITIALIZER_UNLOCKED;

/* From usb_serial__open() to usb_serial__close(): the app's, read without the lock. */
static StreamBufferHandle_t s_rx;
/* The adapter and its driver; let go of once it's unplugged or Host stops. */
static cdc_acm_dev_hdl_t s_device;
static bool s_installed;
static volatile bool s_gone;
static const char *s_name = "";

static void usb_serial__lock(void) {
    portENTER_CRITICAL(&s_lock_mux);
    if (s_lock == NULL) s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    portEXIT_CRITICAL(&s_lock_mux);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void usb_serial__unlock(void) { xSemaphoreGive(s_lock); }

/* The driver's task. Full: the rest is dropped, as a UART's FIFO would. */
static bool usb_serial__received(const uint8_t *data, size_t size, void *arg) {
    static uint32_t s_chunks;
    if ((s_chunks++ & 0xFF) == 0) ESP_LOGI(TAG, "received chunk %lu (%u bytes)", (unsigned long)s_chunks, (unsigned)size);
    (void)xStreamBufferSend((StreamBufferHandle_t)arg, data, size, 0);
    return true;
}

/* The driver's task: closing is left to the app's next call. */
static void usb_serial__event(const cdc_acm_host_dev_event_data_t *event, void *arg) {
    (void)arg;
    if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        ESP_LOGI(TAG, "adapter disconnected");
        s_gone = true;
    } else if (event->type == CDC_ACM_HOST_ERROR) {
        ESP_LOGW(TAG, "adapter error %d", event->data.error);
    }
}

static void usb_serial__release_locked(void) {
    if (s_device != NULL) (void)cdc_acm_host_close(s_device);
    s_device = NULL;
    if (s_installed) (void)cdc_acm_host_uninstall();
    s_installed = false;
}

static cdc_acm_line_coding_t usb_serial__line(const bruce_usb_serial_config_t *config) {
    bruce_usb_serial_config_t line = config != NULL ? *config : (bruce_usb_serial_config_t){0};
    return (cdc_acm_line_coding_t){
        .dwDTERate = line.baud != 0 ? line.baud : 115200,
        .bCharFormat = line.stop_bits == 2 ? 2 : 0,
        .bParityType = line.parity == BRUCE_USB_SERIAL_PARITY_ODD    ? 1
                       : line.parity == BRUCE_USB_SERIAL_PARITY_EVEN ? 2
                                                                     : 0,
        .bDataBits = line.data_bits >= 5 && line.data_bits <= 8 ? line.data_bits : 8,
    };
}

/* Vendor chips first, by their VID: a generic CDC-ACM open would take them too. */
static bool usb_serial__find(const cdc_acm_host_device_config_t *device) {
    if (ch34x_vcp_open(CH34X_PID_AUTO, 0, device, &s_device) == ESP_OK) {
        s_name = "CH340";
    } else if (cp210x_vcp_open(CP210X_PID_AUTO, 0, device, &s_device) == ESP_OK) {
        s_name = "CP210x";
    } else if (ftdi_vcp_open(FTDI_PID_AUTO, 0, device, &s_device) == ESP_OK) {
        s_name = "FTDI";
    } else if (cdc_acm_host_open(CDC_HOST_ANY_VID, CDC_HOST_ANY_PID, 0, device, &s_device) == ESP_OK) {
        s_name = "CDC-ACM";
    } else {
        s_device = NULL;
        return false;
    }
    return true;
}

static bruce_result_t usb_serial__open_locked(const bruce_usb_serial_config_t *config) {
    s_rx = xStreamBufferCreate(USB_SERIAL__RX_BUFFER, 1);
    if (s_rx == NULL) return BRUCE_ERR_NO_MEMORY;
    const cdc_acm_host_driver_config_t driver = {
        .driver_task_stack_size = USB_SERIAL__DRIVER_STACK,
        .driver_task_priority = USB_SERIAL__DRIVER_PRIORITY,
        .xCoreID = tskNO_AFFINITY,
    };
    esp_err_t err = cdc_acm_host_install(&driver);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "driver install: %s", esp_err_to_name(err));
        return err == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_IO;
    }
    s_installed = true;
    s_gone = false;
    ESP_LOGI(TAG, "driver installed, looking for an adapter");
    const cdc_acm_host_device_config_t device = {
        .connection_timeout_ms = USB_SERIAL__FIND_MS,
        .out_buffer_size = USB_SERIAL__TX_BUFFER,
        .event_cb = usb_serial__event,
        .data_cb = usb_serial__received,
        .user_arg = s_rx,
    };
    if (!usb_serial__find(&device)) {
        usb_serial__release_locked();
        ESP_LOGI(TAG, "no adapter, driver uninstalled");
        return BRUCE_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "opened %s, setting line coding", s_name);
    cdc_acm_line_coding_t line = usb_serial__line(config);
    err = cdc_acm_host_line_coding_set(s_device, &line);
    if (err != ESP_OK) ESP_LOGW(TAG, "%s line coding: %s", s_name, esp_err_to_name(err));
    /* As terminals do on open; some CDC-ACM devices send nothing until DTR. */
    err = cdc_acm_host_set_control_line_state(s_device, true, true);
    ESP_LOGI(TAG, "%s ready (DTR/RTS: %s)", s_name, esp_err_to_name(err));
    return BRUCE_OK;
}

bool usb_serial__supported(void) { return usb__mode_supported(BRUCE_USB_MODE_HOST); }

bruce_result_t usb_serial__open(const bruce_usb_serial_config_t *config) {
    if (!usb_serial__supported()) return BRUCE_ERR_UNSUPPORTED;
    if (usb__mode() != BRUCE_USB_MODE_HOST) return BRUCE_ERR_INVALID_STATE;
    usb_serial__lock();
    /* Open until its app closes it, unplugged or not. */
    if (s_rx != NULL) {
        usb_serial__unlock();
        return BRUCE_ERR_BUSY;
    }
    bruce_result_t result = usb_serial__open_locked(config);
    if (result != BRUCE_OK) {
        if (s_rx != NULL) vStreamBufferDelete(s_rx);
        s_rx = NULL;
        s_name = "";
    }
    usb_serial__unlock();
    return result;
}

bool usb_serial__is_open(void) { return s_device != NULL && !s_gone; }

const char *usb_serial__name(void) { return s_name; }

bruce_result_t usb_serial__configure(const bruce_usb_serial_config_t *config) {
    usb_serial__lock();
    bruce_result_t result = BRUCE_ERR_NOT_FOUND;
    if (s_device != NULL && !s_gone) {
        cdc_acm_line_coding_t line = usb_serial__line(config);
        result = cdc_acm_host_line_coding_set(s_device, &line) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
    usb_serial__unlock();
    return result;
}

bruce_result_t usb_serial__set_lines(bool dtr, bool rts) {
    usb_serial__lock();
    bruce_result_t result = BRUCE_ERR_NOT_FOUND;
    if (s_device != NULL && !s_gone) {
        result = cdc_acm_host_set_control_line_state(s_device, dtr, rts) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
    usb_serial__unlock();
    return result;
}

bruce_result_t usb_serial__read(void *buffer, size_t capacity, uint32_t timeout_ms, size_t *out_size) {
    if (out_size != NULL) *out_size = 0;
    StreamBufferHandle_t rx = s_rx;
    if (rx == NULL) return BRUCE_ERR_INVALID_STATE;
    if (buffer == NULL || capacity == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    TickType_t wait = s_gone || s_device == NULL ? 0 : pdMS_TO_TICKS(timeout_ms);
    size_t size = xStreamBufferReceive(rx, buffer, capacity, wait);
    if (size > 0) {
        if (out_size != NULL) *out_size = size;
        return BRUCE_OK;
    }
    if (!s_gone && s_device != NULL) return BRUCE_ERR_TIMEOUT;
    usb_serial__lock();
    usb_serial__release_locked();
    usb_serial__unlock();
    return BRUCE_ERR_NOT_FOUND;
}

bruce_result_t usb_serial__write(const void *data, size_t size) {
    if (data == NULL && size > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (size == 0) return BRUCE_OK;
    usb_serial__lock();
    bruce_result_t result = BRUCE_ERR_NOT_FOUND;
    if (s_device != NULL && !s_gone) {
        esp_err_t err = cdc_acm_host_data_tx_blocking(s_device, data, size, USB_SERIAL__TX_TIMEOUT_MS);
        result = err == ESP_OK ? BRUCE_OK : err == ESP_ERR_TIMEOUT ? BRUCE_ERR_TIMEOUT : BRUCE_ERR_IO;
    }
    usb_serial__unlock();
    return result;
}

void usb_serial__close(void) {
    usb_serial__lock();
    usb_serial__release_locked();
    if (s_rx != NULL) vStreamBufferDelete(s_rx);
    s_rx = NULL;
    s_gone = false;
    s_name = "";
    usb_serial__unlock();
}

bool usb_serial__holds_host(void) { return s_rx != NULL; }

void usb_serial__host_stopping(void) {
    usb_serial__lock();
    if (s_device != NULL) s_gone = true;
    usb_serial__release_locked();
    usb_serial__unlock();
}

#else

bool usb_serial__supported(void) { return false; }

bruce_result_t usb_serial__open(const bruce_usb_serial_config_t *config) {
    (void)config;
    return BRUCE_ERR_UNSUPPORTED;
}

bool usb_serial__is_open(void) { return false; }

const char *usb_serial__name(void) { return ""; }

bruce_result_t usb_serial__configure(const bruce_usb_serial_config_t *config) {
    (void)config;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb_serial__set_lines(bool dtr, bool rts) {
    (void)dtr;
    (void)rts;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb_serial__read(void *buffer, size_t capacity, uint32_t timeout_ms, size_t *out_size) {
    (void)buffer;
    (void)capacity;
    (void)timeout_ms;
    if (out_size != NULL) *out_size = 0;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb_serial__write(const void *data, size_t size) {
    (void)data;
    (void)size;
    return BRUCE_ERR_UNSUPPORTED;
}

void usb_serial__close(void) {}

bool usb_serial__holds_host(void) { return false; }

void usb_serial__host_stopping(void) {}

#endif
