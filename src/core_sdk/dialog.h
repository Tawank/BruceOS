#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/process.h"
#include "core_sdk/result.h"

/**
 * @brief Messages, menus, input dialogs, and text viewers.
 *
 * Not permission-gated. Rendering is chosen from the process's launch
 * context, never by an app-specific renderer.
 */

typedef enum {
    BRUCE_DIALOG_INFO,
    BRUCE_DIALOG_SUCCESS,
    BRUCE_DIALOG_WARNING,
    BRUCE_DIALOG_ERROR,
} bruce_dialog_kind_t;

typedef struct {
    const char *label;      /* Primary row text. */
    const char *value;      /* Stable action/identifier for the choice. */
    const char *icon_name;  /* Optional built-in icon name, drawn on GUI. */
    const char *right_text; /* Optional short GUI/terminal status text. */
    bool disabled;          /* Shown dimmed; still navigable, the caller refuses it. */
} bruce_dialog_choice_t;

/** Buffer size for an icon name, e.g. bruce_dialog_options_t.icon_for_path's out_icon. */
#define BRUCE_DIALOG_ICON_NAME_MAX 32

/**
 * @brief Performs one short, non-blocking unit of work while a choice dialog is open.
 *
 * Set @p out_complete to true when the operation has finished. Returning an
 * error closes the dialog and returns that error to the caller.
 */
typedef bruce_result_t (*bruce_dialog_poll_callback_t)(void *context, bool *out_complete);

/** @brief Releases work started for a polling choice dialog. */
typedef void (*bruce_dialog_cleanup_callback_t)(void *context);

/** How a GUI choice dialog sits on the screen. */
typedef enum {
    /* A panel over the screen. What dialog__choice() shows. */
    BRUCE_DIALOG_STYLE_POPUP,
    /* The whole screen, with a title bar on top and a footer bar below. */
    BRUCE_DIALOG_STYLE_FULLSCREEN,
    /* Inside the system window: the border and status bar (clock, battery,
     * status icons) the shell registers with dialog__set_window_renderer(),
     * so an app's menus look like the home screen's. Without a registered
     * window, FULLSCREEN. In a desktop's window (display__set_tiles()), which
     * has a frame already, only the content. */
    BRUCE_DIALOG_STYLE_WINDOW,
} bruce_dialog_style_t;

/** How a GUI choice dialog arranges its choices. */
typedef enum {
    BRUCE_DIALOG_LAYOUT_LIST, /* One row per choice: icon, label, right_text. */
    BRUCE_DIALOG_LAYOUT_GRID, /* Icon tiles with the label under each icon; a list where too small for them. */
} bruce_dialog_layout_t;

/**
 * @brief Options for dialog__choice_ex() and dialog__pick_file_ex().
 *
 * Zero is the default for every field, so set only what you need:
 *
 *     bruce_dialog_options_t options = {.style = BRUCE_DIALOG_STYLE_WINDOW, .layout = BRUCE_DIALOG_LAYOUT_GRID};
 *     dialog__choice_ex("Apps", NULL, choices, count, &selected, &options);
 *
 * Everything here is GUI only; a terminal dialog ignores it.
 */
