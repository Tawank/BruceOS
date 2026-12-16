#include "rf_gui.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/app_config.h"
#include "core_sdk/app_runner.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/lvgl.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/process.h"
#include "core_sdk/runtime.h"
#include "rf_model.h"
#include "rf_sub.h"
#include "rf_views.h"

#define RF_GUI_POLL_MS 50
#define RF_GUI_NOTIFY_MS 4000      /* The same signal isn't told again sooner. */
#define RF_GUI_EPAPER_SWEEP_MS 2000 /* The spectrum redraws at most this often on e-paper. */

typedef struct {
    rf_model_t model;
    rf_views_t views;
    bool exit;
    bool background;
    uint64_t told_ms;
    char told[BRUCE_NOTIFICATION_TEXT_MAX];
    uint64_t spectrum_ms;
    bool spectrum_stale;
    char select_lines[RF_MODEL_CAPTURES][RF_VIEWS_LINE_MAX]; /* The select list's, off the small stack. */
} rf_gui_t;

static void rf_gui__repaint(void) { lv_obj_invalidate(lv_screen_active()); }

static void rf_gui__message(bruce_dialog_kind_t type, const char *text) {
    (void)dialog__message(type, "RF", text);
    (void)input__flush();
    rf_gui__repaint();
}

/* rf_remote puts the saved signal into a remote, leaves it in its own
 * file, or on Cancel deletes it: false then. Listening stops meanwhile, so
 * its buttons can send. */
static bool rf_gui__to_remote(rf_gui_t *gui, const char *path) {
    static const bruce_environment_variable_t gui_env[] = {{.name = "GUI", .value = "1"}};
    char arg[80];
    snprintf(arg, sizeof(arg), "import \"%s\"", path);
    rf_model__pause(&gui->model);
    int process = app_runner__run_with_environment("rf_remote", arg, BRUCE_LAUNCH_FOREGROUND, gui_env, 1);
    bool kept = true;
    if (process > 0) {
        bruce_process_status_t status = {0};
        (void)process__wait((bruce_process_id_t)process, UINT32_MAX);
        if (process__wait_status((bruce_process_id_t)process, 0, &status) == BRUCE_OK) {
            kept = !(status.reason == BRUCE_PROCESS_EXITED && status.exit_code == BRUCE_ERR_CANCELLED);
        }
        (void)display__await_redraw();
    }
    if (rf_model__resume(&gui->model) != BRUCE_OK) rf_gui__message(BRUCE_DIALOG_ERROR, "Could not listen again");
    (void)input__flush();
    rf_gui__repaint();
    if (process <= 0) {
        char text[96];
        snprintf(text, sizeof(text), "Saved %s", path);
        rf_gui__message(BRUCE_DIALOG_SUCCESS, text);
    }
    return kept;
}

static void rf_gui__save(rf_gui_t *gui) {
    const rf_capture_t *capture = rf_model__selected(&gui->model);
    if (capture == NULL) {
        rf_gui__message(BRUCE_DIALOG_INFO, "No signal to save yet");
        return;
    }
    char path[64], text[96];
    bruce_result_t result = rf_sub__save(&capture->burst, path, sizeof(path));
    if (result == BRUCE_OK) {
        (void)rf_gui__to_remote(gui, path);
        return;
    }
    snprintf(text, sizeof(text), "Saving failed: %s", result__to_string(result));
    rf_gui__message(BRUCE_DIALOG_ERROR, text);
}

