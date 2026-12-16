#include "rf_model.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/app_config.h"
#include "esp_log.h"

static const char *TAG = "rf_app";

#define RF_MODEL_SIGNAL_DBM -80 /* Weaker is noise. */
#define RF_MODEL_FOLLOW_DB 6    /* How much stronger another frequency must be for follow to move. */
#define RF_MODEL_ABOVE_FLOOR_DB 10 /* Over its row's usual reading: weaker is that row's background. */
#define RF_MODEL_MERGE_MS 1500  /* A burst this soon after one on the same frequency is the same press. */
#define RF_MODEL_PIECE_MS 500   /* An undecoded burst this soon after a decoded one is a piece of it. */
#define RF_MODEL_DEFAULT_KHZ 433920

/* Where sub-GHz remotes, sensors and doorbells usually send. */
static const uint32_t RF_MODEL_FREQUENCIES_KHZ[] = {
    300000, 303875, 304250, 310000, 315000, 318000, 390000, 418000,
    433075, 433920, 434420, 434775, 438900, 868350, 915000,
};

static bool rf_model__tunes(const bruce_rf_module_t *info, uint32_t khz) {
    for (uint8_t i = 0; i < info->band_count; ++i) {
        if (khz >= info->bands[i].min_khz && khz <= info->bands[i].max_khz) return true;
    }
    return false;
}

/* By name, else the first one no other app uses, else the first: another
 * app may be listening there on the same frequency. */
static bruce_result_t rf_model__find(const char *name, size_t *out_index, bruce_rf_module_t *out_info) {
    size_t count = rf__count();
    for (size_t i = 0; i < count; ++i) {
        if (rf__info(i, out_info) != BRUCE_OK) continue;
        if (name != NULL ? strcmp(out_info->name, name) == 0 : !out_info->in_use) {
            *out_index = i;
            return BRUCE_OK;
        }
    }
    if (name != NULL || count == 0 || rf__info(0, out_info) != BRUCE_OK) return BRUCE_ERR_NOT_FOUND;
    *out_index = 0;
    return BRUCE_OK;
}

static bruce_result_t rf_model__apply(rf_model_t *model, uint32_t khz) {
    bruce_rf_listen_t config = {.frequency_khz = khz};
    if (model->sweeping) {
        memcpy(config.sweep_khz, model->khz, model->rows * sizeof(model->khz[0]));
        config.sweep_count = (uint8_t)model->rows;
    }
    return rf__listen(model->module, &config);
}

static void rf_model__remember(rf_model_t *model) { model->unsaved = true; }

static void rf_model__save(const rf_model_t *model) {
    (void)app_config__set_bool("rf", "follow", model->follow);
    if (model->rows > 0) (void)app_config__set_int("rf", "frequency_khz", (int)model->khz[model->listening]);
}

bruce_result_t rf_model__open(rf_model_t *model, const char *name, bool sweep) {
    memset(model, 0, sizeof(*model));
    memset(model->dbm, RF_MODEL_NO_SIGNAL_DBM, sizeof(model->dbm));
    memset(model->history, RF_MODEL_NO_SIGNAL_DBM, sizeof(model->history));
    bruce_result_t result = rf_model__find(name, &model->module, &model->info);
    if (result != BRUCE_OK) return result;
    uint32_t saved_khz = (uint32_t)app_config__get_int("rf", "frequency_khz", RF_MODEL_DEFAULT_KHZ);
    for (size_t i = 0; i < sizeof(RF_MODEL_FREQUENCIES_KHZ) / sizeof(RF_MODEL_FREQUENCIES_KHZ[0]); ++i) {
        if (!rf_model__tunes(&model->info, RF_MODEL_FREQUENCIES_KHZ[i])) continue;
        if (RF_MODEL_FREQUENCIES_KHZ[i] == saved_khz) model->listening = model->rows;
        model->khz[model->rows++] = RF_MODEL_FREQUENCIES_KHZ[i];
    }
    if (model->rows == 0) return BRUCE_ERR_UNSUPPORTED;
    model->follow = app_config__get_bool("rf", "follow", true);
    model->sweeping = sweep;
    return rf_model__apply(model, model->khz[model->listening]);
}

void rf_model__close(rf_model_t *model) {
    (void)rf__listen_stop(model->module);
    if (model->unsaved) rf_model__save(model);
    model->unsaved = false;
}

void rf_model__pause(rf_model_t *model) { (void)rf__listen_stop(model->module); }

bruce_result_t rf_model__resume(rf_model_t *model) { return rf_model__apply(model, model->khz[model->listening]); }

uint32_t rf_model__khz(const rf_model_t *model) { return model->khz[model->listening]; }

bruce_result_t rf_model__listen(rf_model_t *model, size_t row) {
    if (row >= model->rows) return BRUCE_ERR_INVALID_ARGUMENT;
    model->listening = row;
    model->follow = false;
    rf_model__remember(model);
    return rf_model__apply(model, model->khz[row]);
}

bruce_result_t rf_model__listen_khz(rf_model_t *model, uint32_t khz) { return rf_model__apply(model, khz); }