typedef struct {
    bruce_dialog_style_t style;
    bruce_dialog_layout_t layout;

    /* GRID: columns; 0 picks 4, or more on a screen wide enough for them at full size.
     * Cells are sized by the width and keep their size down the screen: as many
     * rows show as fit, with the same gap between rows as between columns. */
    int grid_columns;
    /* GRID: show only the selected choice's label, once, under the grid. */
    bool grid_hide_labels;

    /* FULLSCREEN: short text right-aligned in the footer bar, e.g. free space. */
    const char *footer;

    /* Search: when `query` is set, a query line replaces `message` and the
     * choices are filtered, as the user types, to the ones whose label
     * contains it (ignoring case). `query` is a caller-owned buffer of
     * `query_size` bytes: pass it pre-filled to start filtered, and it holds
     * what the user typed when the dialog returns. `query_prompt` is shown
     * ahead of it (NULL: "Find: "). `*out_selected` is always an index into
     * the unfiltered `choices`. */
    char *query;
    size_t query_size;
    const char *query_prompt;

    /* Long press: SELECT held for half a second, or a finger held on a
     * choice, still returns BRUCE_OK with that choice, and sets
     * `*out_long_press` (when set) to whether it was a long press.
     * dialog__pick_file_ex(): a long press on a folder returns the folder
     * instead of opening it, and one on the `[..]` row returns the folder
     * being shown and sets `*out_parent_entry`. */
    bool long_press;
    bool *out_long_press;
    bool *out_parent_entry;

    /* Polling: `poll` runs at once and then every `poll_interval_ms` while
     * the dialog is open, and must not block. When it reports complete, the
     * dialog returns BRUCE_OK with `*out_poll_complete` true; a choice
     * returns BRUCE_OK with it false. `poll_cleanup`, when set, runs once
     * after the dialog returns, e.g. to stop a scan the user backed out of.
     * GUI only: a terminal dialog with `poll` set returns
     * BRUCE_ERR_INVALID_ARGUMENT. */
    bruce_dialog_poll_callback_t poll;
    void *poll_context;
    uint32_t poll_interval_ms;
    bruce_dialog_cleanup_callback_t poll_cleanup;
    bool *out_poll_complete;

    /* When set, a printable key the dialog has no use for closes it:
     * BRUCE_OK with the key in `*out_key` (0 when a choice was picked) and
     * the highlighted choice in `*out_selected`, e.g. to start a search. */
    int32_t *out_key;

    /* Keeps keys already queued instead of dropping them before the first
     * frame. Set it for one call that redraws the same dialog after the
     * process got the screen back (see display__await_redraw()), so a key
     * pressed meanwhile (e.g. the system menu's Back) still reaches it. */
    bool keep_input;

    /* dialog__pick_file_ex(): picks a row's icon instead of the default
     * (a per-extension icon for a file, "folder" for a folder). Called with
     * each real row's full path; writes the icon name into `out_icon` (a
     * BRUCE_DIALOG_ICON_NAME_MAX-byte buffer) and returns true, or returns
     * false for the default. */
    bool (*icon_for_path)(const char *path, bool is_directory, char *out_icon, size_t out_icon_size, void *context);
    void *icon_for_path_context;
} bruce_dialog_options_t;

/** `{.style = BRUCE_DIALOG_STYLE_WINDOW}`, shared so callers don't each
 * build a copy on their stack; use it through BRUCE_DIALOG_WINDOW. */
extern const bruce_dialog_options_t dialog__window_options;

/** Options for a dialog inside the system window, e.g. `dialog__choice_ex(..., BRUCE_DIALOG_WINDOW)`. */
#define BRUCE_DIALOG_WINDOW (&dialog__window_options)

/**
 * @brief Shows a simple modal message dialog.
 *
 * Dialog APIs return BRUCE_OK or BRUCE_ERR_CANCELLED, BRUCE_ERR_BUSY,
 * BRUCE_ERR_INVALID_ARGUMENT, or another BRUCE_ERR_* result.
 *
 * @param kind Message severity/style.
 * @param title Optional short title shown at the top of the dialog.
 * @param message Body text shown in the dialog.
 */
bruce_result_t dialog__message(bruce_dialog_kind_t kind, const char *title, const char *message);

/**
 * @brief Draws a message dialog like dialog__message(), but returns
 * immediately instead of waiting for a keypress.
 *
 * For a slow blocking call (opening an archive, starting a scan, ...) with
 * no natural point to update or poll a status from: draws this once so the
 * screen isn't left looking frozen for that whole stretch, then the caller
 * does its blocking work. Nothing needs to dismiss it afterward -- the
 * caller's next dialog__* call (an error message, a result list, ...)
 * repaints the full screen anyway, replacing it.
 *
 * @param kind Message severity/style.
 * @param title Optional short title shown at the top of the dialog.
 * @param message Body text shown in the dialog.
 */
