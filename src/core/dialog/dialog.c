#include "dialog.h"
#include "dialog_choice.h"
#include "dialog_gui_common.h"
#include "dialog_input.h"
#include "dialog_time.h"
#include "dialog_internal.h"
#include "dialog_message.h"
#include "dialog_pick_file.h"
#include "dialog_term.h"

#include "core/process/process.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/result.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Test provider hooks (see core/dialog/dialog.h)                             */
/* -------------------------------------------------------------------------- */

static dialog__test_choice_provider_t s_test_choice_provider;
static dialog__test_input_provider_t s_test_input_provider;
static dialog__test_pick_file_provider_t s_test_pick_file_provider;
static bool s_last_call_was_gui;

void dialog__test_set_choice_provider(dialog__test_choice_provider_t provider) {
    s_test_choice_provider = provider;
}

void dialog__test_set_input_provider(dialog__test_input_provider_t provider) {
    s_test_input_provider = provider;
}

void dialog__test_set_pick_file_provider(dialog__test_pick_file_provider_t provider) {
    s_test_pick_file_provider = provider;
}

bool dialog__test_last_call_was_gui(void) { return s_last_call_was_gui; }

/* -------------------------------------------------------------------------- */
/* Renderer selection                                                         */
/* -------------------------------------------------------------------------- */

/* Declared in dialog_internal.h -- dialog_viewer.c's own public API entry
 * points share this same GUI-or-terminal decision, so they call these two
 * instead of duplicating the process_registry__current_context() lookup and
 * the s_last_call_was_gui bookkeeping below. */
bool dialog__current_process_wants_gui(void) {
    bool gui_requested = false;
    (void)process_registry__current_context(NULL, NULL, 0, &gui_requested);
    return gui_requested;
}

void dialog__note_last_call_was_gui(bool gui) { s_last_call_was_gui = gui; }

/* -------------------------------------------------------------------------- */
/* Public API                                                                 */
/* -------------------------------------------------------------------------- */

bruce_result_t dialog__message(bruce_dialog_kind_t kind, const char *title, const char *message) {
    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    if (gui) { return dialog__gui_message(kind, title, message); }
    return dialog__term_message(kind, title, message);
}

bruce_result_t dialog__message_show(bruce_dialog_kind_t kind, const char *title, const char *message) {
    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    if (gui) { return dialog__gui_message_show(kind, title, message); }
    return dialog__term_message(kind, title, message);
}

bruce_result_t dialog__choice(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected
) {
    return dialog__choice_ex(title, message, choices, choice_count, out_selected, NULL);
}

