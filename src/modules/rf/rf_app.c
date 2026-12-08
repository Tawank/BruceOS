#include "rf_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "args.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"
#include "core_sdk/rf.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "rf_gui.h"
#include "rf_model.h"
#include "rf_sub.h"

#define RF_APP_SWEEP_WAIT_MS 3000
#define RF_APP_RAW_WAIT_MS 10000 /* For a signal that decodes. */
#define RF_APP_POLL_MS 50

static bruce_result_t rf_app__open(rf_model_t *model, const char *name, bool sweep) {
    bruce_result_t result = rf_model__open(model, name, sweep);
    if (result != BRUCE_OK) stdio__printf("rf: could not listen (%s)\n", result__to_string(result));
    return result;
}

static bruce_result_t rf_app__scan(rf_model_t *model) {
    for (int waited = 0; model->sweeps == 0; waited += RF_APP_POLL_MS) {
        if (waited >= RF_APP_SWEEP_WAIT_MS) return BRUCE_ERR_TIMEOUT;
        if (runtime__delay(RF_APP_POLL_MS) != BRUCE_OK) return BRUCE_ERR_CANCELLED;
        (void)rf_model__poll(model);
    }
    for (size_t i = 0; i < model->rows; ++i) {
        char khz[12];
        rf_model__format_khz(model->khz[i], khz, sizeof(khz));
        stdio__printf("%s MHz  %4d dBm\n", khz, model->dbm[i]);
    }
    return BRUCE_OK;
}

static void rf_app__print(const rf_capture_t *capture) {
    const bruce_rf_burst_t *burst = &capture->burst;
    char line[96];
    rf_model__describe(capture, line, sizeof(line));
    stdio__printf("%s\n", line);
    if (burst->decoded) stdio__printf("%s: %s\n", burst->code.protocol, burst->code.details);
    else stdio__printf("No known protocol\n");
    stdio__printf("%u pulses (us, + on, - off), %d dBm over %d dBm noise:\n", (unsigned)burst->count, burst->rssi_dbm,
                  burst->noise_dbm);
    for (size_t i = 0; i < burst->count; ++i) {
        stdio__printf("%ld%c", (long)burst->pulses[i], i + 1 < burst->count ? ' ' : '\n');
    }
}

/* Waits for a signal that decodes, or after RF_APP_RAW_WAIT_MS takes any. */
static bruce_result_t rf_app__raw(rf_model_t *model, uint32_t khz, bool save) {
    if (khz != 0) {
        bruce_result_t result = rf_model__listen_khz(model, khz);
        if (result != BRUCE_OK) return result;
    } else {
        khz = rf_model__khz(model);
    }
    for (int waited = 0; waited < RF_APP_RAW_WAIT_MS; waited += RF_APP_POLL_MS) {
        (void)rf_model__poll(model);
        if (model->capture_count > 0 && model->captures[0].burst.decoded) break;
        if (runtime__delay(RF_APP_POLL_MS) != BRUCE_OK) return BRUCE_ERR_CANCELLED;
    }
    if (model->capture_count == 0) {
        char text[12];
        rf_model__format_khz(khz, text, sizeof(text));
        stdio__printf("No signal on %s MHz\n", text);
        return BRUCE_OK;
    }
    rf_app__print(&model->captures[0]);
    if (!save) return BRUCE_OK;
    char path[64];
    bruce_result_t result = rf_sub__save(&model->captures[0].burst, path, sizeof(path));
    if (result == BRUCE_OK) stdio__printf("Saved %s\n", path);
    else stdio__printf("rf: saving failed (%s)\n", result__to_string(result));
    return result;
}

static bool rf_app__parse_mhz(const char *mhz, uint32_t *out_khz) {
    char *end = NULL;
    double value = strtod(mhz, &end);
    if (end == mhz || *end != '\0' || value <= 0) return false;
    *out_khz = (uint32_t)(value * 1000.0 + 0.5);
    return true;
}

