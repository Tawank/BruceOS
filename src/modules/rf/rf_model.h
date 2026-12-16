#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"
#include "core_sdk/rf.h"

#define RF_MODEL_ROWS BRUCE_RF_SWEEP_MAX
#define RF_MODEL_HISTORY 128 /* Sweeps each row remembers, for the waterfall. */
#define RF_MODEL_CAPTURES 16
#define RF_MODEL_NO_SIGNAL_DBM -128

typedef struct {
    bruce_rf_burst_t burst;
    uint16_t repeats; /* The same signal again soon after: a held button. */
    uint64_t last_ms;
    bool marked; /* Picked to be saved with others. */
} rf_capture_t;

typedef struct {
    size_t module;
    bruce_rf_module_t info;
    uint32_t khz[RF_MODEL_ROWS];
    size_t rows;
    int8_t dbm[RF_MODEL_ROWS];
    int8_t history[RF_MODEL_ROWS][RF_MODEL_HISTORY]; /* A ring; `history_head` is the next column. */
    size_t history_head;
    int16_t floor_x16[RF_MODEL_ROWS]; /* Each row's usual reading in 1/16 dB: a carrier always there sits in it. */
    bool floor_known;
    uint32_t sweeps;
    size_t listening; /* The row whose frequency bursts are captured on. */
    bool follow;      /* `listening` moves to the strongest signal. */
    rf_capture_t captures[RF_MODEL_CAPTURES]; /* Newest first. */
    size_t capture_count;
    size_t capture_selected;
    bool sweeping;
    /* Keep bursts that didn't decode. Off, as in Bruce's default scan: on a
     * quiet band the receiver's own noise makes undecodable bursts. */
    bool show_raw;
    /* Follow or the frequency changed since opening: saved on close, not on
     * every key, since each save rewrites the app's config file on flash. */
    bool unsaved;
    bruce_rf_burst_t scratch;
} rf_model_t;

/* What a poll found. */
typedef struct {
    bool sweep;   /* New readings in `dbm` and `history`. */
    bool capture; /* A new entry in `captures`. */
    bool repeat;  /* The newest entry seen again. */
} rf_model_news_t;

/* Listens on module `name` (NULL: the first free one), on the frequency
 * picked last time, sweeping the common frequencies it tunes when `sweep`. */
bruce_result_t rf_model__open(rf_model_t *model, const char *name, bool sweep);
void rf_model__close(rf_model_t *model);
/* Lets the module go meanwhile, e.g. for another app to send, keeping what
 * was captured. */
void rf_model__pause(rf_model_t *model);
bruce_result_t rf_model__resume(rf_model_t *model);

rf_model_news_t rf_model__poll(rf_model_t *model);

/* Listens on `row`, remembering the choice; turns follow off. */
bruce_result_t rf_model__listen(rf_model_t *model, size_t row);
/* Listens on `khz`, which needn't be a row; not remembered. */
bruce_result_t rf_model__listen_khz(rf_model_t *model, uint32_t khz);
void rf_model__set_follow(rf_model_t *model, bool follow);
/* Sweeping costs listening time; on only while the spectrum is on screen. */
bruce_result_t rf_model__set_sweeping(rf_model_t *model, bool sweeping);

uint32_t rf_model__khz(const rf_model_t *model);
const rf_capture_t *rf_model__selected(const rf_model_t *model);
void rf_model__select_capture(rf_model_t *model, size_t index);
size_t rf_model__marked_count(const rf_model_t *model);

/* One line about `capture`: "433.920 Princeton 4455C3 x3". */
void rf_model__describe(const rf_capture_t *capture, char *out, size_t size);
/* What `capture` is, without where or how often: "Princeton 4455C3", or
 * "RAW 120 pulses" when it didn't decode. */
void rf_model__name(const rf_capture_t *capture, char *out, size_t size);
/* The newest capture that decoded to the same code as capture `index` (the
 * same button pressed again), or `index` itself when none did. */
size_t rf_model__first_of(const rf_model_t *model, size_t index);
void rf_model__format_khz(uint32_t khz, char *out, size_t size);
