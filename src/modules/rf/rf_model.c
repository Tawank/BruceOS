#include "rf_model.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/app_config.h"

#define RF_MODEL_SIGNAL_DBM -80 /* Weaker is noise. */
#define RF_MODEL_FOLLOW_DB 6    /* How much stronger another frequency must be for follow to move. */
#define RF_MODEL_MERGE_MS 1500  /* A burst this soon after one on the same frequency is the same press. */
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

static void rf_model__remember(const rf_model_t *model) {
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

void rf_model__close(rf_model_t *model) { (void)rf__listen_stop(model->module); }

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

/* The strongest row over the noise; `rows` when none. */
static size_t rf_model__strongest(const rf_model_t *model) {
    size_t strongest = model->rows;
    for (size_t i = 0; i < model->rows; ++i) {
        if (model->dbm[i] >= RF_MODEL_SIGNAL_DBM && (strongest == model->rows || model->dbm[i] > model->dbm[strongest])) {
            strongest = i;
        }
    }
    return strongest;
}

/* Follow moves only to a clearly stronger frequency: a strong remote also
 * shows on its neighbours, where it doesn't decode. */
static void rf_model__follow(rf_model_t *model) {
    size_t strongest = rf_model__strongest(model);
    if (!model->follow || strongest == model->rows || strongest == model->listening) return;
    if (model->dbm[model->listening] < RF_MODEL_SIGNAL_DBM ||
        model->dbm[strongest] >= model->dbm[model->listening] + RF_MODEL_FOLLOW_DB) {
        model->listening = strongest;
        (void)rf_model__apply(model, model->khz[strongest]);
    }
}

static bool rf_model__take_sweep(rf_model_t *model) {
    int8_t dbm[RF_MODEL_ROWS];
    uint32_t sweeps = 0;
    if (rf__sweep_read(model->module, dbm, model->rows, &sweeps) != BRUCE_OK || sweeps == model->sweeps) return false;
    model->sweeps = sweeps;
    memcpy(model->dbm, dbm, model->rows);
    for (size_t i = 0; i < model->rows; ++i) model->history[i][model->history_head] = dbm[i];
    model->history_head = (model->history_head + 1) % RF_MODEL_HISTORY;
    rf_model__follow(model);
    return true;
}

static bool rf_model__same(const bruce_rf_burst_t *a, const bruce_rf_burst_t *b) {
    return a->decoded == b->decoded && strcmp(a->code.protocol, b->code.protocol) == 0 &&
           strcmp(a->code.details, b->code.details) == 0;
}

/* A held button sends the same burst again and again, and the frames
 * that don't decode belong to the same press: they count as repeats. */
static void rf_model__add(rf_model_t *model, const bruce_rf_burst_t *burst, rf_model_news_t *news) {
    rf_capture_t *newest = model->capture_count > 0 ? &model->captures[0] : NULL;
    bool press = newest != NULL && burst->frequency_khz == newest->burst.frequency_khz &&
                 burst->time_ms - newest->last_ms <= RF_MODEL_MERGE_MS;
    if (press && (!burst->decoded || rf_model__same(burst, &newest->burst) || !newest->burst.decoded)) {
        if (burst->decoded && !newest->burst.decoded) {
            newest->burst = *burst;
            news->capture = true;
        }
        newest->repeats++;
        newest->last_ms = burst->time_ms;
        news->repeat = true;
        return;
    }
    if (model->capture_count < RF_MODEL_CAPTURES) model->capture_count++;
    memmove(&model->captures[1], &model->captures[0], (model->capture_count - 1) * sizeof(model->captures[0]));
    /* Field by field: a compound literal would put a whole capture on the stack. */
    model->captures[0].burst = *burst;
    model->captures[0].repeats = 1;
    model->captures[0].last_ms = burst->time_ms;
    /* The same entry stays picked, unless it was the newest. */
    if (model->capture_selected > 0 && model->capture_selected + 1 < model->capture_count) model->capture_selected++;
    news->capture = true;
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

void rf_model__format_khz(uint32_t khz, char *out, size_t size) {
    snprintf(out, size, "%3u.%03u", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u));
}

void rf_model__describe(const rf_capture_t *capture, char *out, size_t size) {
    const bruce_rf_burst_t *burst = &capture->burst;
    char khz[12], what[sizeof(burst->code.protocol) + sizeof(burst->code.details) + 2];
    rf_model__format_khz(burst->frequency_khz, khz, sizeof(khz));
    if (burst->decoded && burst->code.rcswitch != 0) {
        uint32_t high = (uint32_t)(burst->code.code >> 32), low = (uint32_t)burst->code.code;
        if (high != 0) snprintf(what, sizeof(what), "%s %lX%08lX", burst->code.protocol, (unsigned long)high, (unsigned long)low);
        else snprintf(what, sizeof(what), "%s %lX", burst->code.protocol, (unsigned long)low);
    } else if (burst->decoded) {
        snprintf(what, sizeof(what), "%s %s", burst->code.protocol, burst->code.details);
    } else {
        snprintf(what, sizeof(what), "RAW %u pulses", (unsigned)burst->count);
    }
    if (capture->repeats > 1) snprintf(out, size, "%s %s x%u", khz, what, (unsigned)capture->repeats);
    else snprintf(out, size, "%s %s", khz, what);
}