bruce_result_t dialog__choice_ex(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected, const bruce_dialog_options_t *options
) {
    if (choices == NULL || choice_count == 0 || out_selected == NULL) { return BRUCE_ERR_INVALID_ARGUMENT; }
    bool polling = options != NULL && options->poll != NULL;
    if (polling) {
        if (options->poll_interval_ms == 0 || options->out_poll_complete == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
        *options->out_poll_complete = false;
    }
    if (options != NULL && options->query != NULL && options->query_size == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (options != NULL && options->out_key != NULL) *options->out_key = 0;
    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    bruce_result_t result;
    if (s_test_choice_provider != NULL) {
        result = s_test_choice_provider(title, message, choices, choice_count, out_selected);
    } else if (gui) {
        result = dialog__gui_choice(title, message, choices, choice_count, out_selected, options);
    } else if (polling) {
        result = BRUCE_ERR_INVALID_ARGUMENT;
    } else {
        /* The terminal has no live filter: a search lists every choice. */
        bool search = options != NULL && options->query != NULL;
        result = dialog__term_choice(title, search ? NULL : message, choices, choice_count, out_selected);
    }
    if (polling && options->poll_cleanup != NULL) options->poll_cleanup(options->poll_context);
    return result;
}

/* dialog__reorder() on a terminal: pick a row, then move it up or down. */
static bruce_result_t dialog__term_reorder(
    const char *title, const bruce_dialog_choice_t *choices, size_t choice_count, size_t *order
) {
    size_t *working = (size_t *)malloc(choice_count * sizeof(*working));
    bruce_dialog_choice_t *rows = (bruce_dialog_choice_t *)malloc((choice_count + 1) * sizeof(*rows));
    if (working == NULL || rows == NULL) {
        free(working);
        free(rows);
        return BRUCE_ERR_NO_MEMORY;
    }
    memcpy(working, order, choice_count * sizeof(*working));
    static const bruce_dialog_choice_t s_moves[] = {
        {.label = "Move up", .value = "up"},
        {.label = "Move down", .value = "down"},
    };
    bruce_result_t result;
    size_t picked = 1;
    for (;;) {
        rows[0] = (bruce_dialog_choice_t){.label = "Save", .value = "save"};
        for (size_t i = 0; i < choice_count; ++i) rows[i + 1] = choices[working[i]];
        result = dialog__term_choice(title, NULL, rows, choice_count + 1, &picked);
        if (result != BRUCE_OK) break;
        if (picked == 0) {
            memcpy(order, working, choice_count * sizeof(*order));
            break;
        }
        size_t move = 0;
        result = dialog__term_choice(rows[picked].label, NULL, s_moves, 2, &move);
        if (result == BRUCE_ERR_CANCELLED) continue;
        if (result != BRUCE_OK) break;
        size_t at = picked - 1;
        size_t to = move == 0 ? (at > 0 ? at - 1 : at) : (at + 1 < choice_count ? at + 1 : at);
        size_t moved = working[at];
        working[at] = working[to];
        working[to] = moved;
        picked = to + 1;
    }
    free(working);
    free(rows);
    return result;
}

bruce_result_t dialog__reorder(
    const char *title, const bruce_dialog_choice_t *choices, size_t choice_count, size_t *order, size_t picked_up,
    const bruce_dialog_options_t *options
) {
    if (choices == NULL || choice_count == 0 || order == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < choice_count; ++i) {
        if (order[i] >= choice_count) return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;
    if (gui) return dialog__gui_reorder(title, choices, choice_count, order, picked_up, options);
    return dialog__term_reorder(title, choices, choice_count, order);
}

bruce_result_t dialog__pick_file(
    const char *initial_path, const char *extension_filter, char *out_path, size_t out_path_size,
    const char *title
) {
    return dialog__pick_file_ex(initial_path, extension_filter, out_path, out_path_size, title, NULL);
}

bruce_result_t dialog__pick_file_ex(
    const char *initial_path, const char *extension_filter, char *out_path, size_t out_path_size,
    const char *title, const bruce_dialog_options_t *options
) {
    if (out_path == NULL || out_path_size == 0) { return BRUCE_ERR_INVALID_ARGUMENT; }

    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    if (s_test_pick_file_provider != NULL) {
        return s_test_pick_file_provider(initial_path, extension_filter, out_path, out_path_size);
    }

    if (gui) {
        return dialog__gui_pick_file(initial_path, extension_filter, out_path, out_path_size, title, options);
    }
    return dialog__term_pick_file(initial_path, extension_filter, out_path, out_path_size);
}

bruce_result_t dialog__text_input(
    const char *title, const char *prompt, const char *initial_text, bool mask_input, char *buffer,
    size_t buffer_size
) {
    if (buffer == NULL || buffer_size == 0) { return BRUCE_ERR_INVALID_ARGUMENT; }

    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    if (s_test_input_provider != NULL) {
        return s_test_input_provider(title, prompt, initial_text, mask_input, buffer, buffer_size);
    }

    if (gui) {
        return dialog__input_gui_run(
            title, prompt, initial_text, mask_input, buffer, buffer_size, DIALOG__INPUT_TEXT
        );
    }
    return dialog__term_input(title, prompt, initial_text, mask_input, buffer, buffer_size, NULL);
}

bruce_result_t dialog__hex_input(
    const char *title, const char *prompt, const char *initial_text, char *buffer, size_t buffer_size
) {
    if (buffer == NULL || buffer_size == 0) { return BRUCE_ERR_INVALID_ARGUMENT; }

    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    if (s_test_input_provider != NULL) {
        return s_test_input_provider(title, prompt, initial_text, false, buffer, buffer_size);
    }

    if (gui) {
        return dialog__input_gui_run(
            title, prompt, initial_text, false, buffer, buffer_size, DIALOG__INPUT_HEX
        );
    }
    return dialog__term_input(title, prompt, initial_text, false, buffer, buffer_size, dialog__validate_hex);
}

bruce_result_t dialog__number_input(
    const char *title, const char *prompt, const char *initial_text, char *buffer, size_t buffer_size
) {
    if (buffer == NULL || buffer_size == 0) { return BRUCE_ERR_INVALID_ARGUMENT; }

    bool gui = dialog__current_process_wants_gui();
    s_last_call_was_gui = gui;

    if (s_test_input_provider != NULL) {
        return s_test_input_provider(title, prompt, initial_text, false, buffer, buffer_size);
    }

    if (gui) {
        return dialog__input_gui_run(
            title, prompt, initial_text, false, buffer, buffer_size, DIALOG__INPUT_NUMBER
        );
    }
    return dialog__term_input(
        title, prompt, initial_text, false, buffer, buffer_size, dialog__validate_number
    );
}

bruce_result_t dialog__duration_input(const char *title, uint32_t *seconds) {
    if (seconds == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    s_last_call_was_gui = dialog__current_process_wants_gui();
    if (!s_last_call_was_gui) return BRUCE_ERR_UNSUPPORTED;
    return dialog__time_gui_run(title, true, 99, seconds);
}

bruce_result_t dialog__time_of_day_input(const char *title, uint32_t *seconds) {
    if (seconds == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    s_last_call_was_gui = dialog__current_process_wants_gui();
    if (!s_last_call_was_gui) return BRUCE_ERR_UNSUPPORTED;
    return dialog__time_gui_run(title, false, 23, seconds);
}