void rf_model__set_follow(rf_model_t *model, bool follow) {
    model->follow = follow;
    rf_model__remember(model);
}

bruce_result_t rf_model__set_sweeping(rf_model_t *model, bool sweeping) {
    if (model->sweeping == sweeping) return BRUCE_OK;
    model->sweeping = sweeping;
    return rf_model__apply(model, model->khz[model->listening]);
}

/* How far `row` is over its usual reading. */
static int rf_model__excess(const rf_model_t *model, size_t row) { return model->dbm[row] - model->floor_x16[row] / 16; }

static bool rf_model__signal(const rf_model_t *model, size_t row) {
    return model->dbm[row] >= RF_MODEL_SIGNAL_DBM && rf_model__excess(model, row) >= RF_MODEL_ABOVE_FLOOR_DB;
}

/* The row the most over its usual reading; `rows` when none has a signal. */
static size_t rf_model__strongest(const rf_model_t *model) {
    size_t strongest = model->rows;
    for (size_t i = 0; i < model->rows; ++i) {
        if (rf_model__signal(model, i) &&
            (strongest == model->rows || rf_model__excess(model, i) > rf_model__excess(model, strongest))) {
            strongest = i;
        }
    }
    return strongest;
}

/* Follow moves only to a clearly stronger frequency: a strong remote also
 * shows on its neighbours, where it doesn't decode. Strength is over each
 * row's usual reading, so a carrier that is always there doesn't pull it. */
static void rf_model__follow(rf_model_t *model) {
    size_t strongest = rf_model__strongest(model);
    if (!model->follow || strongest == model->rows || strongest == model->listening) return;
    if (!rf_model__signal(model, model->listening) ||
        rf_model__excess(model, strongest) >= rf_model__excess(model, model->listening) + RF_MODEL_FOLLOW_DB) {
        model->listening = strongest;
        (void)rf_model__apply(model, model->khz[strongest]);
    }
}

/* Rises slowly (a few seconds of sweeps), so a remote's press stays over
 * it; falls fast once a carrier goes. */
static void rf_model__track_floors(rf_model_t *model) {
    for (size_t i = 0; i < model->rows; ++i) {
        int32_t delta = model->dbm[i] * 16 - model->floor_x16[i];
        if (!model->floor_known) model->floor_x16[i] = (int16_t)(model->dbm[i] * 16); /* The first sweep is the floor. */
        else model->floor_x16[i] = (int16_t)(model->floor_x16[i] + (delta < 0 ? delta / 2 : delta / 16));
    }
    model->floor_known = true;
}

static bool rf_model__take_sweep(rf_model_t *model) {
    int8_t dbm[RF_MODEL_ROWS];
    uint32_t sweeps = 0;
    if (rf__sweep_read(model->module, dbm, model->rows, &sweeps) != BRUCE_OK || sweeps == model->sweeps) return false;
    model->sweeps = sweeps;
    memcpy(model->dbm, dbm, model->rows);
    for (size_t i = 0; i < model->rows; ++i) model->history[i][model->history_head] = dbm[i];
    model->history_head = (model->history_head + 1) % RF_MODEL_HISTORY;
    if (model->floor_known) rf_model__follow(model);
    rf_model__track_floors(model);
    return true;
}

/* RCSwitch codes by their bits: the details also hold the measured pulse
 * width, which differs by a microsecond or two between frames. */
static bool rf_model__same(const bruce_rf_burst_t *a, const bruce_rf_burst_t *b) {
    if (a->decoded != b->decoded || strcmp(a->code.protocol, b->code.protocol) != 0) return false;
    if (a->code.rcswitch != 0 || b->code.rcswitch != 0) {
        return a->code.rcswitch == b->code.rcswitch && a->code.bits == b->code.bits && a->code.code == b->code.code;
    }
    return strcmp(a->code.details, b->code.details) == 0;
}

/* A held button sends the same burst again and again: those count as
 * repeats. A burst that doesn't decode right after a decoded one is a piece
 * of the same press and is dropped; later ones are noise and neither count
 * nor keep the press going, or a noisy band would grow it forever. */
static const char *rf_model__merge(rf_model_t *model, const bruce_rf_burst_t *burst, rf_model_news_t *news) {
    rf_capture_t *newest = model->capture_count > 0 ? &model->captures[0] : NULL;
    bool near = newest != NULL && burst->frequency_khz == newest->burst.frequency_khz;
    uint64_t gap_ms = near ? burst->time_ms - newest->last_ms : 0;
    if (!burst->decoded && !model->show_raw) return "raw, hidden";
    if (near && newest->burst.decoded && !burst->decoded) {
        if (gap_ms <= RF_MODEL_PIECE_MS) return "piece, dropped";
    } else if (near && gap_ms <= RF_MODEL_MERGE_MS && (rf_model__same(burst, &newest->burst) || !newest->burst.decoded)) {
        if (burst->decoded && !newest->burst.decoded) {
            /* The pieces before were this signal, not repeats of it. */
            newest->burst = *burst;
            newest->repeats = 0;
            news->capture = true;
        }
        newest->repeats++;
        newest->last_ms = burst->time_ms;
        news->repeat = true;
        return "repeat";
    }
    if (model->capture_count < RF_MODEL_CAPTURES) model->capture_count++;
    memmove(&model->captures[1], &model->captures[0], (model->capture_count - 1) * sizeof(model->captures[0]));
    /* Field by field: a compound literal would put a whole capture on the stack. */
    model->captures[0].burst = *burst;
    model->captures[0].repeats = 1;
    model->captures[0].last_ms = burst->time_ms;
    model->captures[0].marked = false;
    /* The same entry stays picked, unless it was the newest. */
    if (model->capture_selected > 0 && model->capture_selected + 1 < model->capture_count) model->capture_selected++;
    news->capture = true;
    return "new";
}

