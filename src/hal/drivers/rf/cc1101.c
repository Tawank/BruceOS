#include "cc1101.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "hal/hal_rmt.h"
#include "hal/hal_rf.h"
#include "hal/hal_spi.h"

/* Registers and strobes as RadioLib's CC1101 driver does them; the OOK
 * receive setup, calibration and capture as the original Bruce firmware
 * (Arduino, ELECHOUSE_CC1101 + its rf_utils.cpp and rf_decoder.cpp). */
#define CC1101_READ 0x80
#define CC1101_BURST 0x40 /* Also selects a status register on read. */
#define CC1101_SRES 0x30
#define CC1101_SCAL 0x33
#define CC1101_SRX 0x34
#define CC1101_STX 0x35
#define CC1101_SIDLE 0x36
#define CC1101_SPWD 0x39
#define CC1101_IOCFG2 0x00
#define CC1101_IOCFG0 0x02
#define CC1101_FIFOTHR 0x03
#define CC1101_PKTCTRL1 0x07
#define CC1101_PKTCTRL0 0x08
#define CC1101_FSCTRL1 0x0B
#define CC1101_FSCTRL0 0x0C
#define CC1101_FREQ2 0x0D
#define CC1101_MDMCFG4 0x10
#define CC1101_MDMCFG3 0x11
#define CC1101_MDMCFG2 0x12
#define CC1101_MDMCFG1 0x13
#define CC1101_MDMCFG0 0x14
#define CC1101_DEVIATN 0x15
#define CC1101_MCSM0 0x18
#define CC1101_FOCCFG 0x19
#define CC1101_BSCFG 0x1A
#define CC1101_AGCCTRL2 0x1B
#define CC1101_AGCCTRL1 0x1C
#define CC1101_AGCCTRL0 0x1D
#define CC1101_FREND1 0x21
#define CC1101_FREND0 0x22
#define CC1101_FSCAL3 0x23
#define CC1101_FSCAL2 0x24
#define CC1101_FSCAL1 0x25
#define CC1101_FSCAL0 0x26
#define CC1101_FSTEST 0x29
#define CC1101_TEST2 0x2C
#define CC1101_TEST1 0x2D
#define CC1101_TEST0 0x2E
#define CC1101_PATABLE 0x3E
#define CC1101_VERSION 0x31
#define CC1101_RSSI 0x34
#define CC1101_MARCSTATE 0x35
#define CC1101_GDO_HIGH_Z 0x2E
#define CC1101_GDO_ASYNC_DATA 0x0D /* Receive: the demodulated data, as it comes. */
#define CC1101_MARC_IDLE 0x01
#define CC1101_MARC_RX 0x0D
#define CC1101_MARC_TX 0x13
#define CC1101_RSSI_OFFSET 74
#define CC1101_CRYSTAL_KHZ 26000u
#define CC1101_SPI_HZ 4000000
#define CC1101_RSSI_SETTLE_US 1000
#define CC1101_RSSI_SAMPLES 2
#define CC1101_RMT_HZ 1000000      /* RMT timing in us, both ways. */
#define CC1101_RMT_MAX_TICKS 32767 /* One RMT half-symbol; longer pulses take several. */
#define CC1101_RX_SYMBOLS 256      /* Per received frame: 512 edges. */
#define CC1101_RX_GLITCH_NS 3000   /* Bruce's: shorter edges are dropped by the RMT. */
#define CC1101_BAND_SETTLE_MS 10   /* Bruce's wait after the antenna switch moves. */
#define CC1101_NO_DBM (-128)