bruce_result_t dialog__message_show(bruce_dialog_kind_t kind, const char *title, const char *message);

/**
 * @brief Shows a choice-list dialog and waits for a selection.
 *
 * `*out_selected` also seeds which row starts highlighted, and (GUI only) is
 * left holding whichever row was highlighted when the dialog returns
 * BRUCE_ERR_CANCELLED too, not just on BRUCE_OK - so a caller that redraws
 * the same list after a cancel (e.g. one it determines was a spurious loss
 * of foreground rather than a real Back/Esc) can pass it straight back in
 * to keep the same row highlighted instead of resetting to the top.
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param message Optional single line above the choice list. Avoid embedded line breaks.
 * @param choices Choices to list.
 * @param choice_count Number of entries in choices.
 * @param out_selected Receives the index of the selected (or last highlighted) choice.
 */
bruce_result_t dialog__choice(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected
);

/**
 * @brief dialog__choice() with options: style, grid layout, search, long press, polling.
 *
 * See bruce_dialog_options_t. NULL options is dialog__choice().
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param message Optional single line above the choices. Avoid embedded line breaks.
 * @param choices Choices to show.
 * @param choice_count Number of entries in choices.
 * @param out_selected Receives the index of the selected (or last highlighted) choice.
 * @param options Options, or NULL.
 */
bruce_result_t dialog__choice_ex(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected, const bruce_dialog_options_t *options
);

/**
 * @brief Lets the user reorder a list, then save the new order or cancel.
 *
 * The rows show in `order` under a "Save" row. SELECT picks a row up, or
 * puts it down so another can be picked; while one is picked up, UP/DOWN
 * move it through the list. With touch, a tap picks a row up and a tap on
 * another row moves the picked-up one there. "Save" returns BRUCE_OK with the
 * new order in `order`; Back returns BRUCE_ERR_CANCELLED and leaves `order`
 * as it was. On a terminal, picking a row offers Move up and Move down.
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param choices Rows to reorder; their label and icon are shown, value is unused.
 * @param choice_count Number of entries in choices.
 * @param order `choice_count` indices into choices, in the order the rows show
 *              (fill it 0..choice_count-1 to start as given); holds the new
 *              order on BRUCE_OK.
 * @param picked_up Index into choices of the row to start picked up, or
 *                  choice_count to start with none.
 * @param options Options, or NULL; uses `style` and `keep_input`.
 */
bruce_result_t dialog__reorder(
    const char *title, const bruce_dialog_choice_t *choices, size_t choice_count, size_t *order, size_t picked_up,
    const bruce_dialog_options_t *options
);

/**
 * @brief Opens a file/directory picker.
 *
 * `title`, if non-NULL/non-empty, is shown in the GUI picker's top bar
 * ahead of the current directory, e.g. "NES - /" or "Filemanager - /roms"
 * (NULL/"" shows just the directory). Ignored on non-GUI/terminal picks.
 *
 * @param initial_path Directory the picker starts browsing from.
 * @param extension_filter Optional ending a shown file must have, e.g. ".sub", or several separated by commas, e.g. ".sub,.ir".
 * @param out_path Receives the picked file/directory path.
 * @param out_path_size Size of out_path in bytes.
 * @param title Optional short title shown ahead of the current directory in the GUI picker.
 */
bruce_result_t dialog__pick_file(
    const char *initial_path, const char *extension_filter, char *out_path, size_t out_path_size,
    const char *title
);

/**
 * @brief dialog__pick_file() with options.
 *
 * Uses `style`, `long_press` (with `out_long_press`/`out_parent_entry`),
 * `keep_input` and `icon_for_path` from bruce_dialog_options_t; the footer
 * shows the volume's used and total space. NULL options is
 * dialog__pick_file().
 *
 * @param initial_path Directory the picker starts browsing from.
 * @param extension_filter Optional ending a shown file must have, e.g. ".sub", or several separated by commas, e.g. ".sub,.ir".
 * @param out_path Receives the picked file/directory path.
 * @param out_path_size Size of out_path in bytes.
 * @param title Optional short title shown ahead of the current directory in the GUI picker.
 * @param options Options, or NULL.
 */