/* The selected captures into one file, as a remote's buttons. */
static void rf_gui__save_selected(rf_gui_t *gui) {
    rf_model_t *model = &gui->model;
    const bruce_rf_burst_t *bursts[RF_MODEL_CAPTURES];
    size_t count = 0;
    /* Oldest first: the order they were pressed in. */
    for (size_t i = model->capture_count; i-- > 0;) {
        /* A button pressed twice is saved once. */
        if (model->captures[i].marked && rf_model__first_of(model, i) == i) bursts[count++] = &model->captures[i].burst;
    }
    if (count == 0) {
        rf_gui__message(BRUCE_DIALOG_INFO, "No signals selected");
        return;
    }
    char path[64], text[96];
    bruce_result_t result = rf_sub__save_many(bursts, count, path, sizeof(path));
    if (result != BRUCE_OK) {
        snprintf(text, sizeof(text), "Saving failed: %s", result__to_string(result));
        rf_gui__message(BRUCE_DIALOG_ERROR, text);
        return;
    }
    /* Cancelled: still selected, to save another way. */
    if (rf_gui__to_remote(gui, path)) {
        for (size_t i = 0; i < model->capture_count; ++i) model->captures[i].marked = false;
    }
    rf_views__refresh(&gui->views, RF_PANEL_CAPTURES);
}

static void rf_gui__toggle_mark(rf_gui_t *gui, size_t index) {
    if (index >= gui->model.capture_count) return;
    gui->model.captures[index].marked = !gui->model.captures[index].marked;
    rf_views__refresh(&gui->views, RF_PANEL_CAPTURES);
}

/* The captures with a switch each, to pick several to save at once: each
 * code once, by its name alone. */
static void rf_gui__select(rf_gui_t *gui) {
    rf_model_t *model = &gui->model;
    /* A repeat's mark goes to the newest capture of its code, which stands for it here. */
    for (size_t i = 0; i < model->capture_count; ++i) {
        size_t first = rf_model__first_of(model, i);
        if (first == i || !model->captures[i].marked) continue;
        model->captures[i].marked = false;
        model->captures[first].marked = true;
    }
    size_t selected = 0;
    size_t start = model->capture_count > 0 ? rf_model__first_of(model, model->capture_selected) : 0;
    bool first_pass = true;
    for (;;) {
        size_t rows[RF_MODEL_CAPTURES];
        size_t count = 0, marked = 0;
        bruce_dialog_choice_t choices[RF_MODEL_CAPTURES + 3];
        for (size_t i = 0; i < model->capture_count; ++i) {
            if (rf_model__first_of(model, i) != i) continue;
            rf_model__name(&model->captures[i], gui->select_lines[count], sizeof(gui->select_lines[count]));
            choices[count] = (bruce_dialog_choice_t){
                .label = gui->select_lines[count],
                .icon_name = model->captures[i].marked ? "toggle-switch" : "toggle-switch-off",
            };
            if (first_pass && i == start) selected = count;
            marked += model->captures[i].marked;
            rows[count++] = i;
        }
        first_pass = false;
        char save[32];
        snprintf(save, sizeof(save), "Save selected (%u)", (unsigned)marked);
        size_t n = count, save_at = count, all_at, back_at;
        if (marked > 0) choices[n++] = (bruce_dialog_choice_t){.label = save, .icon_name = "content-save"};
        all_at = n;
        choices[n++] = (bruce_dialog_choice_t){.label = marked == count ? "Clear all" : "Select all"};
        back_at = n;
        choices[n++] = (bruce_dialog_choice_t){.label = "Back"};
        bruce_result_t result = dialog__choice_ex("Select signals", NULL, choices, n, &selected, BRUCE_DIALOG_WINDOW);
        if (result != BRUCE_OK || selected == back_at) break;
        if (selected < count) {
            model->captures[rows[selected]].marked = !model->captures[rows[selected]].marked;
        } else if (selected == all_at) {
            for (size_t i = 0; i < count; ++i) model->captures[rows[i]].marked = marked != count;
        } else if (marked > 0 && selected == save_at) {
            (void)input__flush();
            rf_gui__repaint();
            rf_gui__save_selected(gui);
            return;
        }
    }
    (void)input__flush();
    rf_gui__repaint();
    rf_views__refresh(&gui->views, RF_PANEL_CAPTURES);
}

