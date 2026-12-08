#include "cc1101.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "hal/hal_rf.h"
#include "hal/hal_spi.h"

/* Registers, strobes and the setup as RadioLib's CC1101 driver does it. */
#define CC1101_READ 0x80
#define CC1101_BURST 0x40 /* Also selects a status register on read. */
#define CC1101_SRES 0x30
#define CC1101_SRX 0x34
#define CC1101_STX 0x35
#define CC1101_SIDLE 0x36
#define CC1101_SPWD 0x39
#define CC1101_IOCFG2 0x00
#define CC1101_IOCFG0 0x02
#define CC1101_FIFOTHR 0x03
#define CC1101_PKTCTRL0 0x08
#define CC1101_FSCTRL1 0x0B
#define CC1101_FREQ2 0x0D
#define CC1101_MDMCFG4 0x10
#define CC1101_MDMCFG3 0x11
#define CC1101_MDMCFG2 0x12
#define CC1101_MCSM0 0x18
#define CC1101_FOCCFG 0x19
#define CC1101_AGCCTRL2 0x1B
#define CC1101_AGCCTRL1 0x1C
#define CC1101_AGCCTRL0 0x1D
#define CC1101_WORCTRL 0x20
#define CC1101_FREND1 0x21
#define CC1101_FREND0 0x22
#define CC1101_PATABLE 0x3E
#define CC1101_VERSION 0x31
#define CC1101_RSSI 0x34
#define CC1101_MARCSTATE 0x35
#define CC1101_GDO_HIGH_Z 0x2E
#define CC1101_GDO_ASYNC_DATA 0x0D /* Receive: the demodulated data, as it comes. */
/* Calibrates on every move from idle to receive, power-on timeout as reset (0x04). */
#define CC1101_MCSM0_AUTOCAL 0x14
#define CC1101_MARC_IDLE 0x01
#define CC1101_MARC_RX 0x0D
#define CC1101_MARC_TX 0x13
#define CC1101_RSSI_OFFSET 74
#define CC1101_CRYSTAL_KHZ 26000u
#define CC1101_SPI_HZ 4000000
#define CC1101_RSSI_SETTLE_US 1000
#define CC1101_RSSI_SAMPLES 4
#define CC1101_RMT_HZ 1000000      /* Transmit timing in us. */
#define CC1101_RMT_MAX_TICKS 32767 /* One RMT half-symbol; longer pulses take several. */
#define CC1101_NO_FLOOR INT32_MIN

typedef struct {
    spi_device_handle_t spi;
    int cs;
    int gdo0; /* Async data: demodulated out in receive, OOK in in transmit; -1 when not wired. */
    uint8_t version;
    int band;        /* The switch's band; -1 before it is set. */
    uint32_t rx_khz; /* Receiving there; 0 when not. */
    int32_t off_x16; /* Average reading while GDO0 says off, 1/16 dB; CC1101_NO_FLOOR before one. */
} cc1101_t;

/* Async OOK in both directions: a 650 kHz receive filter (cheap remotes
 * drift), no packet handling, PATABLE[0] for off and [1] for on. Flipper's
 * and ELECHOUSE's "AM650" setup. */
static const uint8_t cc1101__ook_setup[][2] = {
    {CC1101_FIFOTHR,  0x07},
    {CC1101_PKTCTRL0, 0x32},
    {CC1101_FSCTRL1,  0x06},
    {CC1101_MDMCFG4,  0x17},
    {CC1101_MDMCFG3,  0x32},
    {CC1101_MDMCFG2,  0x30},
    {CC1101_FOCCFG,   0x18},
    {CC1101_AGCCTRL2, 0x07},
    {CC1101_AGCCTRL1, 0x00},
    {CC1101_AGCCTRL0, 0x91},
    {CC1101_WORCTRL,  0xFB},
    {CC1101_FREND1,   0xB6},
    {CC1101_FREND0,   0x11},
};
/* Off, and on at about +10 dBm. */
static const uint8_t cc1101__ook_power[] = {CC1101_PATABLE | CC1101_BURST, 0x00, 0xC0};

static const hal_rf_band_t cc1101__bands[CC1101_BAND_COUNT] = {
    [CC1101_BAND_315] = {300000, 348000},
    [CC1101_BAND_433] = {387000, 464000},
    [CC1101_BAND_868] = {779000, 928000},
};

