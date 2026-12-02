#include "core_sdk/notification.h"

#include <string.h>

#include "core/process/process.h"
#include "core_sdk/stdio.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/queue.h"

/* The request as queued. gui_requested and session are the *pushing*
 * process's, captured at push time since that's the only place the queue
 * crosses from the pusher's task into the consumer's -- the consumer has no
 * way to ask afterwards which process a given queued message came from.
 * gui_requested lets it choose a banner or a console line; session is where
 * that line goes, the pusher's terminal rather than the consumer's own
 * (normally absent) one. */
typedef bruce_notification_request_t notification__message_t;

/* Depth-1 "mailbox" queue: xQueueOverwrite() always replaces whatever
 * request hasn't been consumed yet, so notification__wait_request() only
 * ever sees the latest push or dismiss, matching notification__push()'s
 * documented last-writer-wins behavior. Created lazily on first use, like
 * the lock-creation pattern used throughout core/display -- see
 * display__ensure_lock() for the same convention. */
static QueueHandle_t s_queue;

static QueueHandle_t notification__ensure_queue(void) {
    if (s_queue == NULL) s_queue = xQueueCreate(1, sizeof(notification__message_t));
    return s_queue;
}

/* Copies `from` (NULL is "") into `to`; false when it doesn't fit. */
static bool notification__copy(char *to, size_t size, const char *from) {
    if (from == NULL) from = "";
    size_t length = strlen(from);
    if (length >= size) return false;
    memcpy(to, from, length + 1);
    return true;
}

bruce_result_t notification__post(const bruce_notification_t *notification) {
    if (notification == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    notification__message_t message = {0};
    if (!notification__copy(message.icon, sizeof(message.icon), notification->icon) ||
        !notification__copy(message.title, sizeof(message.title), notification->title) ||
        !notification__copy(message.text, sizeof(message.text), notification->text) ||
        (message.title[0] == '\0' && message.text[0] == '\0')) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    uint32_t duration_ms = notification->duration_ms;
    if (duration_ms < BRUCE_NOTIFICATION_DURATION_MIN_MS) duration_ms = BRUCE_NOTIFICATION_DURATION_MIN_MS;
    if (duration_ms > BRUCE_NOTIFICATION_DURATION_MAX_MS) duration_ms = BRUCE_NOTIFICATION_DURATION_MAX_MS;
    QueueHandle_t queue = notification__ensure_queue();
    if (queue == NULL) return BRUCE_ERR_NO_MEMORY;
    bool gui_requested = false;
    /* Core's own tasks (cellular, Bluetooth) aren't processes: what they
     * announce is for whoever looks at the screen. */
    if (process_registry__current_context(NULL, NULL, 0, &gui_requested) != BRUCE_OK) gui_requested = true;
    message.duration_ms = duration_ms;
    message.gui_requested = gui_requested;
    message.session = process_registry__current_stdio_session();
    (void)xQueueOverwrite(queue, &message);

    vTaskDelay(pdMS_TO_TICKS(10));

    return BRUCE_OK;
}

bruce_result_t notification__push(const char *text, uint32_t duration_ms) {
    if (text == NULL || text[0] == '\0') return BRUCE_ERR_INVALID_ARGUMENT;
    return notification__post(&(bruce_notification_t){.text = text, .duration_ms = duration_ms});
}

bruce_result_t notification__dismiss(void) {
    QueueHandle_t queue = notification__ensure_queue();
    if (queue == NULL) return BRUCE_ERR_NO_MEMORY;
    notification__message_t message = {0};
    message.dismiss = true;
    (void)xQueueOverwrite(queue, &message);

    vTaskDelay(pdMS_TO_TICKS(10));

    return BRUCE_OK;
}

bruce_result_t notification__wait_request(bruce_notification_request_t *out_request, uint32_t timeout_ms) {
    if (out_request == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bool built_in = false;
    if (process_registry__current_context(&built_in, NULL, 0, NULL) != BRUCE_OK || !built_in) {
        return BRUCE_ERR_PERMISSION;
    }
    QueueHandle_t queue = notification__ensure_queue();
    if (queue == NULL) return BRUCE_ERR_NO_MEMORY;
    TickType_t ticks = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    if (xQueueReceive(queue, out_request, ticks) != pdTRUE) return BRUCE_ERR_TIMEOUT;
    return BRUCE_OK;
}