#define RF_GUI_REPLAY_REPEAT 3 /* A captured burst may hold one press's frames, or only a few. */

static const char *rf_gui__replay_error(bruce_result_t result) {
    if (result == BRUCE_ERR_UNSUPPORTED) return "This RF module can't transmit";
    if (result == BRUCE_ERR_INVALID_ARGUMENT) return "This signal can't be sent as it is";
    return NULL;
}

static void rf_gui__replay(rf_gui_t *gui) {
    const rf_capture_t *capture = rf_model__selected(&gui->model);
    if (capture == NULL) {
        rf_gui__message(BRUCE_DIALOG_INFO, "No signal to replay yet");
        return;
    }
    const bruce_rf_burst_t *burst = &capture->burst;
    bruce_result_t result =
        rf__transmit(gui->model.module, burst->frequency_khz, burst->pulses, burst->count, RF_GUI_REPLAY_REPEAT);
    if (result == BRUCE_OK) {
        (void)notification__post(
            &(bruce_notification_t){.icon = "radio-handheld", .title = "Signal sent", .duration_ms = 1500}
        );
        return;
    }
    char text[96];
    const char *reason = rf_gui__replay_error(result);
    if (reason != NULL) snprintf(text, sizeof(text), "%s", reason);
    else snprintf(text, sizeof(text), "Sending failed: %s", result__to_string(result));
    rf_gui__message(BRUCE_DIALOG_ERROR, text);
}

static void rf_gui__tab(rf_gui_t *gui, size_t tab) {
    gui->views.tab = tab % gui->views.tab_count;
}

static void rf_gui__listen(rf_gui_t *gui, size_t row) {
    if (rf_model__listen(&gui->model, row) != BRUCE_OK) rf_gui__message(BRUCE_DIALOG_ERROR, "Could not tune there");
    rf_views__refresh(&gui->views, RF_PANEL_SPECTRUM);
    rf_views__refresh(&gui->views, RF_PANEL_SIGNAL);
}

static void rf_gui__pick_capture(rf_gui_t *gui, size_t index) {
    rf_model__select_capture(&gui->model, index);
    rf_views__fit(&gui->views);
    rf_views__refresh(&gui->views, RF_PANEL_CAPTURES);
}

static void rf_gui__set_follow(rf_gui_t *gui, bool follow) {
    rf_model__set_follow(&gui->model, follow);
    rf_views__refresh(&gui->views, RF_PANEL_SPECTRUM);
}

static void rf_gui__set_waterfall(rf_gui_t *gui, bool waterfall) {
    gui->views.waterfall = waterfall;
    (void)app_config__set_bool("rf", "waterfall", waterfall);
    rf_views__refresh(&gui->views, RF_PANEL_SPECTRUM);
}

static void rf_gui__set_show_raw(rf_gui_t *gui, bool show_raw) {
    gui->model.show_raw = show_raw;
    (void)app_config__set_bool("rf", "raw", show_raw);
}

/* Select's menu, for devices with three buttons: what applies to the
 * panels on screen (follow and view to the spectrum, zoom to the signal),
 * and replay and save once there is a signal. */
