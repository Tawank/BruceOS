#include "icm20948.h"

#include <math.h>
#include <stdlib.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal_i2c.h"
#include "hal/hal_imu.h"

#define ICM20948_BANK_SELECT 0x7F
#define ICM20948_WHO_AM_I 0x00
#define ICM20948_CHIP_ID 0xEA
#define ICM20948_USER_CTRL 0x03
#define ICM20948_PWR_MGMT_1 0x06
#define ICM20948_PWR_MGMT_2 0x07
#define ICM20948_INT_PIN_CFG 0x0F
#define ICM20948_ACCEL_XOUT_H 0x2D
#define ICM20948_GYRO_CONFIG_1 0x01 /* Bank 2 */
#define ICM20948_ACCEL_CONFIG 0x14  /* Bank 2 */
#define ICM20948_AUTO_CLOCK 0x01
#define ICM20948_SLEEP 0x40
#define ICM20948_BYPASS 0x02
#define ICM20948_50HZ_FILTER 0x19 /* DLPF enabled, ±2 g / ±250 degrees per second */

#define AK09916_ADDRESS 0x0C
#define AK09916_WIA2 0x01
#define AK09916_CHIP_ID 0x09
#define AK09916_ST1 0x10
#define AK09916_CNTL2 0x31
#define AK09916_CONTINUOUS_50HZ 0x06
#define AK09916_DATA_READY 0x01
#define AK09916_OVERFLOW 0x08
#define ICM20948_MAG_MAX_AGE_US 500000

typedef struct {
    i2c_master_dev_handle_t imu;
    i2c_master_dev_handle_t mag;
    bool mag_running;
    bool have_up;
    int64_t last_sample_us;
    int64_t last_mag_us;
    float up[3];
    float gyro_yaw;
    float heading;
} icm20948_t;

static bool icm20948__read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *data, size_t size) {
    return i2c_master_transmit_receive(dev, &reg, 1, data, size, 30) == ESP_OK;
}

static bool icm20948__write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
    const uint8_t bytes[] = {reg, value};
    return i2c_master_transmit(dev, bytes, sizeof(bytes), 30) == ESP_OK;
}

static bool icm20948__is_chip(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t expected) {
    uint8_t id;
    return icm20948__read(dev, reg, &id, 1) && id == expected;
}

static bruce_result_t icm20948__probe(const hal_device_t *device) {
    icm20948_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    const hal_device_t mag = {.bus = device->bus, .address = AK09916_ADDRESS};
    bruce_result_t result = hal_i2c_open(device, 400000, &chip->imu);
    if (result == BRUCE_OK && (!icm20948__write(chip->imu, ICM20948_BANK_SELECT, 0) ||
                               !icm20948__is_chip(chip->imu, ICM20948_WHO_AM_I, ICM20948_CHIP_ID) ||
                               !icm20948__write(chip->imu, ICM20948_PWR_MGMT_1, ICM20948_SLEEP | ICM20948_AUTO_CLOCK))) {
        result = BRUCE_ERR_IO;
    }
    if (result != BRUCE_OK) {
        if (chip->imu != NULL) (void)i2c_master_bus_rm_device(chip->imu);
        free(chip);
        return result;
    }
    /* A failed magnetometer path still leaves a usable six-axis IMU. */
    (void)hal_i2c_open(&mag, 400000, &chip->mag);
    device->state->data = chip;
    return BRUCE_OK;
}

static void icm20948__stop(const hal_device_t *device) {
    icm20948_t *chip = device->state->data;
    if (chip->mag_running) (void)icm20948__write(chip->mag, AK09916_CNTL2, 0);
    chip->mag_running = false;
    (void)icm20948__write(chip->imu, ICM20948_BANK_SELECT, 0);
    (void)icm20948__write(chip->imu, ICM20948_INT_PIN_CFG, 0);
    (void)icm20948__write(chip->imu, ICM20948_PWR_MGMT_1, ICM20948_SLEEP | ICM20948_AUTO_CLOCK);
}

static bruce_result_t icm20948__start(const hal_device_t *device) {
    icm20948_t *chip = device->state->data;
    chip->last_sample_us = chip->last_mag_us = 0;
    chip->have_up = false;
    chip->gyro_yaw = chip->heading = 0;
    chip->up[0] = chip->up[1] = 0;
    chip->up[2] = 1;
    if (!icm20948__write(chip->imu, ICM20948_BANK_SELECT, 0) ||
        !icm20948__write(chip->imu, ICM20948_PWR_MGMT_1, ICM20948_AUTO_CLOCK)) return BRUCE_ERR_IO;
    vTaskDelay(pdMS_TO_TICKS(40));
    if (!icm20948__write(chip->imu, ICM20948_PWR_MGMT_2, 0) ||
        !icm20948__write(chip->imu, ICM20948_BANK_SELECT, 0x20) ||
        !icm20948__write(chip->imu, ICM20948_GYRO_CONFIG_1, ICM20948_50HZ_FILTER) ||
        !icm20948__write(chip->imu, ICM20948_ACCEL_CONFIG, ICM20948_50HZ_FILTER) ||
        !icm20948__write(chip->imu, ICM20948_BANK_SELECT, 0)) {
        icm20948__stop(device);
        return BRUCE_ERR_IO;
    }
    /* With its auxiliary master disabled, bypass puts the AK09916 on the host I2C bus. */
    chip->mag_running = chip->mag != NULL &&
                        icm20948__write(chip->imu, ICM20948_USER_CTRL, 0) &&
                        icm20948__write(chip->imu, ICM20948_INT_PIN_CFG, ICM20948_BYPASS) &&
                        icm20948__is_chip(chip->mag, AK09916_WIA2, AK09916_CHIP_ID) &&
                        icm20948__write(chip->mag, AK09916_CNTL2, AK09916_CONTINUOUS_50HZ);
    if (!chip->mag_running) (void)icm20948__write(chip->imu, ICM20948_INT_PIN_CFG, 0);
    return BRUCE_OK;
}