/* Debugging: every burst, and what became of it. */
static void rf_model__add(rf_model_t *model, const bruce_rf_burst_t *burst, rf_model_news_t *news) {
    const rf_capture_t *newest = model->capture_count > 0 ? &model->captures[0] : NULL;
    long gap_ms = newest != NULL ? (long)(burst->time_ms - newest->last_ms) : -1;
    const char *what = rf_model__merge(model, burst, news);
    ESP_LOGW(TAG, "burst %lu kHz t=%llu gap=%ldms %d/%d dBm %u pulses %s%s%s -> %s, x%u", (unsigned long)burst->frequency_khz,
             (unsigned long long)burst->time_ms, gap_ms, burst->rssi_dbm, burst->noise_dbm, (unsigned)burst->count,
             burst->decoded ? burst->code.protocol : "RAW", burst->decoded ? " " : "", burst->decoded ? burst->code.details : "",
             what, (unsigned)model->captures[0].repeats);
    char line[32 * 12]; /* Up to 32 pulses, each " -100000" at most. */
    for (size_t i = 0; i < burst->count;) {
        size_t used = 0;
        for (size_t n = 0; n < 32 && i < burst->count; ++n, ++i) {
            used += (size_t)snprintf(line + used, sizeof(line) - used, " %ld", (long)burst->pulses[i]);
        }
        ESP_LOGW(TAG, "pulses%s", line);
    }
}

rf_model_news_t rf_model__poll(rf_model_t *model) {
    rf_model_news_t news = {0};
    news.sweep = model->sweeping && rf_model__take_sweep(model);
    while (rf__burst_read(model->module, &model->scratch) == BRUCE_OK) rf_model__add(model, &model->scratch, &news);
    return news;
}

const rf_capture_t *rf_model__selected(const rf_model_t *model) {
    return model->capture_count > 0 ? &model->captures[model->capture_selected] : NULL;
}

void rf_model__select_capture(rf_model_t *model, size_t index) {
    if (index < model->capture_count) model->capture_selected = index;
}

size_t rf_model__marked_count(const rf_model_t *model) {
    size_t count = 0;
    for (size_t i = 0; i < model->capture_count; ++i) count += model->captures[i].marked;
    return count;
}

void rf_model__format_khz(uint32_t khz, char *out, size_t size) {
    snprintf(out, size, "%3u.%03u", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u));
}

void rf_model__name(const rf_capture_t *capture, char *out, size_t size) {
    const bruce_rf_burst_t *burst = &capture->burst;
    if (burst->decoded && burst->code.rcswitch != 0) {
        uint32_t high = (uint32_t)(burst->code.code >> 32), low = (uint32_t)burst->code.code;
        if (high != 0) snprintf(out, size, "%s %lX%08lX", burst->code.protocol, (unsigned long)high, (unsigned long)low);
        else snprintf(out, size, "%s %lX", burst->code.protocol, (unsigned long)low);
    } else if (burst->decoded) {
        snprintf(out, size, "%s %s", burst->code.protocol, burst->code.details);
    } else {
        snprintf(out, size, "RAW %u pulses", (unsigned)burst->count);
    }
}

size_t rf_model__first_of(const rf_model_t *model, size_t index) {
    const bruce_rf_burst_t *burst = &model->captures[index].burst;
    if (!burst->decoded) return index; /* Raw pulses never come out the same twice. */
    for (size_t i = 0; i < index; ++i) {
        const bruce_rf_burst_t *newer = &model->captures[i].burst;
        if (newer->decoded && newer->code.rcswitch == burst->code.rcswitch && newer->code.bits == burst->code.bits &&
            newer->code.code == burst->code.code && strcmp(newer->code.protocol, burst->code.protocol) == 0 &&
            strcmp(newer->code.details, burst->code.details) == 0) {
            return i;
        }
    }
    return index;
}

void rf_model__describe(const rf_capture_t *capture, char *out, size_t size) {
    const bruce_rf_burst_t *burst = &capture->burst;
    char khz[12], what[sizeof(burst->code.protocol) + sizeof(burst->code.details) + 2];
    rf_model__format_khz(burst->frequency_khz, khz, sizeof(khz));
    rf_model__name(capture, what, sizeof(what));
    if (capture->repeats > 1) snprintf(out, size, "%s %s x%u", khz, what, (unsigned)capture->repeats);
    else snprintf(out, size, "%s %s", khz, what);
}
