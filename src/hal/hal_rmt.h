#pragma once

#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"

/* rmt_new_tx_channel() and rmt_new_rx_channel() for every driver, made on
 * one core. The RMT's channels share an interrupt, bound to the core the
 * first of them was made on; one made on the other core fails ("install tx
 * interrupt failed"). Processes run on either core, so drivers making a
 * channel when used (CC1101, IR) would fail whenever an LED strip made at
 * boot, or another driver's channel, holds it on the other one. */
esp_err_t hal_rmt_new_tx_channel(const rmt_tx_channel_config_t *config, rmt_channel_handle_t *out_channel);
esp_err_t hal_rmt_new_rx_channel(const rmt_rx_channel_config_t *config, rmt_channel_handle_t *out_channel);