static float icm20948__wrap(float degrees) {
    return remainderf(degrees, 360.0f);
}

/* Compare magnetic north to the sensor's +Y direction in the horizontal plane. */
static bool icm20948__mag_heading(const icm20948_t *chip, float *heading) {
    uint8_t data[9]; /* ST1, XYZ, temperature, ST2. Reading ST2 releases the sample. */
    if (!chip->mag_running || !chip->have_up || !icm20948__read(chip->mag, AK09916_ST1, data, sizeof(data)) ||
        !(data[0] & AK09916_DATA_READY) || (data[8] & AK09916_OVERFLOW)) return false;

    /* The AK09916 has Y and Z reversed relative to the accel and gyro (datasheet section 15). */
    float mx = (int16_t)(data[1] | data[2] << 8);
    float my = -(int16_t)(data[3] | data[4] << 8);
    float mz = -(int16_t)(data[5] | data[6] << 8);
    const float *up = chip->up;
    float vertical = mx * up[0] + my * up[1] + mz * up[2];
    float north_forward = my - vertical * up[1];
    float north_right = mx * up[2] - mz * up[0];
    /* The forward axis is nearly vertical, or the horizontal field is too weak. */
    if (fabsf(up[1]) > 0.94f || hypotf(north_forward, north_right) < 20.0f) return false;
    *heading = atan2f(-north_right, north_forward) * (180.0f / (float)M_PI);
    return true;
}

static bruce_result_t icm20948__read_imu(const hal_device_t *device, hal_imu_reading_t *out) {
    icm20948_t *chip = device->state->data;
    uint8_t data[12];
    if (!icm20948__read(chip->imu, ICM20948_ACCEL_XOUT_H, data, sizeof(data))) return BRUCE_ERR_IO;
    float accel[3], gyro[3];
    for (int i = 0; i < 3; ++i) {
        accel[i] = (int16_t)(data[2 * i] << 8 | data[2 * i + 1]) / 16384.0f;
        gyro[i] = (int16_t)(data[6 + 2 * i] << 8 | data[7 + 2 * i]) / 131.0f;
    }
    int64_t now = esp_timer_get_time();
    float gravity = sqrtf(accel[0] * accel[0] + accel[1] * accel[1] + accel[2] * accel[2]);
    if (gravity > 0.75f && gravity < 1.25f) {
        float gain = chip->have_up ? 0.2f : 1.0f;
        float length_sq = 0;
        for (int i = 0; i < 3; ++i) {
            chip->up[i] += gain * (accel[i] / gravity - chip->up[i]);
            length_sq += chip->up[i] * chip->up[i];
        }
        float length = sqrtf(length_sq);
        if (length > 0.1f) for (int i = 0; i < 3; ++i) chip->up[i] /= length;
        chip->have_up = true;
    }
    int64_t elapsed = now - chip->last_sample_us;
    if (chip->last_sample_us != 0 && elapsed < 200000) {
        float turn = (gyro[0] * chip->up[0] + gyro[1] * chip->up[1] + gyro[2] * chip->up[2]) *
                     (elapsed / 1000000.0f);
        chip->gyro_yaw = icm20948__wrap(chip->gyro_yaw + turn);
        chip->heading = icm20948__wrap(chip->heading - turn);
    }
    chip->last_sample_us = now;

    float magnetic;
    if (icm20948__mag_heading(chip, &magnetic)) {
        if (chip->last_mag_us == 0 || now - chip->last_mag_us >= ICM20948_MAG_MAX_AGE_US) chip->heading = magnetic;
        else chip->heading = icm20948__wrap(chip->heading + 0.2f * icm20948__wrap(magnetic - chip->heading));
        chip->last_mag_us = now;
    }
    *out = (hal_imu_reading_t){
        .valid = true,
        .yaw_deg = chip->gyro_yaw,
        .has_compass = chip->mag_running,
        .heading_valid = chip->last_mag_us != 0 && now - chip->last_mag_us < ICM20948_MAG_MAX_AGE_US,
        .heading_deg = chip->heading < 0 ? chip->heading + 360.0f : chip->heading,
    };
    return BRUCE_OK;
}

static const hal_imu_api_t icm20948__api = {.read = icm20948__read_imu};

const hal_driver_t icm20948_driver = {
    .name = "icm20948",
    .class_id = HAL_CLASS_IMU,
    .probe = icm20948__probe,
    .start = icm20948__start,
    .stop = icm20948__stop,
    .api = &icm20948__api,
};