static void rf_gui__menu(rf_gui_t *gui) {
    enum { NEXT_TAB, FOLLOW, VIEW, RAW, REPLAY, SAVE, SELECT, SAVE_SELECTED, ZOOM_IN, ZOOM_OUT, WHOLE, EXIT, BACK, ENTRIES };
    size_t marked = rf_model__marked_count(&gui->model);
    char save_selected[32];
    snprintf(save_selected, sizeof(save_selected), "Save selected (%u)", (unsigned)marked);
    const bruce_dialog_choice_t all[ENTRIES] = {
        [NEXT_TAB] = {.label = "Next tab", .value = "tab"},
        [FOLLOW] = {.label = gui->model.follow ? "Stop following" : "Follow strongest", .value = "follow"},
        [VIEW] = {.label = gui->views.waterfall ? "Show bars" : "Show waterfall", .value = "view"},
        [RAW] = {.label = gui->model.show_raw ? "Decoded signals only" : "Show raw signals", .value = "raw"},
        [REPLAY] = {.label = "Replay signal", .value = "replay"},
        [SAVE] = {.label = "Save .sub", .value = "save"},
        [SELECT] = {.label = "Select signals", .value = "select"},
        [SAVE_SELECTED] = {.label = save_selected, .value = "save_selected"},
        [ZOOM_IN] = {.label = "Zoom in", .value = "in"},
        [ZOOM_OUT] = {.label = "Zoom out", .value = "out"},
        [WHOLE] = {.label = "Whole signal", .value = "fit"},
        [EXIT] = {.label = "Exit", .value = "exit"},
        [BACK] = {.label = "Back", .value = "back"},
    };
    bool spectrum = rf_views__has(&gui->views, RF_PANEL_SPECTRUM);
    bool signal = rf_views__has(&gui->views, RF_PANEL_SIGNAL);
    bool captured = rf_model__selected(&gui->model) != NULL;
    const bool shown[ENTRIES] = {
        [NEXT_TAB] = true, [FOLLOW] = spectrum,   [VIEW] = spectrum,   [RAW] = true,      [REPLAY] = captured,
        [SAVE] = captured, [SELECT] = captured, [SAVE_SELECTED] = marked > 0, [ZOOM_IN] = signal,    [ZOOM_OUT] = signal, [WHOLE] = signal, [EXIT] = true,
        [BACK] = true,
    };
    bruce_dialog_choice_t choices[ENTRIES];
    int ids[ENTRIES];
    size_t count = 0;
    for (int i = 0; i < ENTRIES; ++i) {
        if (!shown[i]) continue;
        choices[count] = all[i];
        ids[count++] = i;
    }
    /* Back, or on the captures list the replay of the one picked there. */
    size_t selected = 0;
    if (rf_views__has(&gui->views, RF_PANEL_CAPTURES)) {
        for (size_t i = 0; i < count; ++i) {
            if (ids[i] == REPLAY) selected = i;
        }
    }
    bruce_result_t result = dialog__choice("RF", NULL, choices, count, &selected);
    (void)input__flush();
    rf_gui__repaint();
    if (result != BRUCE_OK || selected >= count) return;
    switch (ids[selected]) {
    case NEXT_TAB: rf_gui__tab(gui, gui->views.tab + 1); break;
    case FOLLOW: rf_gui__set_follow(gui, !gui->model.follow); break;
    case VIEW: rf_gui__set_waterfall(gui, !gui->views.waterfall); break;
    case RAW: rf_gui__set_show_raw(gui, !gui->model.show_raw); break;
    case REPLAY: rf_gui__replay(gui); break;
    case SAVE: rf_gui__save(gui); break;
    case SELECT: rf_gui__select(gui); break;
    case SAVE_SELECTED: rf_gui__save_selected(gui); break;
    case ZOOM_IN: rf_views__zoom(&gui->views, true); break;
    case ZOOM_OUT: rf_views__zoom(&gui->views, false); break;
    case WHOLE: rf_views__fit(&gui->views); break;
    case EXIT: gui->exit = true; break;
    default: break;
    }
}

static void rf_gui__act(rf_gui_t *gui, rf_action_t action, int arg) {
    switch (action) {
    case RF_ACTION_TAB: rf_gui__tab(gui, (size_t)arg); break;
    case RF_ACTION_LISTEN: rf_gui__listen(gui, (size_t)arg); break;
    case RF_ACTION_CAPTURE: rf_gui__pick_capture(gui, (size_t)arg); break;
    case RF_ACTION_MENU: rf_gui__menu(gui); break;
    case RF_ACTION_CLOSE: gui->exit = true; break;
    default: break;
    }
}