typedef struct {
    spi_device_handle_t spi;
    int cs;
    int gdo0;      /* Async data: demodulated out in receive, OOK in in transmit; -1 when not wired. */
    bool bus_held; /* cc1101__hold_bus(): transfers needn't take the bus each. */
    uint8_t version;
    int band;        /* The switch's band; -1 before it is set. */
    uint32_t rx_khz; /* Receiving there; 0 when not. */
    /* receive: RMT records GDO0's edges, a frame per quiet gap. */
    rmt_channel_handle_t rx;
    QueueHandle_t rx_done;
    rmt_symbol_word_t *rx_symbols;
    bool rx_armed;
    bool rx_stale; /* Tuned since it was armed: what it holds may be from another frequency. */
    int rx_peak_dbm;
    bool agc_sweep; /* The AGC is cc1101__agc_sweep's, not the receive one. */
} cc1101_t;

/* Async OOK, as Bruce sets it up for receiving on one frequency: what
 * ELECHOUSE_cc1101.Init() writes, then setModulation(2) (OOK),
 * setPktFormat(3) (async serial) and cc1101ApplyFixedFreqOokPreset(rx):
 * a 270 kHz filter and gain kept low enough that GDO0 stays quiet on noise.
 * PATABLE[0] is off and [1] on (FREND0 0x11) when sending. */
static const uint8_t cc1101__ook_setup[][2] = {
    {CC1101_FSCTRL1,  0x06},
    {CC1101_FIFOTHR,  0x07},
    {CC1101_PKTCTRL1, 0x04},
    {CC1101_PKTCTRL0, 0x32},
    {CC1101_MDMCFG4,  0x67},
    {CC1101_MDMCFG3,  0x32},
    {CC1101_MDMCFG2,  0x30},
    {CC1101_MDMCFG1,  0x00},
    {CC1101_MDMCFG0,  0x00},
    {CC1101_DEVIATN,  0x47},
    {CC1101_MCSM0,    0x18},
    {CC1101_FOCCFG,   0x18},
    {CC1101_BSCFG,    0x1C},
    {CC1101_AGCCTRL2, 0xC7},
    {CC1101_AGCCTRL1, 0x01},
    {CC1101_AGCCTRL0, 0x40},
    {CC1101_FREND1,   0xB6},
    {CC1101_FREND0,   0x11},
    {CC1101_FSCAL3,   0xE9},
    {CC1101_FSCAL2,   0x2A},
    {CC1101_FSCAL1,   0x00},
    {CC1101_FSCAL0,   0x1F},
    {CC1101_FSTEST,   0x59},
    {CC1101_TEST2,    0x81},
    {CC1101_TEST1,    0x35},
    {CC1101_TEST0,    0x09},
};

/* Per band, as Bruce calibrates: FSCTRL0 (the frequency offset) runs from
 * `fsctrl0_min` to `fsctrl0_max` across it, the VCO is high from `high_vco_khz`,
 * and PATABLE's "on" is ELECHOUSE's +12 dBm (setPA(12)). */
typedef struct {
    uint32_t min_khz, max_khz;
    uint8_t fsctrl0_min, fsctrl0_max;
    uint32_t high_vco_khz;
    uint8_t pa_on;
} cc1101_calibration_t;

static const cc1101_calibration_t cc1101__calibrations[] = {
    {280000, 348000, 24, 28, 322880, 0xC2},
    {387000, 464000, 31, 38, 430500, 0xC0},
    {779000, 899999, 65, 76, 861000, 0xCD},
    {900000, 928000, 77, 79, 900000, 0xCC},
};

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
    if (chip->band >= 0) vTaskDelay(pdMS_TO_TICKS(CC1101_BAND_SETTLE_MS));
    chip->band = band;
}

/* The driver holds the bus around its own chip select. */
static bool cc1101__transfer(const cc1101_t *chip, const uint8_t *tx, uint8_t *rx, size_t len) {
    bool take = !chip->bus_held;
    if (take && spi_device_acquire_bus(chip->spi, portMAX_DELAY) != ESP_OK) return false;
    gpio_set_level((gpio_num_t)chip->cs, 0);
    spi_transaction_t t = {.length = len * 8, .tx_buffer = tx, .rx_buffer = rx};
    bool ok = spi_device_polling_transmit(chip->spi, &t) == ESP_OK;
    gpio_set_level((gpio_num_t)chip->cs, 1);
    if (take) spi_device_release_bus(chip->spi);
    return ok;
}

