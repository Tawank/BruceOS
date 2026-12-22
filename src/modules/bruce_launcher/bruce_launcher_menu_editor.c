#include "bruce_launcher_menu_editor.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/icon.h"
#include "core_sdk/launcher.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"

/* A menu's address in the tree, as launcher__tree_*() expects it: a chain
 * of submenu labels from the root, root itself when depth == 0. */
typedef struct {
    char labels[BRUCE_LAUNCHER_TREE_MAX_DEPTH][BRUCE_LAUNCHER_ENTRY_LABEL_MAX];
    size_t depth;
} bruce_launcher_menu_editor__path_t;

/* The entry a pending "Move to..." is relocating, and where it started --
 * active == false means no move is in progress and the browser behaves
 * normally. */
typedef struct {
    bool active;
    bruce_launcher_menu_editor__path_t path;
    size_t index;
    char label[BRUCE_LAUNCHER_ENTRY_LABEL_MAX];
} bruce_launcher_menu_editor__move_t;

/* Text buffers and an action sheet for the helpers below, on the heap like
 * path/move in bruce_launcher_menu_editor__run(): these helpers run deep
 * under bruce_launcher's 4 KB default stack and call dialogs themselves. */
typedef struct {
    char label[BRUCE_LAUNCHER_ENTRY_LABEL_MAX];
    char command[BRUCE_LAUNCHER_ENTRY_COMMAND_MAX];
    char icon_name[BRUCE_ICON_NAME_MAX];
    char message[BRUCE_LAUNCHER_ENTRY_LABEL_MAX + 32];
    bruce_dialog_choice_t choices[8];
} bruce_launcher_menu_editor__scratch_t;

static void bruce_launcher_menu_editor__path_ptrs(
    const bruce_launcher_menu_editor__path_t *path, const char *out[BRUCE_LAUNCHER_TREE_MAX_DEPTH]
) {
    for (size_t i = 0; i < path->depth; ++i) out[i] = path->labels[i];
}

