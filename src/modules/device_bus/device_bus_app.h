#pragma once

/* Entry point for the device_bus process, a normal built-in: the only one
 * that polls the board's touch controller, I2C battery gauge and charger
 * (HAL devices from board.c), for the life of the firmware. It publishes
 * their readings on BRUCE_DEVICE_TOPIC_TOUCH / BRUCE_DEVICE_TOPIC_BATTERY
 * (core_sdk/device.h, core_sdk/pubsub.h), so nothing else has to talk to
 * them. Ends at once on boards with none of these. */
int device_bus_app_main(int argc, char **argv);