/* For a short run of transfers: one wait for a bus shared with a display,
 * instead of one per transfer, each of which could queue behind a frame. */
static bool cc1101__hold_bus(cc1101_t *chip) {
    chip->bus_held = spi_device_acquire_bus(chip->spi, portMAX_DELAY) == ESP_OK;
    return chip->bus_held;
}

static void cc1101__release_bus(cc1101_t *chip) {
    if (!chip->bus_held) return;
    chip->bus_held = false;
    spi_device_release_bus(chip->spi);
}

static bool cc1101__strobe(const cc1101_t *chip, uint8_t strobe) {
    return cc1101__transfer(chip, &strobe, NULL, 1);
}

static bool cc1101__write(const cc1101_t *chip, uint8_t reg, uint8_t value) {
    uint8_t tx[] = {reg, value};
    return cc1101__transfer(chip, tx, NULL, sizeof(tx));
}

static bool cc1101__read(const cc1101_t *chip, uint8_t reg, uint8_t *out) {
    uint8_t tx[2] = {reg | CC1101_READ, 0}, rx[2] = {0};
    if (!cc1101__transfer(chip, tx, rx, sizeof(tx))) return false;
    *out = rx[1];
    return true;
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
    chip->band = -1;
    bool ok =
        cc1101__strobe(chip, CC1101_SIDLE) && cc1101__wait_state(chip, CC1101_MARC_IDLE) &&
        cc1101__write(chip, CC1101_IOCFG0, chip->gdo0 >= 0 ? CC1101_GDO_ASYNC_DATA : CC1101_GDO_HIGH_Z) &&
        cc1101__write(chip, CC1101_IOCFG2, CC1101_GDO_HIGH_Z);
    for (size_t i = 0; ok && i < sizeof(cc1101__ook_setup) / sizeof(cc1101__ook_setup[0]); ++i) {
        ok = cc1101__write(chip, cc1101__ook_setup[i][0], cc1101__ook_setup[i][1]);
    }
    chip->agc_sweep = false;
    if (!ok) {
        (void)hal_device_power(device, false);
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

static void cc1101__rx_end(cc1101_t *chip);

static void cc1101__stop(const hal_device_t *device) {
    cc1101_t *chip = device->state->data;
    cc1101__rx_end(chip);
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

static const cc1101_calibration_t *cc1101__calibration(uint32_t frequency_khz) {
    for (size_t i = 0; i < sizeof(cc1101__calibrations) / sizeof(cc1101__calibrations[0]); ++i) {
        const cc1101_calibration_t *band = &cc1101__calibrations[i];
        if (frequency_khz >= band->min_khz && frequency_khz <= band->max_khz) return band;
    }
    return NULL;
}

/* The band's frequency offset and VCO selection. `precise`: and Bruce's
 * cc1101ApplyPreciseCalibration() for receiving or sending on one frequency,
 * a calibration with the high VCO forced on if it missed and the band's
 * output power. Without it (a sweep, as Bruce's fast_scan), the chip's own
 * calibration on entering receive (MCSM0) is enough. */
static bool cc1101__calibrate(
    const cc1101_t *chip, const cc1101_calibration_t *band, uint32_t frequency_khz, bool precise
) {
    uint32_t span = band->max_khz - band->min_khz;
    uint32_t step = band->fsctrl0_max - band->fsctrl0_min;
    uint8_t fsctrl0 =
        (uint8_t)(band->fsctrl0_min + ((frequency_khz - band->min_khz) * step + span / 2) / span);
    bool high_vco = frequency_khz >= band->high_vco_khz;
    uint8_t power[] = {CC1101_PATABLE | CC1101_BURST, 0x00, band->pa_on};
    bool ok = cc1101__write(chip, CC1101_FSCTRL0, fsctrl0) &&
              cc1101__write(chip, CC1101_TEST0, high_vco ? 0x09 : 0x0B);
    if (!precise) return ok;
    ok = ok && cc1101__transfer(chip, power, NULL, sizeof(power)) && cc1101__strobe(chip, CC1101_SCAL) &&
         cc1101__wait_state(chip, CC1101_MARC_IDLE);
    uint8_t fscal2 = 0;
    if (ok && high_vco && cc1101__read(chip, CC1101_FSCAL2, &fscal2) && fscal2 < 0x20) {
        ok = cc1101__write(chip, CC1101_FSCAL2, (uint8_t)(fscal2 + 0x20)) &&
             cc1101__strobe(chip, CC1101_SCAL) && cc1101__wait_state(chip, CC1101_MARC_IDLE);
    }
    return ok;
}

/* Idle, on `frequency_khz` and its band, calibrated (see cc1101__calibrate). */
static bool
cc1101__set_frequency(const hal_device_t *device, cc1101_t *chip, uint32_t frequency_khz, bool precise) {
    chip->rx_khz = 0;
    chip->rx_stale = true;
    cc1101__select_band(device, chip, frequency_khz);
    uint32_t frf = (uint32_t)(((uint64_t)frequency_khz << 16) / CC1101_CRYSTAL_KHZ);
    uint8_t frequency[] = {
        CC1101_FREQ2 | CC1101_BURST, (uint8_t)(frf >> 16), (uint8_t)(frf >> 8), (uint8_t)frf
    };
    const cc1101_calibration_t *band = cc1101__calibration(frequency_khz);
    return cc1101__strobe(chip, CC1101_SIDLE) && cc1101__wait_state(chip, CC1101_MARC_IDLE) &&
           cc1101__transfer(chip, frequency, NULL, sizeof(frequency)) &&
           (band == NULL || cc1101__calibrate(chip, band, frequency_khz, precise));
}

/* AGCCTRL2..0. Receiving keeps Bruce's (above): its capped gain suits OOK
 * decoding. The capped gain also raises the lowest level RSSI can report
 * to around -72 dBm, so the sweep lets every gain step be used, as Flipper
 * Zero's OOK presets do, and reads the quiet bands down near -90. */
static const uint8_t cc1101__agc_receive[] = {CC1101_AGCCTRL2 | CC1101_BURST, 0xC7, 0x01, 0x40};
static const uint8_t cc1101__agc_sweep[] = {CC1101_AGCCTRL2 | CC1101_BURST, 0x07, 0x00, 0x91};

/* While idle, before going into receive. */
static bool cc1101__set_agc(cc1101_t *chip, bool sweep) {
    if (chip->agc_sweep == sweep) return true;
    const uint8_t *agc = sweep ? cc1101__agc_sweep : cc1101__agc_receive;
    if (!cc1101__transfer(chip, agc, NULL, sizeof(cc1101__agc_receive))) return false;
    chip->agc_sweep = sweep;
    return true;
}

/* `precise` tunes to receive signals, else to read a sweep's RSSI. */
static bool cc1101__tune(const hal_device_t *device, cc1101_t *chip, uint32_t frequency_khz, bool precise) {
    bool ok = cc1101__set_frequency(device, chip, frequency_khz, precise) &&
              cc1101__set_agc(chip, !precise) && cc1101__strobe(chip, CC1101_SRX) &&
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

/* A sweep's reading: the bus held for the whole of it (a couple of ms); the
 * antenna switch settles first, without it. */
static bruce_result_t cc1101__rssi(const hal_device_t *device, uint32_t frequency_khz, int16_t *out_dbm) {
    cc1101_t *chip = device->state->data;
    cc1101__select_band(device, chip, frequency_khz);
    if (!cc1101__hold_bus(chip)) return BRUCE_ERR_IO;
    bool ok = cc1101__tune(device, chip, frequency_khz, false);
    int best = -200;
    for (int i = 0; ok && i < CC1101_RSSI_SAMPLES; ++i) {
        int dbm = 0;
        ok = cc1101__read_rssi(chip, &dbm);
        if (dbm > best) best = dbm;
        esp_rom_delay_us(250);
    }
    cc1101__release_bus(chip);
    if (!ok) return BRUCE_ERR_IO;
    *out_dbm = (int16_t)best;
    return BRUCE_OK;
}

static bruce_result_t cc1101__capture(
    const hal_device_t *device, uint32_t frequency_khz, uint32_t period_us, int8_t *out_dbm, size_t count
) {
    cc1101_t *chip = device->state->data;
    if (chip->rx_khz != frequency_khz && !cc1101__tune(device, chip, frequency_khz, true))
        return BRUCE_ERR_IO;
    int64_t start = esp_timer_get_time();
    for (size_t filled = 0; filled < count;) {
        size_t due = (size_t)((esp_timer_get_time() - start) / (int64_t)period_us);
        if (due < filled) continue;
        int dbm = 0;
        if (!cc1101__read_rssi(chip, &dbm)) return BRUCE_ERR_IO;
        /* Into the slot for when it was read. Slots missed while held up
         * (another task ran) keep the reading before, as a sample-and-hold. */
        size_t upto = due < count ? due : count - 1;
        int8_t held = filled > 0 ? out_dbm[filled - 1] : (int8_t)(dbm < -127 ? -127 : dbm);
        while (filled < upto) out_dbm[filled++] = held;
        out_dbm[filled++] = (int8_t)(dbm < -127 ? -127 : dbm);
    }
    return BRUCE_OK;
}

/* The RMT receiver's ISR: a frame ended (quiet for HAL_RF_FRAME_GAP_US, or the buffer is full). */
static IRAM_ATTR bool
cc1101__rx_done(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *event, void *context) {
    (void)channel;
    BaseType_t woken = pdFALSE;
    xQueueOverwriteFromISR((QueueHandle_t)context, event, &woken);
    return woken == pdTRUE;
}

static void cc1101__rx_end(cc1101_t *chip) {
    if (chip->rx != NULL) {
        (void)rmt_disable(chip->rx);
        (void)rmt_del_channel(chip->rx);
        chip->rx = NULL;
    }
    if (chip->rx_done != NULL) {
        vQueueDelete(chip->rx_done);
        chip->rx_done = NULL;
    }
    heap_caps_free(chip->rx_symbols);
    chip->rx_symbols = NULL;
    chip->rx_armed = false;
}

/* An RMT receiver on GDO0 at 1 us, as Bruce's setup_rf_rx(). */
static bruce_result_t cc1101__rx_begin(cc1101_t *chip) {
    if (chip->rx != NULL) return BRUCE_OK;
    chip->rx_symbols = heap_caps_malloc(
        CC1101_RX_SYMBOLS * sizeof(rmt_symbol_word_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
    );
    chip->rx_done = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    rmt_rx_channel_config_t config = {
        .gpio_num = chip->gdo0,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = CC1101_RMT_HZ,
        .mem_block_symbols = 64,
    };
    rmt_rx_event_callbacks_t callbacks = {.on_recv_done = cc1101__rx_done};
    bool ok = chip->rx_symbols != NULL && chip->rx_done != NULL &&
              hal_rmt_new_rx_channel(&config, &chip->rx) == ESP_OK &&
              rmt_rx_register_event_callbacks(chip->rx, &callbacks, chip->rx_done) == ESP_OK &&
              rmt_enable(chip->rx) == ESP_OK;
    if (!ok) {
        cc1101__rx_end(chip);
        return BRUCE_ERR_IO;
    }
    chip->rx_armed = false;
    chip->rx_stale = true;
    return BRUCE_OK;
}

/* Waits for the next frame; 30 ms quiet ends one, as in Bruce's RfRxSession::arm(). */
static bool cc1101__rx_arm(cc1101_t *chip) {
    rmt_receive_config_t config = {
        .signal_range_min_ns = CC1101_RX_GLITCH_NS,
        .signal_range_max_ns = HAL_RF_FRAME_GAP_US * 1000u,
    };
    chip->rx_armed =
        rmt_receive(chip->rx, chip->rx_symbols, CC1101_RX_SYMBOLS * sizeof(rmt_symbol_word_t), &config) ==
        ESP_OK;
    return chip->rx_armed;
}

/* Drops a frame begun on another frequency (or before a transmit). */
static void cc1101__rx_restart(cc1101_t *chip) {
    (void)rmt_disable(chip->rx);
    xQueueReset(chip->rx_done);
    (void)rmt_enable(chip->rx);
    chip->rx_armed = false;
    chip->rx_stale = false;
    chip->rx_peak_dbm = CC1101_NO_DBM;
}

/* RMT symbols as pulses, on positive; same-level neighbours merged. */
static size_t cc1101__pulses(const rmt_symbol_word_t *symbols, size_t count, int32_t *out, size_t max) {
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t halves[2][2] = {
            {symbols[i].duration0, symbols[i].level0},
            {symbols[i].duration1, symbols[i].level1}
        };
        for (size_t h = 0; h < 2; ++h) {
            if (halves[h][0] == 0) return n; /* The end marker. */
            int32_t us = halves[h][1] != 0 ? (int32_t)halves[h][0] : -(int32_t)halves[h][0];
            if (n > 0 && (out[n - 1] > 0) == (us > 0)) out[n - 1] += us;
            else if (n < max) out[n++] = us;
            else return n;
        }
    }
    return n;
}

/* RMT times GDO0, so a busy SPI bus (a display sharing it) can't disturb
 * the pulses; the signal strength is read over SPI meanwhile, only to show. */
static bruce_result_t cc1101__receive(
    const hal_device_t *device, uint32_t frequency_khz, uint32_t wait_ms, int32_t *out_pulses, size_t max,
    size_t *out_count, int8_t *out_peak_dbm
) {
    cc1101_t *chip = device->state->data;
    *out_count = 0;
    if (chip->gdo0 < 0) return BRUCE_ERR_UNSUPPORTED;
    if (chip->rx_khz != frequency_khz && !cc1101__tune(device, chip, frequency_khz, true))
        return BRUCE_ERR_IO;
    bruce_result_t result = cc1101__rx_begin(chip);
    if (result != BRUCE_OK) return result;
    if (chip->rx_stale) cc1101__rx_restart(chip);
    if (!chip->rx_armed && !cc1101__rx_arm(chip)) return BRUCE_ERR_IO;

    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    rmt_rx_done_event_data_t event;
    while (xQueueReceive(chip->rx_done, &event, 1) != pdTRUE) {
        int dbm = 0;
        if (cc1101__read_rssi(chip, &dbm) && dbm > chip->rx_peak_dbm) chip->rx_peak_dbm = dbm;
        if (esp_timer_get_time() >= deadline) return BRUCE_ERR_TIMEOUT;
    }
    chip->rx_armed = false;
    *out_count = cc1101__pulses(event.received_symbols, event.num_symbols, out_pulses, max);
    *out_peak_dbm = (int8_t)(chip->rx_peak_dbm < -127 ? -127 : chip->rx_peak_dbm);
    chip->rx_peak_dbm = CC1101_NO_DBM;
    (void)cc1101__rx_arm(chip); /* On to the next frame while the caller has this one. */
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
    esp_err_t error = hal_rmt_new_tx_channel(&channel_config, &channel);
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
    /* The receiver lets go of the pin, and the chip too: GDO0 becomes its input. */
    cc1101__rx_end(chip);
    bool ok = cc1101__set_frequency(device, chip, frequency_khz, true) &&
              cc1101__write(chip, CC1101_FIFOTHR, 0x47) && /* Bruce's transmit preset. */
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
                cc1101__write(chip, CC1101_FIFOTHR, 0x07) &&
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
    .bands = cc1101__get_bands,
    .rssi = cc1101__rssi,
    .capture = cc1101__capture,
    .receive = cc1101__receive,
    .transmit = cc1101__transmit,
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