static bruce_result_t rf_app__terminal(const char *name, bool raw, const char *mhz, bool save) {
    uint32_t khz = 0;
    if (mhz != NULL && !rf_app__parse_mhz(mhz, &khz)) return BRUCE_ERR_INVALID_ARGUMENT;
    rf_model_t *model = memory__calloc(1, sizeof(*model));
    if (model == NULL) return BRUCE_ERR_NO_MEMORY;
    model->show_raw = raw;
    bruce_result_t result = rf_app__open(model, name, !raw);
    if (result == BRUCE_OK) result = raw ? rf_app__raw(model, khz, save) : rf_app__scan(model);
    rf_model__close(model);
    memory__free(model);
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED) stdio__printf("rf: failed (%s)\n", result__to_string(result));
    return result;
}

static void rf_app__list(void) {
    size_t count = rf__count();
    if (count == 0) stdio__printf("No RF modules\n");
    for (size_t i = 0; i < count; ++i) {
        bruce_rf_module_t info;
        if (rf__info(i, &info) != BRUCE_OK) continue;
        stdio__printf("%s: %s%s,", info.name, info.chip, info.in_use ? " (in use)" : "");
        for (uint8_t b = 0; b < info.band_count; ++b) {
            stdio__printf(" %u-%u MHz", (unsigned)(info.bands[b].min_khz / 1000u), (unsigned)(info.bands[b].max_khz / 1000u));
        }
        stdio__printf("\n");
    }
}

/* The launcher's RF entry runs "rf scan" (embedded_resources/json/launcher.json). */
int rf_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(root, "Use sub-GHz radio modules (SX1262, CC1101).");
    ArgParser *scan = ap_new_cmd(root, "scan");
    ArgParser *raw = ap_new_cmd(root, "raw");
    ArgParser *list = ap_new_cmd(root, "list");
    ap_set_helptext(scan, "Measure common sub-GHz frequencies; on screen, capture and decode signals too.");
    ap_add_optional_arg(scan, "module", "Module name (default: the first free one)");
    ap_set_helptext(raw, "Decode a signal on one frequency and show its pulses.");
    ap_add_flag(raw, "save");
    ap_set_opt_help(raw, "save", "Save it as a .sub file in /BruceRF");
    ap_add_optional_arg(raw, "frequency", "Frequency in MHz (default: the one last picked, at first 433.92)");
    ap_add_optional_arg(raw, "module", "Module name (default: the first free one)");
    ap_set_helptext(list, "List the RF modules.");
    if (!ap_parse(root, argc, argv)) {
        ap_status_t status = ap_get_status(root);
        if (status != AP_STATUS_HELP && status != AP_STATUS_VERSION) {
            ap_print_help(ap_get_cmd_parser(root) != NULL ? ap_get_cmd_parser(root) : root);
        }
        ap_free(root);
        return status == AP_STATUS_HELP || status == AP_STATUS_VERSION ? BRUCE_OK
               : status == AP_STATUS_NO_MEMORY                       ? BRUCE_ERR_NO_MEMORY
                                                                     : BRUCE_ERR_INVALID_ARGUMENT;
    }
    ArgParser *command = ap_get_cmd_parser(root);
    bool gui = runtime__is_gui_requested();
    if (command == list || (command == NULL && !gui)) {
        rf_app__list();
        ap_free(root);
        return BRUCE_OK;
    }
    /* Arguments point into the parser's arena: copied before it goes. */
    char name[BRUCE_RF_NAME_MAX] = {0}, mhz[16] = {0};
    const char *module = command != NULL ? ap_get_arg(command, "module") : NULL;
    const char *frequency = command == raw ? ap_get_arg(raw, "frequency") : NULL;
    if (module != NULL) snprintf(name, sizeof(name), "%s", module);
    if (frequency != NULL) snprintf(mhz, sizeof(mhz), "%s", frequency);
    bool save = command == raw && ap_found(raw, "save");
    ap_free(root);
    if (gui) return rf_gui__run(module != NULL ? name : NULL);
    return rf_app__terminal(module != NULL ? name : NULL, command == raw, frequency != NULL ? mhz : NULL, save);
}