static bruce_result_t bruce_launcher_menu_editor__add_command(const char *const *path_ptrs, size_t depth) {
    bruce_launcher_menu_editor__scratch_t *t = memory__calloc(1, sizeof(*t));
    if (t == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = BRUCE_ERR_CANCELLED;
    if (dialog__text_input("Add entry", "Label", "", false, t->label, sizeof(t->label)) == BRUCE_OK &&
        t->label[0] != '\0' &&
        dialog__text_input("Add entry", "Command to launch", "", false, t->command, sizeof(t->command)) == BRUCE_OK &&
        t->command[0] != '\0') {
        (void)icon__pick("Icon (optional)", NULL, true, t->icon_name, sizeof(t->icon_name));
        result = launcher__tree_add_command(path_ptrs, depth, t->label, t->icon_name, t->command);
    }
    memory__free(t);
    return result;
}

static bruce_result_t bruce_launcher_menu_editor__add_submenu(const char *const *path_ptrs, size_t depth) {
    bruce_launcher_menu_editor__scratch_t *t = memory__calloc(1, sizeof(*t));
    if (t == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = BRUCE_ERR_CANCELLED;
    if (dialog__text_input("Add submenu", "Label", "", false, t->label, sizeof(t->label)) == BRUCE_OK &&
        t->label[0] != '\0') {
        (void)icon__pick("Icon (optional)", NULL, true, t->icon_name, sizeof(t->icon_name));
        result = launcher__tree_add_submenu(path_ptrs, depth, t->label, t->icon_name);
    }
    memory__free(t);
    return result;
}

/* Shared action sheet. Open and Move are offered in the full editor, where
 * the caller can browse their destinations. */
static bruce_result_t bruce_launcher_menu_editor__entry_actions_in(
    bruce_launcher_menu_editor__scratch_t *t, const char *const *path, size_t depth, size_t index,
    const bruce_launcher_tree_entry_t *entry, size_t entry_count, bool *out_start_move, bool *out_open,
    bool *out_start_reorder
) {
    bruce_dialog_choice_t *choices = t->choices;
    size_t n = 0;
    size_t open_index = n;
    if (entry->is_submenu && out_open != NULL) choices[n++] = (bruce_dialog_choice_t){.label = "Open", .value = "open"};
    bool has_reorder = entry_count > 1;
    size_t reorder_index = n;
    if (has_reorder) choices[n++] = (bruce_dialog_choice_t){.label = "Reorder", .value = "reorder"};
    size_t rename_index = n;
    choices[n++] = (bruce_dialog_choice_t){.label = "Rename", .value = "rename"};
    size_t command_index = n;
    if (!entry->is_submenu) choices[n++] = (bruce_dialog_choice_t){.label = "Edit command", .value = "command"};
    size_t icon_index = n;
    choices[n++] = (bruce_dialog_choice_t){.label = "Change icon", .value = "icon"};
    size_t move_to_index = n;
    if (out_start_move != NULL) choices[n++] = (bruce_dialog_choice_t){.label = "Move to...", .value = "move_to"};
    size_t delete_index = n;
    choices[n++] = (bruce_dialog_choice_t){.label = "Delete", .value = "delete"};
    size_t back_index = n;
    choices[n++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};

    size_t selected = 0;
    bruce_result_t result = dialog__choice_ex(entry->label, NULL, choices, n, &selected, BRUCE_DIALOG_WINDOW);
    if (result != BRUCE_OK) return result;
    if (selected == back_index) return BRUCE_ERR_CANCELLED;

    if (entry->is_submenu && out_open != NULL && selected == open_index) {
        *out_open = true;
        return BRUCE_OK;
    }
    if (has_reorder && selected == reorder_index) {
        *out_start_reorder = true;
        return BRUCE_OK;
    }

    if (selected == rename_index) {
        char *new_label = t->label;
        if (dialog__text_input("Rename", "Entry label", entry->label, false, new_label, sizeof(t->label)) !=
                BRUCE_OK ||
            new_label[0] == '\0') {
            return BRUCE_ERR_CANCELLED;
        }
        return launcher__tree_rename(path, depth, index, new_label);
    }
    if (!entry->is_submenu && selected == command_index) {
        char *command = t->command;
        if (dialog__text_input("Edit command", "Command to launch", entry->command, false, command, sizeof(t->command)) !=
                BRUCE_OK ||
            command[0] == '\0') {
            return BRUCE_ERR_CANCELLED;
        }
        return launcher__tree_set_command(path, depth, index, command);
    }
    if (selected == icon_index) {
        char *icon_name = t->icon_name;
        if (icon__pick("Change icon", entry->icon_name, true, icon_name, sizeof(t->icon_name)) != BRUCE_OK) {
            return BRUCE_ERR_CANCELLED;
        }
        return launcher__tree_set_icon(path, depth, index, icon_name);
    }
    if (out_start_move != NULL && selected == move_to_index) {
        *out_start_move = true;
        return BRUCE_OK;
    }
    if (selected == delete_index) {
        char *message = t->message;
        if (entry->is_submenu) snprintf(message, sizeof(t->message), "Delete \"%s\" and everything in it?", entry->label);
        else snprintf(message, sizeof(t->message), "Delete \"%s\"?", entry->label);
        bruce_dialog_choice_t confirm_choices[2] = {
            {.label = "Delete", .value = "delete"},
            {.label = "Cancel", .value = "cancel"},
        };
        size_t confirm_selected = 1;
        bruce_result_t confirm_result =
            dialog__choice_ex("Delete entry", message, confirm_choices, 2, &confirm_selected, BRUCE_DIALOG_WINDOW);
        if (confirm_result != BRUCE_OK || confirm_selected != 0) return BRUCE_ERR_CANCELLED;
        return launcher__tree_delete(path, depth, index);
    }
    return BRUCE_OK;
}

/* entry_actions_in() with its buffers on the heap. */
static bruce_result_t bruce_launcher_menu_editor__entry_actions(
    const char *const *path, size_t depth, size_t index, const bruce_launcher_tree_entry_t *entry,
    size_t entry_count, bool *out_start_move, bool *out_open, bool *out_start_reorder
) {
    if (out_start_move != NULL) *out_start_move = false;
    if (out_open != NULL) *out_open = false;
    *out_start_reorder = false;
    bruce_launcher_menu_editor__scratch_t *t = memory__calloc(1, sizeof(*t));
    if (t == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = bruce_launcher_menu_editor__entry_actions_in(
        t, path, depth, index, entry, entry_count, out_start_move, out_open, out_start_reorder
    );
    memory__free(t);
    return result;
}

/* Lets the user reorder the menu at `path`, starting with `index` picked up,
 * and saves the new order. `*out_next_selected` gets where that entry ended up. */
static bruce_result_t bruce_launcher_menu_editor__reorder(
    const char *const *path, size_t depth, const bruce_launcher_tree_entry_t *entries, size_t count,
    size_t index, size_t *out_next_selected
) {
    *out_next_selected = index;
    bruce_dialog_choice_t *choices = memory__calloc(count, sizeof(*choices));
    size_t *order = memory__calloc(count, sizeof(*order));
    if (choices == NULL || order == NULL) {
        memory__free(choices);
        memory__free(order);
        return BRUCE_ERR_NO_MEMORY;
    }
    for (size_t i = 0; i < count; ++i) {
        choices[i] = (bruce_dialog_choice_t){
            .label = entries[i].label,
            .value = entries[i].label,
            .icon_name = entries[i].icon_name[0] != '\0' ? entries[i].icon_name : NULL,
        };
        order[i] = i;
    }
    /* The Save row may have scrolled off the top: say where it is. */
    bruce_result_t result =
        dialog__reorder("Reorder - Save is at the top", choices, count, order, index, BRUCE_DIALOG_WINDOW);
    bool changed = false;
    for (size_t i = 0; result == BRUCE_OK && i < count; ++i) {
        if (order[i] != i) changed = true;
        if (order[i] == index) *out_next_selected = i;
    }
    if (result == BRUCE_OK) {
        result = changed ? launcher__tree_reorder(path, depth, order, count) : BRUCE_ERR_CANCELLED;
    }
    memory__free(choices);
    memory__free(order);
    return result;
}

bruce_result_t bruce_launcher_menu_editor__quick(
    const char *const *path, size_t depth, const char *label, size_t *selected
) {
    bruce_launcher_tree_entry_t *entries = memory__calloc(BRUCE_LAUNCHER_TREE_ENTRIES_MAX, sizeof(*entries));
    if (entries == NULL) return BRUCE_ERR_NO_MEMORY;
    size_t count = launcher__tree_list(path, depth, entries, BRUCE_LAUNCHER_TREE_ENTRIES_MAX);
    bruce_result_t result = BRUCE_ERR_NOT_FOUND;
    if (*selected < count && strcmp(entries[*selected].label, label) == 0) {
        bool reorder;
        result = bruce_launcher_menu_editor__entry_actions(
            path, depth, *selected, &entries[*selected], count, NULL, NULL, &reorder
        );
        if (result == BRUCE_OK && reorder)
            result = bruce_launcher_menu_editor__reorder(path, depth, entries, count, *selected, selected);
    }
    memory__free(entries);
    return result;
}

bruce_result_t bruce_launcher_menu_editor__run(void) {
    /* Heap-allocated, not plain locals: together path and move are ~800
     * bytes, and this function already runs deep under bruce_launcher's own
     * default-stack process (bruce_launcher_app_main -> ...__config__run ->
     * ...__config__gui -> here), itself several frames beneath whatever
     * Core dialog/display rendering the choice list below descends into.
     * That combination overflowed the task's stack the first time this
     * screen shipped; see launcher__prompt_menu()'s comment (launcher.c) for
     * the same fix applied to an earlier instance of this exact problem. */
    bruce_launcher_menu_editor__path_t *path = memory__calloc(1, sizeof(*path));
    bruce_launcher_menu_editor__move_t *move = memory__calloc(1, sizeof(*move));
    if (path == NULL || move == NULL) {
        memory__free(path);
        memory__free(move);
        return BRUCE_ERR_NO_MEMORY;
    }

    /* Row remembered per tree depth, so acting on an entry (reorder,
     * rename, ...) or backing out of a submenu redraws that same list with
     * the same row highlighted instead of always snapping back to the top. */
    size_t selected_at_depth[BRUCE_LAUNCHER_TREE_MAX_DEPTH + 1] = {0};

    for (;;) {
        const char *path_ptrs[BRUCE_LAUNCHER_TREE_MAX_DEPTH];
        bruce_launcher_menu_editor__path_ptrs(path, path_ptrs);

        bruce_launcher_tree_entry_t *entries =
            memory__calloc(BRUCE_LAUNCHER_TREE_ENTRIES_MAX, sizeof(*entries));
        if (entries == NULL) {
            memory__free(path);
            memory__free(move);
            return BRUCE_ERR_NO_MEMORY;
        }
        size_t count = launcher__tree_list(path_ptrs, path->depth, entries, BRUCE_LAUNCHER_TREE_ENTRIES_MAX);

        size_t capacity = count + 2 + 1; /* entries + up to two control rows + Back */
        bruce_dialog_choice_t *choices = memory__calloc(capacity, sizeof(*choices));
        if (choices == NULL) {
            memory__free(entries);
            memory__free(path);
            memory__free(move);
            return BRUCE_ERR_NO_MEMORY;
        }
        size_t n = 0;
        for (; n < count; ++n) {
            choices[n] = (bruce_dialog_choice_t){
                .label = entries[n].label,
                .value = entries[n].label,
                .icon_name = entries[n].icon_name[0] != '\0' ? entries[n].icon_name : NULL,
            };
        }
        size_t move_here_index = n;
        size_t add_command_index = n;
        size_t add_submenu_index = n;
        if (move->active) {
            choices[n++] = (bruce_dialog_choice_t){.label = "Move here", .value = "move_here"};
        } else if (count < BRUCE_LAUNCHER_TREE_ENTRIES_MAX) {
            add_command_index = n;
            choices[n++] = (bruce_dialog_choice_t){.label = "Add entry", .value = "add_command"};
            add_submenu_index = n;
            choices[n++] = (bruce_dialog_choice_t){.label = "Add submenu", .value = "add_submenu"};
        }
        size_t back_index = n;
        choices[n++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};

        char title[BRUCE_LAUNCHER_ENTRY_LABEL_MAX + 16];
        if (move->active) snprintf(title, sizeof(title), "Move \"%s\"", move->label);
        else if (path->depth == 0) snprintf(title, sizeof(title), "Menu entries");
        else snprintf(title, sizeof(title), "%s", path->labels[path->depth - 1]);

        size_t depth = path->depth;
        if (selected_at_depth[depth] >= n) selected_at_depth[depth] = n > 0 ? n - 1 : 0;
        size_t selected = selected_at_depth[depth];
        bruce_result_t result = dialog__choice_ex(title, NULL, choices, n, &selected, BRUCE_DIALOG_WINDOW);
        selected_at_depth[depth] = selected;
        memory__free(choices);

        bool back = result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == back_index);
        if (back) {
            memory__free(entries);
            if (move->active && path->depth == 0) {
                move->active = false;
                continue;
            }
            if (path->depth == 0) {
                memory__free(path);
                memory__free(move);
                return BRUCE_OK;
            }
            path->depth--;
            continue;
        }
        if (result != BRUCE_OK) {
            memory__free(entries);
            continue;
        }

        if (move->active && selected == move_here_index) {
            const char *src_ptrs[BRUCE_LAUNCHER_TREE_MAX_DEPTH];
            bruce_launcher_menu_editor__path_ptrs(&move->path, src_ptrs);
            bruce_result_t move_result =
                launcher__tree_move_to(src_ptrs, move->path.depth, move->index, path_ptrs, path->depth);
            move->active = false;
            memory__free(entries);
            if (move_result == BRUCE_ERR_ALREADY_EXISTS) {
                (void)dialog__message(BRUCE_DIALOG_ERROR, "Move", "An entry with that name already exists there");
            } else if (move_result != BRUCE_OK) {
                (void)dialog__message(BRUCE_DIALOG_ERROR, "Move", "Couldn't move that entry there");
            } else {
                selected_at_depth[path->depth] = count; /* highlight the entry that just landed here */
            }
            continue;
        }
        if (!move->active && selected == add_command_index) {
            bruce_result_t add_result = bruce_launcher_menu_editor__add_command(path_ptrs, path->depth);
            memory__free(entries);
            if (add_result == BRUCE_ERR_RESOURCE_LIMIT) {
                (void)dialog__message(BRUCE_DIALOG_ERROR, "Add entry", "This menu is full");
            } else if (add_result == BRUCE_OK) {
                selected_at_depth[path->depth] = count; /* highlight the newly added entry */
            } else if (add_result != BRUCE_ERR_CANCELLED) {
                memory__free(path);
                memory__free(move);
                return add_result;
            }
            continue;
        }
        if (!move->active && selected == add_submenu_index) {
            bruce_result_t add_result = bruce_launcher_menu_editor__add_submenu(path_ptrs, path->depth);
            memory__free(entries);
            if (add_result == BRUCE_ERR_RESOURCE_LIMIT) {
                (void)dialog__message(BRUCE_DIALOG_ERROR, "Add submenu", "This menu is full");
            } else if (add_result == BRUCE_OK) {
                selected_at_depth[path->depth] = count; /* highlight the newly added entry */
            } else if (add_result != BRUCE_ERR_CANCELLED) {
                memory__free(path);
                memory__free(move);
                return add_result;
            }
            continue;
        }

        /* Otherwise an actual entry row was picked. `entry` aliases straight
         * into `entries` (freed once we're done with it below) rather than
         * copying the whole ~200-byte struct onto this frame. */
        size_t index = selected;
        const bruce_launcher_tree_entry_t *entry = &entries[index];
        if (move->active) {
            if (entry->is_submenu) {
                /* Browsing for a move destination: descend straight in, same
                 * as every entry used to behave before entries got their own
                 * action sheet below -- there's nothing to edit while picking
                 * where to drop something. */
                if (path->depth < BRUCE_LAUNCHER_TREE_MAX_DEPTH) {
                    snprintf(path->labels[path->depth], BRUCE_LAUNCHER_ENTRY_LABEL_MAX, "%s", entry->label);
                    path->depth++;
                }
            }
            memory__free(entries); /* leaf entries aren't valid move destinations, ignored */
            continue;
        }

        bool start_move = false;
        bool open_submenu = false;
        bool start_reorder = false;
        size_t next_selected = index;
        bruce_result_t action_result = bruce_launcher_menu_editor__entry_actions(
            path_ptrs, depth, index, entry, count, &start_move, &open_submenu, &start_reorder
        );
        if (action_result == BRUCE_OK && start_reorder) {
            action_result = bruce_launcher_menu_editor__reorder(
                path_ptrs, depth, entries, count, index, &next_selected
            );
            if (action_result != BRUCE_OK && action_result != BRUCE_ERR_CANCELLED) {
                (void)dialog__message(BRUCE_DIALOG_ERROR, "Reorder", "Couldn't save the new order");
                next_selected = index;
                action_result = BRUCE_OK;
            }
        }
        if (action_result == BRUCE_ERR_CANCELLED) action_result = BRUCE_OK;
        if (action_result == BRUCE_OK && open_submenu) {
            if (path->depth < BRUCE_LAUNCHER_TREE_MAX_DEPTH) {
                snprintf(path->labels[path->depth], BRUCE_LAUNCHER_ENTRY_LABEL_MAX, "%s", entry->label);
                path->depth++;
            }
        } else if (action_result == BRUCE_OK && start_move) {
            move->active = true;
            move->path = *path;
            move->index = index;
            snprintf(move->label, sizeof(move->label), "%s", entry->label);
        } else if (action_result == BRUCE_OK) {
            selected_at_depth[path->depth] = next_selected;
        }
        memory__free(entries);
        if (action_result != BRUCE_OK) {
            memory__free(path);
            memory__free(move);
            return action_result;
        }
    }
}