bruce_result_t dialog__pick_file_ex(
    const char *initial_path, const char *extension_filter, char *out_path, size_t out_path_size,
    const char *title, const bruce_dialog_options_t *options
);

/**
 * @brief Draws part of the system window.
 *
 * See bruce_dialog_window_renderer_t.
 */
typedef void (*bruce_dialog_window_draw_fn_t)(void *context);

/**
 * @brief The system window: the frame BRUCE_DIALOG_STYLE_WINDOW dialogs and
 * dialog__draw_window() draw around their content.
 *
 * Core doesn't own its look: the shell (bruce_launcher) registers it at GUI
 * startup with dialog__set_window_renderer().
 */
typedef struct {
    /* Space to reserve around the content for the border/status bar, at
     * a UI scale of 1: dialogs multiply it, and text_size, by
     * display__ui_scale(), so the frame must draw at that scale too. */
    int padding_top;
    int padding_right;
    int padding_bottom;
    int padding_left;
    /* Top space to reserve instead in a quarter-screen preview tile, where the
     * frame draws its compact form; the other sides get none there. Not
     * scaled: a preview tile always draws at 1x. */
    int compact_padding_top;
    /* Font size window content should use; <= 0 falls back to 1. */
    int text_size;
    /* Paints the full window frame. Called once per dialog, before its
     * content is first drawn, inside an active frame. */
    bruce_dialog_window_draw_fn_t draw_border;
    /* Repaints just the live parts (e.g. clock/battery). Called right after
     * draw_border and then again every status_refresh_interval_ms while the
     * dialog stays open. May be NULL. */
    bruce_dialog_window_draw_fn_t draw_status;
    uint32_t status_refresh_interval_ms;
} bruce_dialog_window_renderer_t;

/**
 * @brief Registers the system window.
 *
 * The struct is copied, so it may be stack-allocated. Pass NULL to clear a
 * previously registered renderer.
 *
 * @param renderer Window renderer to register, or NULL to clear it.
 * @param context Opaque pointer passed back to the renderer's draw callbacks.
 */
void dialog__set_window_renderer(const bruce_dialog_window_renderer_t *renderer, void *context);

typedef struct {
    /* The area inside the window frame, in viewport coordinates. */
    int x, y, width, height;
    /* Redraw this often to keep the clock and status icons current; 0 = no need. */
    uint32_t refresh_interval_ms;
} bruce_dialog_window_area_t;

/**
 * @brief Draws the system window for an app that draws its own screen.
 *
 * The same border and status bar (clock, battery, status icons) that a
 * BRUCE_DIALOG_STYLE_WINDOW dialog shows; a preview tile gets its compact
 * form. Without a registered window, or in a desktop's window, it clears
 * the viewport and the area is all of it. Call it between display__begin_frame() and display__present(),
 * then draw inside the area.
 *
 * @param out_area Receives the area inside the frame and the refresh interval.
 */
bruce_result_t dialog__draw_window(bruce_dialog_window_area_t *out_area);

/**
 * @brief Text input dialog accepting printable ASCII characters and space.
 *
 * On devices with a keyboard there is no on-screen keyboard: keys type,
 * Enter or Select confirms, Esc cancels (as in dialog__hex_input() and
 * dialog__number_input()).
 *
 * Fills the caller-owned buffer with the entered string (NUL-terminated,
 * truncated to buffer_size - 1), and returns BRUCE_OK or
 * BRUCE_ERR_CANCELLED.
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param prompt Optional short prompt shown at the top of the dialog.
 * @param initial_text Optional pre-filled text, or NULL.
 * @param mask_input Hides typed characters on GUI (useful for passwords) and disables terminal echo on CLI.
 * @param buffer Caller-owned buffer to receive the entered text.
 * @param buffer_size Size of buffer in bytes.
 */
