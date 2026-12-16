#pragma once

/* The GUI choice dialog behind dialog__choice_ex() and the file picker
 * (dialog_pick_file.c): a list or a grid, in a popup, full screen or the
 * system window, with optional search, long press and polling -- see
 * bruce_dialog_options_t in core_sdk/dialog.h. dialog.c dispatches to it
 * when the calling process asked for GUI=1. */

#include <stddef.h>

#include "core_sdk/dialog.h"
#include "core_sdk/result.h"

bruce_result_t dialog__gui_choice(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected, const bruce_dialog_options_t *options
);

/* dialog__reorder()'s GUI: the same list, under a "Save" row. `order` and
 * `picked_up` are as dialog__reorder() documents, already validated. */
bruce_result_t dialog__gui_reorder(
    const char *title, const bruce_dialog_choice_t *choices, size_t choice_count, size_t *order, size_t picked_up,
    const bruce_dialog_options_t *options
);
