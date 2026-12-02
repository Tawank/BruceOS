#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"
#include "core_sdk/stdio.h"

/**
 * @brief On-screen notifications.
 */

#define BRUCE_NOTIFICATION_TEXT_MAX 96
#define BRUCE_NOTIFICATION_TITLE_MAX 32
#define BRUCE_NOTIFICATION_ICON_MAX 32
#define BRUCE_NOTIFICATION_DURATION_MIN_MS 250u
#define BRUCE_NOTIFICATION_DURATION_MAX_MS 30000u

/** @brief A notification with a title and an icon; see notification__post(). */
typedef struct {
    const char *icon;  /**< A built-in icon's name (icon__get(), e.g. "phone"), or NULL for none. */
    const char *title; /**< Shown bold over the text, e.g. "Missed call"; NULL for none. */
    const char *text;  /**< What happened, e.g. the caller's number; NULL for none. */
    uint32_t duration_ms;
} bruce_notification_t;

/**
 * @brief Shows or replaces the global transient notification.
 *
 * Text is copied before return. Duration is clamped to the public minimum
 * and maximum. This is a fire-and-forget request: it is queued for
 * whatever is currently consuming notification__wait_request() below
 * (normally modules/notification_service) and always returns BRUCE_OK,
 * whether or not anything is listening yet. Only the single latest unread
 * push/dismiss is kept -- an older one still unread is replaced, not
 * queued behind it.
 *
 * Callers don't choose or need to know how the notification will be shown:
 * whether the calling process was launched with GUI interaction (see
 * core_sdk/runtime.h's runtime__is_gui_requested()) is captured here, at push
 * time, and travels with the request so the consumer can render a GUI
 * banner or print a console line as appropriate -- see
 * notification__wait_request(). Pushes from Core's own tasks, which aren't
 * processes (e.g. a new text message), always show as a banner.
 *
 * @param text Notification text (copied before return).
 * @param duration_ms How long to show it, clamped to BRUCE_NOTIFICATION_DURATION_MIN/MAX_MS.
 */
bruce_result_t notification__push(const char *text, uint32_t duration_ms);

/**
 * @brief Shows or replaces the notification, with a title and an icon.
 *
 * As notification__push(), which is this without them. A banner shows the
 * icon, the title in bold and the text under it; a console line is
 * "title: text".
 *
 * @return BRUCE_ERR_INVALID_ARGUMENT when it has neither title nor text, or
 *         one is too long (BRUCE_NOTIFICATION_TITLE_MAX, _TEXT_MAX, _ICON_MAX
 *         with the terminator).
 */
bruce_result_t notification__post(const bruce_notification_t *notification);

/** @brief Dismisses the current notification. This operation is idempotent. */
bruce_result_t notification__dismiss(void);

/** @brief A request notification__wait_request() hands over. */
typedef struct {
    bool dismiss; /**< A dismiss; the fields below are a push's. */
    char icon[BRUCE_NOTIFICATION_ICON_MAX];   /**< "" for none. */
    char title[BRUCE_NOTIFICATION_TITLE_MAX]; /**< "" for none. */
    char text[BRUCE_NOTIFICATION_TEXT_MAX];   /**< "" for none. */
    uint32_t duration_ms;
    bool gui_requested; /**< Whether the pushing process wanted GUI interaction. */
    bruce_stdio_session_t session; /**< The pushing process's routed stdio session, or BRUCE_STDIO_SESSION_INVALID. */
} bruce_notification_request_t;

/**
 * @brief Waits for the next notification change.
 *
 * Blocks up to `timeout_ms` (UINT32_MAX blocks forever) for the next push
 * or dismiss and copies it into `out_request`. Returns BRUCE_ERR_TIMEOUT if
 * nothing arrived in time.
 *
 * This is the hand-off point for whatever process renders notifications --
 * normally modules/notification_service, which uses `gui_requested` to
 * choose between a GUI banner (display__overlay_*) and a console line
 * (stdio__write_to(session, ...) -- not stdio__write()/stdio__printf(),
 * since the consumer's own routed session, if any, is unrelated to the
 * pusher's), so nothing about rendering is special-cased in Core. A user
 * who wants a different notification UI does not need this function at
 * all: they can just call display__overlay_create() directly from their
 * own app instead of going through notification__push().
 *
 * @param out_request Receives the request.
 * @param timeout_ms Time to wait for the next request, in milliseconds (UINT32_MAX blocks forever).
 * @permission built-in only (external callers get BRUCE_ERR_PERMISSION)
 */
bruce_result_t notification__wait_request(bruce_notification_request_t *out_request, uint32_t timeout_ms);