/* Sets the board's band switch, if it has one, for `frequency_khz`. */
static void cc1101__select_band(const hal_device_t *device, cc1101_t *chip, uint32_t frequency_khz) {
    const cc1101_config_t *config = device->config;
    if (config == NULL) return;
    int band = frequency_khz < 368000   ? CC1101_BAND_315
               : frequency_khz < 620000 ? CC1101_BAND_433
                                        : CC1101_BAND_868;
    if (band == chip->band) return;
    uint8_t select = config->band_select[band];
    (void)hal_pin_set(hal_device_pin(device, "band0"), (select & 1) != 0);
    (void)hal_pin_set(hal_device_pin(device, "band1"), (select & 2) != 0);
    chip->band = band;
}

/* The driver holds the bus around its own chip select. */
static bool cc1101__transfer(const cc1101_t *chip, const uint8_t *tx, uint8_t *rx, size_t len) {
    if (spi_device_acquire_bus(chip->spi, portMAX_DELAY) != ESP_OK) return false;
    gpio_set_level((gpio_num_t)chip->cs, 0);
    spi_transaction_t t = {.length = len * 8, .tx_buffer = tx, .rx_buffer = rx};
    bool ok = spi_device_polling_transmit(chip->spi, &t) == ESP_OK;
    gpio_set_level((gpio_num_t)chip->cs, 1);
    spi_device_release_bus(chip->spi);
    return ok;
}

static bool cc1101__strobe(const cc1101_t *chip, uint8_t strobe) {
    return cc1101__transfer(chip, &strobe, NULL, 1);
}

static bool cc1101__write(const cc1101_t *chip, uint8_t reg, uint8_t value) {
    uint8_t tx[] = {reg, value};
    return cc1101__transfer(chip, tx, NULL, sizeof(tx));
}

/* Status registers can change while read (errata): read until two agree. */
static bool cc1101__status(const cc1101_t *chip, uint8_t reg, uint8_t *out) {
    uint8_t last = 0;
    for (int i = 0; i < 4; ++i) {
        uint8_t tx[2] = {reg | CC1101_READ | CC1101_BURST, 0}, rx[2] = {0};
        if (!cc1101__transfer(chip, tx, rx, sizeof(tx))) return false;
        if (i > 0 && rx[1] == last) break;
        last = rx[1];
    }
    *out = last;
    return true;
}

