#include "wifi_app_common.h"

#include "core_sdk/notification.h"

const char *wifi_app__result_label(bruce_result_t result) {
    switch (result) {
        case BRUCE_ERR_TIMEOUT: return "timed out";
        case BRUCE_ERR_INVALID_ARGUMENT: return "bad credentials";
        case BRUCE_ERR_PERMISSION: return "not permitted";
        case BRUCE_ERR_NOT_FOUND: return "no saved network in range";
        default: return "failed";
    }
}

void wifi_app__notify(const char *icon, const char *title, const char *text, uint32_t duration_ms) {
    (void)notification__post(
        &(bruce_notification_t){.icon = icon, .title = title, .text = text, .duration_ms = duration_ms}
    );
}
