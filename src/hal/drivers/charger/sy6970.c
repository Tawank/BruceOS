#include "sy6970.h"

#include <stdio.h>

#include "hal/hal_charger.h"
#include "hal/hal_i2c.h"

/* Registers from Silergy's AN_SY6970 (Rev 0.1); TI's BQ25896 datasheet
 * (SLUSBX4) has the same map. */
#define SY6970_REG_ADC 0x02    /* Bit 7 CONV_START: one measurement, done within 1 s. */
#define SY6970_REG_CONTROL 0x03 /* Bit 6 WD_RST, bit 5 OTG_CONFIG (boost, with the OTG pin high). */
#define SY6970_REG_BATFET 0x09  /* Bit 5 BATFET_DIS, bit 3 BATFET_DLY. */
#define SY6970_REG_STATUS 0x0B /* 7:5 BUS_STAT, 4:3 CHRG_STAT, 2 PG_STAT. */
#define SY6970_REG_VBUS 0x11   /* 7 VBUS_GD (attached), 6:0 BUSV: 2.6 V + 100 mV steps. */
#define SY6970_REG_ICHG 0x12   /* 6:0 ICHGR: 50 mA steps. */
#define SY6970_REG_PART 0x14   /* 5:3 PN: 001 SY6970, 000 BQ25896. */
#define SY6970_CONV_START 0x80
#define SY6970_WD_RST 0x40
#define SY6970_OTG_CONFIG 0x20
#define SY6970_BATFET_DIS 0x20
#define SY6970_BATFET_DLY 0x08
#define SY6970_VBUS_GD 0x80
#define SY6970_BUS_OTG 7
#define SY6970_SPEED_HZ 400000
#define SY6970_TIMEOUT_MS 100

typedef struct {
    uint8_t part;                        /* PN in REG14. */
    const bruce_power_input_t *inputs; /* By VBUS_STAT. */
    /* VBUS_STAT keeps the last input's type once it is unplugged, so VBUS_GD
     * says whether anything is there (as LilyGO's XPowersLib isVbusIn()). */
    bool stale_bus_stat;
    /* The chip keeps its registers while the battery is in, so boost may
     * still be on from earlier firmware: off at start, as LilyGO's
     * ppm_configure_charge_path() does, until USB host wants it. Boosting,
     * it neither charges nor sees a plug. */
    bool otg_off_at_start;
} sy6970_variant_t;

typedef struct {
    i2c_master_dev_handle_t i2c;
    const bruce_power_input_t *inputs;
    bool stale_bus_stat;
    bool measuring; /* A measurement was started while something was plugged in. */
    bool otg;
    int32_t input_mv;
    int32_t charge_ma;
} sy6970_t;

static sy6970_t s_chip;

static bool sy6970__read(i2c_master_dev_handle_t i2c, uint8_t reg, uint8_t *out) {
    return i2c_master_transmit_receive(i2c, &reg, 1, out, 1, SY6970_TIMEOUT_MS) == ESP_OK;
}

static bool sy6970__write(i2c_master_dev_handle_t i2c, uint8_t reg, uint8_t value) {
    uint8_t data[2] = {reg, value};
    return i2c_master_transmit(i2c, data, sizeof(data), SY6970_TIMEOUT_MS) == ESP_OK;
}

static const sy6970_variant_t s_sy6970 = {
    .part = 1,
    .inputs = (const bruce_power_input_t[8]){
        BRUCE_POWER_INPUT_NONE,         BRUCE_POWER_INPUT_USB_HOST,     BRUCE_POWER_INPUT_USB_CHARGING_HOST,
        BRUCE_POWER_INPUT_USB_CHARGER,  BRUCE_POWER_INPUT_FAST_CHARGER, BRUCE_POWER_INPUT_ADAPTER,
        BRUCE_POWER_INPUT_ADAPTER,      BRUCE_POWER_INPUT_OTG,
    },
};

/* VBUS_STAT 011-110 are reserved on the BQ25896. */
static const sy6970_variant_t s_bq25896 = {
    .part = 0,
    .inputs = (const bruce_power_input_t[8]){
        BRUCE_POWER_INPUT_NONE,    BRUCE_POWER_INPUT_USB_HOST, BRUCE_POWER_INPUT_ADAPTER,
        BRUCE_POWER_INPUT_UNKNOWN, BRUCE_POWER_INPUT_UNKNOWN,  BRUCE_POWER_INPUT_UNKNOWN,
        BRUCE_POWER_INPUT_UNKNOWN, BRUCE_POWER_INPUT_OTG,
    },
    .stale_bus_stat = true,
    .otg_off_at_start = true,
};

/* Sets or clears bits of a register, keeping the rest. */
static bool sy6970__update(i2c_master_dev_handle_t i2c, uint8_t reg, uint8_t mask, uint8_t bits) {
    uint8_t value = 0;
    return sy6970__read(i2c, reg, &value) && sy6970__write(i2c, reg, (uint8_t)((value & ~mask) | bits));
}

static bruce_result_t sy6970__probe_variant(const hal_device_t *device, const sy6970_variant_t *variant) {
    i2c_master_dev_handle_t i2c = NULL;
    bruce_result_t result = hal_i2c_open(device, SY6970_SPEED_HZ, &i2c);
    if (result != BRUCE_OK) return result;
    uint8_t part = 0;
    if (!sy6970__read(i2c, SY6970_REG_PART, &part) || (part >> 3 & 0x07) != variant->part) return BRUCE_ERR_NOT_FOUND;
    if (variant->otg_off_at_start && !sy6970__update(i2c, SY6970_REG_CONTROL, SY6970_OTG_CONFIG, 0)) return BRUCE_ERR_IO;
    s_chip = (sy6970_t){
        .i2c = i2c, .inputs = variant->inputs, .stale_bus_stat = variant->stale_bus_stat, .input_mv = -1, .charge_ma = -1
    };
    device->state->data = &s_chip;
    return BRUCE_OK;
}

