#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/lvgl.h"
#include "rf_model.h"

typedef enum {
    RF_PANEL_SPECTRUM, /* The frequencies, with their signal over time. */
    RF_PANEL_SIGNAL,   /* The picked capture's pulses. */
    RF_PANEL_LAST,     /* One line on the newest capture. */
    RF_PANEL_CAPTURES, /* The captures list. */
    RF_PANEL_COUNT,
} rf_panel_t;

#define RF_VIEWS_TAB_PANELS 3

typedef struct {
    const char *label;
    const char *icon;
    rf_panel_t panels[RF_VIEWS_TAB_PANELS];
    size_t panel_count;
} rf_tab_t;

/* What a tap asked for, run by rf_gui after LVGL returns. */
typedef enum {
    RF_ACTION_NONE,
    RF_ACTION_TAB,     /* arg: the tab */
    RF_ACTION_LISTEN,  /* arg: the spectrum row */
    RF_ACTION_CAPTURE, /* arg: the captures entry */
    RF_ACTION_MENU,
    RF_ACTION_CLOSE,
} rf_action_t;

typedef struct {
    const rf_model_t *model;
    const rf_tab_t *tabs;
    size_t tab_count;
    size_t tab;
    bool waterfall;
    /* The signal panel: 1 shows the whole capture, each step twice as close. */
    int zoom;
    uint32_t offset_us;
    /* Built for. */
    bool built;
    size_t built_tab;
    int16_t width;
    int16_t height;
    lv_obj_t *panels[RF_PANEL_COUNT]; /* NULL when not on the tab. */
    size_t spectrum_first;            /* The rows scrolled to. */
    size_t captures_first;
    int32_t press_x; /* A drag on the signal pans it. */
    int32_t drag_x;
    bool panning;
    rf_action_t action;
    int arg;
} rf_views_t;

/* The tabs for a screen `height` high: fewer panels each on short screens. */
void rf_views__init(rf_views_t *views, const rf_model_t *model, int16_t height);

/* Builds the tab when it or the screen changed. */
void rf_views__show(rf_views_t *views);

/* Draws `panel` again, when it's on the tab. */
void rf_views__refresh(rf_views_t *views, rf_panel_t panel);
bool rf_views__has(const rf_views_t *views, rf_panel_t panel);

/* The signal panel. */
void rf_views__fit(rf_views_t *views);
void rf_views__zoom(rf_views_t *views, bool in);
void rf_views__pan(rf_views_t *views, int32_t px);