/* The manual power-on reset, as RadioLib does it: CS low, high, low, then SRES. */
static void cc1101__reset(const cc1101_t *chip) {
    if (spi_device_acquire_bus(chip->spi, portMAX_DELAY) == ESP_OK) {
        gpio_set_level((gpio_num_t)chip->cs, 0);
        esp_rom_delay_us(5);
        gpio_set_level((gpio_num_t)chip->cs, 1);
        esp_rom_delay_us(40);
        gpio_set_level((gpio_num_t)chip->cs, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level((gpio_num_t)chip->cs, 1);
        spi_device_release_bus(chip->spi);
    }
    (void)cc1101__strobe(chip, CC1101_SRES);
}

static bool cc1101__wait_state(const cc1101_t *chip, uint8_t state) {
    for (int i = 0; i < 100; ++i) {
        uint8_t marc = 0;
        if (!cc1101__status(chip, CC1101_MARCSTATE, &marc)) return false;
        if ((marc & 0x1F) == state) return true;
        esp_rom_delay_us(20);
    }
    return false;
}

static bruce_result_t cc1101__probe(const hal_device_t *device) {
    int cs = hal_pin_soc_gpio(hal_device_pin(device, "cs"));
    if (cs < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    cc1101_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    chip->cs = cs;
    chip->band = -1;
    chip->gdo0 = hal_pin_soc_gpio(hal_device_pin(device, "gdo0"));
    gpio_set_level((gpio_num_t)cs, 1);
    (void)gpio_set_direction((gpio_num_t)cs, GPIO_MODE_OUTPUT);
    /* Inputs until the chip drives them; GDO2 has no job yet. */
    const char *const gdo[] = {"gdo0", "gdo2"};
    for (size_t i = 0; i < sizeof(gdo) / sizeof(gdo[0]); ++i) {
        int gpio = hal_pin_soc_gpio(hal_device_pin(device, gdo[i]));
        if (gpio < 0) continue;
        (void)gpio_set_direction((gpio_num_t)gpio, GPIO_MODE_INPUT);
        (void)gpio_set_pull_mode((gpio_num_t)gpio, GPIO_FLOATING);
    }
    spi_device_interface_config_t config = {
        .clock_speed_hz = CC1101_SPI_HZ, .mode = 0, .spics_io_num = -1, .queue_size = 1
    };
    bruce_result_t result = hal_spi_open(device, &config, &chip->spi);
    if (result != BRUCE_OK) {
        free(chip);
        return result;
    }
    result = hal_device_power(device, true);
    if (result == BRUCE_OK) {
        cc1101__reset(chip);
        vTaskDelay(pdMS_TO_TICKS(10));
        /* RadioLib accepts 0x14 (current), 0x04 (legacy) and 0x17 (clones). */
        if (!cc1101__status(chip, CC1101_VERSION, &chip->version) ||
            (chip->version != 0x14 && chip->version != 0x04 && chip->version != 0x17)) {
            result = BRUCE_ERR_NOT_FOUND;
        }
        (void)cc1101__strobe(chip, CC1101_SPWD);
        (void)hal_device_power(device, false);
    }
    if (result != BRUCE_OK) {
        spi_bus_remove_device(chip->spi);
        free(chip);
        return result;
    }
    device->state->data = chip;
    return BRUCE_OK;
}

static bruce_result_t cc1101__start(const hal_device_t *device) {
    cc1101_t *chip = device->state->data;
    chip->rx_khz = 0;
    bruce_result_t result = hal_device_power(device, true);
    if (result != BRUCE_OK) return result;
    cc1101__reset(chip);
    vTaskDelay(pdMS_TO_TICKS(150)); /* RadioLib's wait for the chip after reset. */
    bool ok =
        cc1101__strobe(chip, CC1101_SIDLE) && cc1101__wait_state(chip, CC1101_MARC_IDLE) &&
        cc1101__write(chip, CC1101_MCSM0, CC1101_MCSM0_AUTOCAL) &&
        cc1101__write(chip, CC1101_IOCFG0, chip->gdo0 >= 0 ? CC1101_GDO_ASYNC_DATA : CC1101_GDO_HIGH_Z) &&
        cc1101__write(chip, CC1101_IOCFG2, CC1101_GDO_HIGH_Z) &&
        cc1101__transfer(chip, cc1101__ook_power, NULL, sizeof(cc1101__ook_power));
    for (size_t i = 0; ok && i < sizeof(cc1101__ook_setup) / sizeof(cc1101__ook_setup[0]); ++i) {
        ok = cc1101__write(chip, cc1101__ook_setup[i][0], cc1101__ook_setup[i][1]);
    }
    if (!ok) {
        (void)hal_device_power(device, false);
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

static void cc1101__stop(const hal_device_t *device) {
    cc1101_t *chip = device->state->data;
    chip->rx_khz = 0;
    (void)cc1101__strobe(chip, CC1101_SIDLE);
    (void)cc1101__strobe(chip, CC1101_SPWD);
    (void)hal_device_power(device, false);
}

static size_t cc1101__get_bands(const hal_device_t *device, const hal_rf_band_t **out_bands) {
    (void)device;
    *out_bands = cc1101__bands;
    return sizeof(cc1101__bands) / sizeof(cc1101__bands[0]);
}

/* Idle, on `frequency_khz` and its band. */
static bool cc1101__set_frequency(const hal_device_t *device, cc1101_t *chip, uint32_t frequency_khz) {
    chip->rx_khz = 0;
    chip->off_x16 = CC1101_NO_FLOOR;
    cc1101__select_band(device, chip, frequency_khz);
    uint32_t frf = (uint32_t)(((uint64_t)frequency_khz << 16) / CC1101_CRYSTAL_KHZ);
    uint8_t frequency[] = {
        CC1101_FREQ2 | CC1101_BURST, (uint8_t)(frf >> 16), (uint8_t)(frf >> 8), (uint8_t)frf
    };
    return cc1101__strobe(chip, CC1101_SIDLE) && cc1101__wait_state(chip, CC1101_MARC_IDLE) &&
           cc1101__transfer(chip, frequency, NULL, sizeof(frequency));
}

static bool cc1101__tune(const hal_device_t *device, cc1101_t *chip, uint32_t frequency_khz) {
    bool ok = cc1101__set_frequency(device, chip, frequency_khz) && cc1101__strobe(chip, CC1101_SRX) &&
              cc1101__wait_state(chip, CC1101_MARC_RX);
    if (ok) {
        esp_rom_delay_us(CC1101_RSSI_SETTLE_US);
        chip->rx_khz = frequency_khz;
    }
    return ok;
}

static bool cc1101__read_rssi(const cc1101_t *chip, int *out_dbm) {
    uint8_t raw = 0;
    if (!cc1101__status(chip, CC1101_RSSI, &raw)) return false;
    /* Two's complement in half dB, minus the offset (RadioLib's 74). */
    *out_dbm = (int)(int8_t)raw / 2 - CC1101_RSSI_OFFSET;
    return true;
}

static bruce_result_t cc1101__rssi(const hal_device_t *device, uint32_t frequency_khz, int16_t *out_dbm) {
    cc1101_t *chip = device->state->data;
    if (!cc1101__tune(device, chip, frequency_khz)) return BRUCE_ERR_IO;
    int best = -200;
    for (int i = 0; i < CC1101_RSSI_SAMPLES; ++i) {
        int dbm = 0;
        if (!cc1101__read_rssi(chip, &dbm)) return BRUCE_ERR_IO;
        if (dbm > best) best = dbm;
        esp_rom_delay_us(250);
    }
    *out_dbm = (int16_t)best;
    return BRUCE_OK;
}

/* While the demodulator says off, a reading no higher than the usual off
 * one: the signal strength falls slowly once a pulse ends, and that tail
 * would run into the gap after it. */
static int cc1101__off_reading(cc1101_t *chip, int dbm) {
    if (chip->off_x16 == CC1101_NO_FLOOR) chip->off_x16 = dbm * 16;
    else chip->off_x16 += (dbm * 16 - chip->off_x16) / 64;
    int floor = chip->off_x16 / 16;
    return dbm < floor ? dbm : floor;
}

static bruce_result_t cc1101__capture(
    const hal_device_t *device, uint32_t frequency_khz, uint32_t period_us, int8_t *out_dbm, size_t count
) {
    cc1101_t *chip = device->state->data;
    if (chip->rx_khz != frequency_khz && !cc1101__tune(device, chip, frequency_khz)) return BRUCE_ERR_IO;
    int64_t start = esp_timer_get_time();
    for (size_t filled = 0; filled < count;) {
        size_t due = (size_t)((esp_timer_get_time() - start) / (int64_t)period_us);
        if (due < filled) continue;
        /* GDO0 first: the reading then comes after the edge it agrees with. */
        bool on = chip->gdo0 < 0 || gpio_get_level((gpio_num_t)chip->gdo0) != 0;
        int dbm = 0;
        if (!cc1101__read_rssi(chip, &dbm)) return BRUCE_ERR_IO;
        if (!on) dbm = cc1101__off_reading(chip, dbm);
        /* Into the slot for when it was read. Slots missed while held up
         * (another task ran) keep the reading before, as a sample-and-hold. */
        size_t upto = due < count ? due : count - 1;
        int8_t held = filled > 0 ? out_dbm[filled - 1] : (int8_t)(dbm < -127 ? -127 : dbm);
        while (filled < upto) out_dbm[filled++] = held;
        out_dbm[filled++] = (int8_t)(dbm < -127 ? -127 : dbm);
    }
    return BRUCE_OK;
}

/* `pulses` as RMT symbols at 1 us, long ones in several pieces. */
static rmt_symbol_word_t *cc1101__symbols(const int32_t *pulses, size_t count, size_t *out_count) {
    size_t halves = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t us = (uint32_t)(pulses[i] < 0 ? -pulses[i] : pulses[i]);
        halves += (us + CC1101_RMT_MAX_TICKS - 1) / CC1101_RMT_MAX_TICKS;
    }
    size_t symbols = (halves + 1) / 2;
    rmt_symbol_word_t *out = heap_caps_calloc(symbols, sizeof(*out), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (out == NULL) return NULL;
    size_t half = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t us = (uint32_t)(pulses[i] < 0 ? -pulses[i] : pulses[i]);
        unsigned level = pulses[i] > 0;
        while (us > 0) {
            uint32_t ticks = us < CC1101_RMT_MAX_TICKS ? us : CC1101_RMT_MAX_TICKS;
            rmt_symbol_word_t *symbol = &out[half / 2];
            if (half % 2 == 0) {
                symbol->duration0 = ticks;
                symbol->level0 = level;
            } else {
                symbol->duration1 = ticks;
                symbol->level1 = level;
            }
            us -= ticks;
            half++;
        }
    }
    /* An odd count leaves the last duration1 at 0: the end marker. */
    *out_count = symbols;
    return out;
}

/* Plays `symbols` into GDO0 `repeat` times. */
static esp_err_t
cc1101__play(int gpio, const rmt_symbol_word_t *symbols, size_t count, uint8_t repeat, uint32_t total_us) {
    rmt_channel_handle_t channel = NULL;
    rmt_encoder_handle_t encoder = NULL;
    rmt_tx_channel_config_t channel_config = {
        .gpio_num = gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = CC1101_RMT_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 1,
    };
    esp_err_t error = rmt_new_tx_channel(&channel_config, &channel);
    rmt_copy_encoder_config_t encoder_config = {};
    if (error == ESP_OK) error = rmt_new_copy_encoder(&encoder_config, &encoder);
    if (error == ESP_OK) error = rmt_enable(channel);
    rmt_transmit_config_t transmit_config = {.loop_count = 0, .flags.eot_level = 0};
    int timeout_ms = (int)(total_us / 1000u) + 100;
    for (uint8_t i = 0; error == ESP_OK && i < repeat; ++i) {
        error = rmt_transmit(channel, encoder, symbols, count * sizeof(*symbols), &transmit_config);
        if (error == ESP_OK) error = rmt_tx_wait_all_done(channel, timeout_ms);
    }
    if (channel != NULL) {
        (void)rmt_disable(channel);
        (void)rmt_del_channel(channel);
    }
    if (encoder != NULL) (void)rmt_del_encoder(encoder);
    return error;
}

/* Async transmit: the CC1101 keys its carrier from GDO0, which RMT plays. */
static bruce_result_t cc1101__transmit(
    const hal_device_t *device, uint32_t frequency_khz, const int32_t *pulses, size_t count, uint8_t repeat
) {
    cc1101_t *chip = device->state->data;
    if (chip->gdo0 < 0) return BRUCE_ERR_UNSUPPORTED;
    uint64_t total_us = 0;
    for (size_t i = 0; i < count; ++i) {
        if (pulses[i] == 0) return BRUCE_ERR_INVALID_ARGUMENT;
        total_us += (uint32_t)(pulses[i] < 0 ? -pulses[i] : pulses[i]);
    }
    size_t symbol_count = 0;
    rmt_symbol_word_t *symbols = cc1101__symbols(pulses, count, &symbol_count);
    if (symbols == NULL) return BRUCE_ERR_NO_MEMORY;

    gpio_num_t gdo0 = (gpio_num_t)chip->gdo0;
    /* Off the pin first: GDO0 becomes the chip's input. */
    bool ok = cc1101__set_frequency(device, chip, frequency_khz) &&
              cc1101__write(chip, CC1101_IOCFG0, CC1101_GDO_HIGH_Z);
    if (ok) {
        gpio_set_level(gdo0, 0);
        (void)gpio_set_direction(gdo0, GPIO_MODE_OUTPUT);
        ok = cc1101__strobe(chip, CC1101_STX) && cc1101__wait_state(chip, CC1101_MARC_TX);
    }
    esp_err_t error =
        ok ? cc1101__play(chip->gdo0, symbols, symbol_count, repeat, (uint32_t)total_us) : ESP_FAIL;
    heap_caps_free(symbols);

    /* Back to receive's wiring; the next capture tunes again. */
    (void)gpio_reset_pin(gdo0);
    (void)gpio_set_direction(gdo0, GPIO_MODE_INPUT);
    (void)gpio_set_pull_mode(gdo0, GPIO_FLOATING);
    bool idle = cc1101__strobe(chip, CC1101_SIDLE) && cc1101__wait_state(chip, CC1101_MARC_IDLE) &&
                cc1101__write(chip, CC1101_IOCFG0, CC1101_GDO_ASYNC_DATA);
    chip->rx_khz = 0;
    if (!ok || !idle) return BRUCE_ERR_IO;
    return error == ESP_OK ? BRUCE_OK : error == ESP_ERR_TIMEOUT ? BRUCE_ERR_TIMEOUT : BRUCE_ERR_IO;
}

static void cc1101__describe(const hal_device_t *device, char *out, size_t size) {
    const cc1101_t *chip = device->state->data;
    snprintf(out, size, "version 0x%02X", chip->version);
}

static const hal_rf_api_t cc1101__api = {
    .bands = cc1101__get_bands, .rssi = cc1101__rssi, .capture = cc1101__capture, .transmit = cc1101__transmit
};

const hal_driver_t cc1101_driver = {
    .name = "cc1101",
    .class_id = HAL_CLASS_RF,
    .probe = cc1101__probe,
    .start = cc1101__start,
    .stop = cc1101__stop,
    .describe = cc1101__describe,
    .api = &cc1101__api,
};