static bruce_result_t sy6970__probe(const hal_device_t *device) { return sy6970__probe_variant(device, &s_sy6970); }

static bruce_result_t bq25896__probe(const hal_device_t *device) { return sy6970__probe_variant(device, &s_bq25896); }

static const bruce_charge_state_t s_charges[4] = {
    BRUCE_CHARGE_NOT_CHARGING, BRUCE_CHARGE_PRECHARGE, BRUCE_CHARGE_CHARGING, BRUCE_CHARGE_FULL,
};


/* With something plugged in, `measure` takes in the last measurement and
 * starts the next (within 1 s); nothing is written while on battery. */
static bruce_result_t sy6970__read_power(const hal_device_t *device, bool measure, bruce_device_power_t *out) {
    sy6970_t *chip = device->state->data;
    uint8_t status = 0;
    if (!sy6970__read(chip->i2c, SY6970_REG_STATUS, &status)) return BRUCE_ERR_IO;
    uint8_t bus = status >> 5 & 0x07;
    out->input = chip->inputs[bus];
    uint8_t attached = 0;
    if (chip->stale_bus_stat && bus != SY6970_BUS_OTG && out->input != BRUCE_POWER_INPUT_NONE) {
        if (!sy6970__read(chip->i2c, SY6970_REG_VBUS, &attached)) return BRUCE_ERR_IO;
        if ((attached & SY6970_VBUS_GD) == 0) out->input = BRUCE_POWER_INPUT_NONE;
    }
    out->charge = s_charges[status >> 3 & 0x03];
    out->power_good = (status & 0x04) != 0;
    if (out->input == BRUCE_POWER_INPUT_NONE) {
        chip->measuring = false;
        chip->input_mv = chip->charge_ma = -1;
    } else if (measure) {
        uint8_t vbus = 0, ichg = 0, adc = 0;
        if (chip->measuring && sy6970__read(chip->i2c, SY6970_REG_VBUS, &vbus) &&
            sy6970__read(chip->i2c, SY6970_REG_ICHG, &ichg)) {
            chip->input_mv = 2600 + (vbus & 0x7F) * 100;
            chip->charge_ma = (ichg & 0x7F) * 50;
        }
        chip->measuring = sy6970__read(chip->i2c, SY6970_REG_ADC, &adc) &&
                          sy6970__write(chip->i2c, SY6970_REG_ADC, adc | SY6970_CONV_START);
    }
    out->input_mv = chip->input_mv;
    out->charge_ma = chip->charge_ma;
    /* Writing made the chip the host's: its I2C watchdog (40 s) would put
     * the defaults back, boost off, unless reset. A hung Bruce lets it. */
    if (chip->otg) (void)sy6970__update(chip->i2c, SY6970_REG_CONTROL, SY6970_WD_RST, SY6970_WD_RST);
    return BRUCE_OK;
}

/* The board ties the OTG pin high (LilyGO T-Deck MAX, T-Embed CC1101), so OTG_CONFIG alone
 * switches the boost. The chip drops it itself on a fault (overload, a
 * low battery, overheating) or above 6 V on the port. */
static bruce_result_t sy6970__set_otg(const hal_device_t *device, bool on) {
    sy6970_t *chip = device->state->data;
    if (!sy6970__update(chip->i2c, SY6970_REG_CONTROL, SY6970_OTG_CONFIG | SY6970_WD_RST,
                        on ? SY6970_OTG_CONFIG | SY6970_WD_RST : SY6970_WD_RST)) {
        return BRUCE_ERR_IO;
    }
    chip->otg = on;
    return BRUCE_OK;
}

static void sy6970__describe(const hal_device_t *device, char *out, size_t size) {
    static const char *const inputs[] = {"unknown", "no input", "USB host", "USB charging host", "USB charger",
                                         "fast charger", "adapter", "OTG"};
    static const char *const charges[] = {"unknown", "not charging", "pre-charge", "charging", "full"};
    bruce_device_power_t power;
    if (sy6970__read_power(device, false, &power) != BRUCE_OK) {
        snprintf(out, size, "no answer");
        return;
    }
    snprintf(out, size, "%s%s, %s", inputs[power.input], power.power_good ? "" : " (not power good)",
             charges[power.charge]);
}

/* BATFET off at once (no 10-15 s delay): the battery is cut off. /QON low
 * for 1.25-2.25 s or plugging in BUS turns it back on (LilyGO's
 * PPM.shutdown(); on the T-Deck MAX /QON is the side button, KEY1). */
static bruce_result_t sy6970__ship_mode(const hal_device_t *device) {
    sy6970_t *chip = device->state->data;
    return sy6970__update(chip->i2c, SY6970_REG_BATFET, SY6970_BATFET_DIS | SY6970_BATFET_DLY, SY6970_BATFET_DIS)
               ? BRUCE_OK
               : BRUCE_ERR_IO;
}

static const hal_charger_api_t sy6970__api = {
    .read = sy6970__read_power, .set_otg = sy6970__set_otg, .ship_mode = sy6970__ship_mode
};

const hal_driver_t sy6970_driver = {
    .name = "sy6970",
    .class_id = HAL_CLASS_CHARGER,
    .probe = sy6970__probe,
    .describe = sy6970__describe,
    .api = &sy6970__api,
};

const hal_driver_t bq25896_driver = {
    .name = "bq25896",
    .class_id = HAL_CLASS_CHARGER,
    .probe = bq25896__probe,
    .describe = sy6970__describe,
    .api = &sy6970__api,
};
