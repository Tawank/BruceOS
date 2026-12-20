#include "network_internal.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/cellular.h"
#include "core_sdk/dialog.h"
#include "core_sdk/stdio.h"

static const char *network_app__data_state(bruce_cellular_data_state_t state) {
    switch (state) {
        case BRUCE_CELLULAR_DATA_OFF: return "off";
        case BRUCE_CELLULAR_DATA_WAITING: return "waiting for the network";
        case BRUCE_CELLULAR_DATA_CONNECTING: return "connecting";
        case BRUCE_CELLULAR_DATA_CONNECTED: return "connected";
        case BRUCE_CELLULAR_DATA_FAILED: return "the modem could not start it";
    }
    return "";
}

static bruce_result_t network_app__data_poll(void *context, bool *out_complete) {
    const bruce_cellular_data_status_t *shown = context;
    bruce_cellular_data_status_t now;
    if (cellular__get_data_status(&now) != BRUCE_OK) return BRUCE_OK;
    *out_complete =
        now.enabled != shown->enabled || now.state != shown->state || strcmp(now.ip, shown->ip) != 0;
    return BRUCE_OK;
}

int network_app__mobile_gui(void) {
    if (!cellular__is_available()) {
        dialog__message(BRUCE_DIALOG_INFO, "Mobile data", "This device has no cellular modem");
        return BRUCE_OK;
    }
    size_t selected = 0;
    for (;;) {
        bruce_cellular_data_status_t data;
        bruce_result_t result = cellular__get_data_status(&data);
        if (result != BRUCE_OK) return result;
        char data_label[32], apn_label[24 + BRUCE_CELLULAR_APN_MAX], message[64];
        snprintf(data_label, sizeof(data_label), "Mobile data: %s", data.enabled ? "ON" : "OFF");
        snprintf(apn_label, sizeof(apn_label), "APN: %s", data.apn[0] != '\0' ? data.apn : "automatic");
        snprintf(
            message,
            sizeof(message),
            "Status: %s%s%s",
            network_app__data_state(data.state),
            data.ip[0] != '\0' ? ", IP " : "",
            data.ip
        );
        netif__info_t link;
        int link_id = network_app__find("cellular", &link);
        bruce_dialog_choice_t choices[4];
        size_t count = 0;
        choices[count++] = (bruce_dialog_choice_t){.label = data_label, .value = "data"};
        choices[count++] = (bruce_dialog_choice_t){.label = apn_label, .value = "apn"};
        if (link_id >= 0 && link.up)
            choices[count++] = (bruce_dialog_choice_t){.label = "Connection", .value = "link"};
        choices[count++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
        bool changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = network_app__data_poll,
            .poll_context = &data,
            .poll_interval_ms = NETWORK_APP__REFRESH_MS,
            .out_poll_complete = &changed,
        };
        if (selected >= count) selected = 0;
        result = dialog__choice_ex("Mobile data", message, choices, count, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (changed) continue;
        const char *action = choices[selected].value;
        if (strcmp(action, "back") == 0) return BRUCE_OK;
        if (strcmp(action, "data") == 0) {
            result = cellular__set_data(!data.enabled);
        } else if (strcmp(action, "link") == 0) {
            result = network_app__interface_gui(link_id);
        } else {
            char apn[BRUCE_CELLULAR_APN_MAX];
            if (dialog__text_input("APN", "Empty: automatic", data.apn, false, apn, sizeof(apn)) != BRUCE_OK)
                continue;
            if (cellular__set_apn(apn) != BRUCE_OK)
                dialog__message(BRUCE_DIALOG_ERROR, "APN", "Use letters, digits, dots and dashes");
        }
        if (result != BRUCE_OK) return result;
    }
}

/* "network mobile", "network mobile data on|off", "network mobile apn [name]". */
int network_app__mobile_cli(int argc, char **argv) {
    if (!cellular__is_available()) {
        stdio__printf("This device has no cellular modem\n");
        return BRUCE_ERR_UNSUPPORTED;
    }
    const char *setting = argc > 0 ? argv[0] : NULL;
    const char *value = argc > 1 ? argv[1] : NULL;
    if (setting != NULL && strcmp(setting, "data") == 0 && value != NULL) {
        if (strcasecmp(value, "on") == 0) return cellular__set_data(true);
        if (strcasecmp(value, "off") == 0) return cellular__set_data(false);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (setting != NULL && strcmp(setting, "apn") == 0) return cellular__set_apn(value != NULL ? value : "");
    if (setting != NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_cellular_data_status_t data;
    bruce_result_t result = cellular__get_data_status(&data);
    if (result != BRUCE_OK) return result;
    stdio__printf(
        "Mobile data: %s (%s)\nAPN: %s\n",
        data.enabled ? "on" : "off",
        network_app__data_state(data.state),
        data.apn[0] != '\0' ? data.apn : "automatic"
    );
    if (data.ip[0] != '\0') stdio__printf("Address: %s\n", data.ip);
    return BRUCE_OK;
}