bruce_result_t dialog__text_input(
    const char *title, const char *prompt, const char *initial_text, bool mask_input, char *buffer,
    size_t buffer_size
);

/**
 * @brief Text input dialog accepting only 0-9, A-F, a-f.
 *
 * Fills the caller-owned buffer with the entered string (NUL-terminated,
 * truncated to buffer_size - 1), and returns BRUCE_OK or
 * BRUCE_ERR_CANCELLED.
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param prompt Optional short prompt shown at the top of the dialog.
 * @param initial_text Optional pre-filled text, or NULL.
 * @param buffer Caller-owned buffer to receive the entered text.
 * @param buffer_size Size of buffer in bytes.
 */
bruce_result_t dialog__hex_input(
    const char *title, const char *prompt, const char *initial_text, char *buffer, size_t buffer_size
);

/**
 * @brief Text input dialog accepting only 0-9 and at most one '.' or '-'.
 *
 * Fills the caller-owned buffer with the entered string (NUL-terminated,
 * truncated to buffer_size - 1), and returns BRUCE_OK or
 * BRUCE_ERR_CANCELLED.
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param prompt Optional short prompt shown at the top of the dialog.
 * @param initial_text Optional pre-filled text, or NULL.
 * @param buffer Caller-owned buffer to receive the entered text.
 * @param buffer_size Size of buffer in bytes.
 */
bruce_result_t dialog__number_input(
    const char *title, const char *prompt, const char *initial_text, char *buffer, size_t buffer_size
);

/**
 * @brief Duration picker (HH:MM:SS, hours 0-99) for a timer.
 *
 * Arrow keys move between fields and change the focused value directly.
 * With only PREV/NEXT/SELECT, PREV/NEXT jump between fields and OK, and
 * SELECT toggles editing the focused field, during which PREV/NEXT change
 * its value. GUI only; returns BRUCE_ERR_UNSUPPORTED for a terminal caller.
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param seconds In: initial duration in seconds. Out: the chosen duration.
 * @return BRUCE_OK, or BRUCE_ERR_CANCELLED if dismissed.
 * @note Built-in modules only; not exported to ELF.
 */
bruce_result_t dialog__duration_input(const char *title, uint32_t *seconds);

/**
 * @brief Time-of-day picker (HH:MM, hours 0-23) for an alarm.
 *
 * Navigates exactly like dialog__duration_input().
 *
 * @param title Optional short title shown at the top of the dialog.
 * @param seconds In: initial seconds since midnight. Out: the chosen time.
 * @return BRUCE_OK, or BRUCE_ERR_CANCELLED if dismissed.
 * @note Built-in modules only; not exported to ELF.
 */
bruce_result_t dialog__time_of_day_input(const char *title, uint32_t *seconds);

/**
 * @brief Opens a scrollable text viewer dialog.
 *
 * @param title Optional short title shown at the top of the viewer.
 * @param text Text to display.
 * @param out_viewer Receives the new viewer's id.
 */
bruce_result_t dialog__create_text_viewer(const char *title, const char *text, bruce_viewer_id_t *out_viewer);

/**
 * @brief Replaces the text shown in an open viewer.
 *
 * @param viewer Viewer to update.
 * @param text New text to display.
 */
bruce_result_t dialog__viewer_set_text(bruce_viewer_id_t viewer, const char *text);

/**
 * @brief Sets the GUI body font multiplier (1..8) and redraws the viewer.
 *
 * @param viewer Viewer to update.
 * @param text_size New font size multiplier (1..8).
 */
bruce_result_t dialog__viewer_set_text_size(bruce_viewer_id_t viewer, int text_size);

/**
 * @brief Scrolls an open viewer by a number of lines.
 *
 * @param viewer Viewer to scroll.
 * @param lines Number of lines to scroll by (negative scrolls up).
 */
bruce_result_t dialog__viewer_scroll(bruce_viewer_id_t viewer, int lines);

/**
 * @brief Closes an open text viewer.
 *
 * @param viewer Viewer to close.
 */
bruce_result_t dialog__viewer_close(bruce_viewer_id_t viewer);