/* Up and down move through the spectrum when the tab shows it, else
 * through the captures. */
static void rf_gui__move(rf_gui_t *gui, bool down) {
    const rf_model_t *model = &gui->model;
    if (rf_views__has(&gui->views, RF_PANEL_SPECTRUM)) {
        rf_gui__listen(gui, down ? (model->listening + 1) % model->rows : (model->listening + model->rows - 1) % model->rows);
    } else if (model->capture_count > 0) {
        size_t index = model->capture_selected;
        rf_gui__pick_capture(gui, down ? (index + 1 < model->capture_count ? index + 1 : index) : (index > 0 ? index - 1 : 0));
    }
}

static bool rf_gui__is_back(const bruce_input_event_t *event) {
    bool key = event->type == BRUCE_INPUT_KEY && event->value != event->code;
    return (event->code == BRUCE_INPUT_CODE_BACK && (key || event->type != BRUCE_INPUT_KEY)) ||
           event->code == BRUCE_INPUT_CODE_BUTTON_B;
}

static void rf_gui__key(rf_gui_t *gui, const bruce_input_event_t *event) {
    if (event->action != BRUCE_INPUT_PRESS) return;
    if (rf_gui__is_back(event)) {
        (void)process__to_background();
        return;
    }
    /* A named key, not a typed character. */
    bool key = event->type != BRUCE_INPUT_KEY || event->value != event->code;
    int32_t code = event->code;
    if (key && (code == BRUCE_INPUT_CODE_UP || code == BRUCE_INPUT_CODE_PREV)) rf_gui__move(gui, false);
    else if (key && (code == BRUCE_INPUT_CODE_DOWN || code == BRUCE_INPUT_CODE_NEXT)) rf_gui__move(gui, true);
    else if (key && code == BRUCE_INPUT_CODE_LEFT) rf_gui__tab(gui, gui->views.tab + gui->views.tab_count - 1);
    else if ((key && code == BRUCE_INPUT_CODE_RIGHT) || (!key && code == '\t')) rf_gui__tab(gui, gui->views.tab + 1);
    else if (!key && (code == '+' || code == '=')) rf_views__zoom(&gui->views, true);
    else if (!key && code == '-') rf_views__zoom(&gui->views, false);
    else if (!key && code == 'f') rf_gui__set_follow(gui, !gui->model.follow);
    else if (!key && code == 'w') rf_gui__set_waterfall(gui, !gui->views.waterfall);
    else if (!key && code == 's') rf_gui__save(gui);
    else if (!key && code == ' ') rf_gui__toggle_mark(gui, gui->model.capture_selected);
    else if (!key && code == 'r') rf_gui__replay(gui);
    else if (code == BRUCE_INPUT_CODE_SELECT || code == BRUCE_INPUT_CODE_BUTTON_A || code == '\r') rf_gui__menu(gui);
}

/* Where no captured signal shows (in the background, or a tab of only the
 * spectrum on a short screen) a new signal is told in a notification, a
 * repeat of it only once that has gone. */
static void rf_gui__notify(rf_gui_t *gui) {
    char text[BRUCE_NOTIFICATION_TEXT_MAX];
    rf_model__describe(&gui->model.captures[0], text, sizeof(text));
    char *repeat = strstr(text, " x");
    if (repeat != NULL) *repeat = '\0';
    uint64_t now = runtime__now();
    if (strcmp(text, gui->told) == 0 && now - gui->told_ms < RF_GUI_NOTIFY_MS) return;
    (void)notification__post(&(bruce_notification_t){
        .icon = "radio-handheld", .title = "Signal found", .text = text, .duration_ms = RF_GUI_NOTIFY_MS
    });
    snprintf(gui->told, sizeof(gui->told), "%s", text);
    gui->told_ms = now;
}

/* The spectrum is swept only while it can be seen: sweeping costs listening
 * time. Follow needs the sweep, so it holds its frequency meanwhile. */
