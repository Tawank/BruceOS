#pragma once

#include "hal/hal.h"

/* A Wi-Fi/Bluetooth coprocessor reached through ESP-Hosted, for an ESP with
 * no radio of its own (the ESP32-P4 with an ESP32-C6 over SDIO). Wi-Fi and
 * Bluetooth hold it with hal_device_get()/put() around their stacks: the
 * first user resets the coprocessor and brings the link up, the last one
 * takes the link down and holds the coprocessor in reset, as ESP-Hosted's
 * host_shuts_down_slave_to_power_save example does.
 *
 * Its "enable" pin is the coprocessor's EN (active: running), anywhere the
 * board has it (an ESP GPIO or an expander pin); ESP-Hosted resets the
 * coprocessor through it in place of its own Kconfig reset GPIO. Without
 * one, ESP-Hosted uses that GPIO and the coprocessor stays powered.
 * Name the device "coprocessor": Core finds it by that name.
 *
 * Over SDIO it also hands the coprocessor's ROM loader out, to flash it
 * (hal_coprocessor.h): while no one holds the link, on ESP-Hosted's SDIO
 * slot and pins. An optional "boot" pin is the coprocessor's boot strap
 * (active: download mode); boards without one need its BOOT button held. */
extern const hal_driver_t esp_hosted_driver;
