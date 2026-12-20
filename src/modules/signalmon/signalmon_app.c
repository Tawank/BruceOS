#include "signalmon_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/cellular.h"
#include "core_sdk/dialog.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

static const char *signalmon__modem_state(bruce_cellular_state_t state) {
    switch (state) {
        case BRUCE_CELLULAR_OFF: return "Modem off";
        case BRUCE_CELLULAR_STARTING: return "Starting";
        case BRUCE_CELLULAR_FAILED: return "Modem unavailable";
        case BRUCE_CELLULAR_NO_SIM: return "No SIM";
        case BRUCE_CELLULAR_SIM_LOCKED: return "SIM locked";
        case BRUCE_CELLULAR_SEARCHING: return "Searching";
        case BRUCE_CELLULAR_DENIED: return "Registration denied";
        case BRUCE_CELLULAR_READY: return "Registered";
    }
    return "Unknown";
}

static bruce_result_t signalmon__poll(void *context, bool *out_complete) {
    const bruce_cellular_status_t *shown = context;
    bruce_cellular_status_t now;
    bruce_result_t result = cellular__get_status(&now);
    if (result != BRUCE_OK) return result;
    *out_complete = now.state != shown->state || now.signal_bars != shown->signal_bars ||
                    strcmp(now.operator_name, shown->operator_name) != 0;
    return BRUCE_OK;
}

int signalmon_app_main(int argc, char **argv) {
    (void)argv;
    if (argc > 1) {
        stdio__printf("Usage: signalmon\n");
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bool gui = runtime__is_gui_requested();
    static const char *const icons[] = {
        "signal-cellular-outline", "signal-cellular-1", "signal-cellular-2",
        "signal-cellular-3", "signal-cellular-4",
    };
    if (!cellular__is_available()) {
        if (gui) return dialog__message(BRUCE_DIALOG_INFO, "Signal Monitor", "This device has no cellular modem");
        stdio__printf("This device has no cellular modem\n");
        return BRUCE_ERR_UNSUPPORTED;
    }

    size_t selected = 2;
    bool keep_input = false;
    for (;;) {
        bruce_cellular_status_t status;
        bruce_result_t result = cellular__get_status(&status);
        if (result != BRUCE_OK) return result;

        const char *state = signalmon__modem_state(status.state);
        const char *carrier = status.state == BRUCE_CELLULAR_READY && status.operator_name[0] != '\0'
                                  ? status.operator_name
                                  : "Unknown";
        int bars = status.signal_bars;
        bool known = status.state >= BRUCE_CELLULAR_NO_SIM && bars >= 0 &&
                     (size_t)bars < sizeof(icons) / sizeof(icons[0]);
        char strength[16] = "Unknown";
        if (known) snprintf(strength, sizeof(strength), "%u/4 bars", (unsigned)bars);
        if (!gui) {
            stdio__printf("Status: %s\nSignal: %s\nCarrier: %s\n", state, strength, carrier);
            return BRUCE_OK;
        }

        const bruce_dialog_choice_t choices[] = {
            {.label = "Signal", .right_text = strength, .icon_name = known ? icons[bars] : icons[0]},
            {.label = "Carrier", .right_text = carrier},
            {.label = "Back", .value = "back"},
        };
        bool changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = signalmon__poll,
            .poll_context = &status,
            .poll_interval_ms = 1000,
            .out_poll_complete = &changed,
            .keep_input = keep_input,
        };
        result = dialog__choice_ex("Signal Monitor", state, choices, sizeof(choices) / sizeof(choices[0]),
                                   &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (!changed && choices[selected].value != NULL) return BRUCE_OK;
        keep_input = true;
    }
}