static void rf_gui__update_sweeping(rf_gui_t *gui) {
    gui->background = process__is_background();
    bool sweep = !gui->background && rf_views__has(&gui->views, RF_PANEL_SPECTRUM);
    if (sweep != gui->model.sweeping) (void)rf_model__set_sweeping(&gui->model, sweep);
}

static void rf_gui__take_news(rf_gui_t *gui) {
    rf_model_news_t news = rf_model__poll(&gui->model);
    bool shown = !gui->background && (rf_views__has(&gui->views, RF_PANEL_LAST) ||
                                      rf_views__has(&gui->views, RF_PANEL_CAPTURES) ||
                                      rf_views__has(&gui->views, RF_PANEL_SIGNAL));
    if (news.capture && !shown) rf_gui__notify(gui);
    if (news.capture || news.repeat) {
        if (gui->model.capture_selected == 0 && news.capture) rf_views__fit(&gui->views);
        rf_views__refresh(&gui->views, RF_PANEL_LAST);
        rf_views__refresh(&gui->views, RF_PANEL_CAPTURES);
        rf_views__refresh(&gui->views, RF_PANEL_SIGNAL);
    }
    if (news.sweep) gui->spectrum_stale = true;
    uint64_t now = runtime__now();
    if (gui->spectrum_stale && (!display__is_epaper() || now - gui->spectrum_ms >= RF_GUI_EPAPER_SWEEP_MS)) {
        rf_views__refresh(&gui->views, RF_PANEL_SPECTRUM);
        gui->spectrum_stale = false;
        gui->spectrum_ms = now;
    }
}

static bruce_result_t rf_gui__loop(rf_gui_t *gui) {
    while (!gui->exit) {
        rf_gui__take_news(gui);
        if (display__width() > 0) rf_views__show(&gui->views);
        rf_gui__update_sweeping(gui);
        uint32_t wait = lvgl__step();

        rf_action_t action = gui->views.action;
        gui->views.action = RF_ACTION_NONE;
        if (action != RF_ACTION_NONE) {
            rf_gui__act(gui, action, gui->views.arg);
            continue;
        }
        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, wait < RF_GUI_POLL_MS ? wait : RF_GUI_POLL_MS);
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            if (runtime__delay(RF_GUI_POLL_MS) != BRUCE_OK) return BRUCE_ERR_CANCELLED;
        } else if (result == BRUCE_OK) {
            if (event.type == BRUCE_INPUT_TOUCH) lvgl__input(&event);
            else rf_gui__key(gui, &event);
        } else if (result != BRUCE_ERR_TIMEOUT) {
            return result;
        }
    }
    return BRUCE_OK;
}

static const char *rf_gui__open_error(bruce_result_t result) {
    if (result == BRUCE_ERR_NOT_FOUND) return "No RF module found";
    if (result == BRUCE_ERR_BUSY) return "The RF module is in use by another app";
    if (result == BRUCE_ERR_UNSUPPORTED) return "The RF module tunes none of the usual frequencies";
    return "Could not start the RF module";
}

int rf_gui__run(const char *name) {
    rf_gui_t *gui = memory__calloc(1, sizeof(*gui));
    if (gui == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = rf_model__open(&gui->model, name, true);
    if (result != BRUCE_OK) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, "RF", rf_gui__open_error(result));
        rf_model__close(&gui->model);
        memory__free(gui);
        return result;
    }
    result = lvgl__begin();
    if (result == BRUCE_OK) {
        rf_views__init(&gui->views, &gui->model, (int16_t)display__height());
        gui->views.waterfall = app_config__get_bool("rf", "waterfall", true);
        gui->model.show_raw = app_config__get_bool("rf", "raw", false);
        (void)input__flush();
        result = rf_gui__loop(gui);
        lvgl__end();
    }
    rf_model__close(&gui->model);
    memory__free(gui);
    return result;
}
