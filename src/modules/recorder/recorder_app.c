#include "recorder_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/audio.h"
#include "core_sdk/config.h"
#include "core_sdk/device.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/icon.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/process.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "recorder_spectrum.h"
#include "recorder_take.h"

#define RECORDER_APP__STEP_MS 20u
#define RECORDER_APP__BARS_MS 50u
#define RECORDER_APP__EPAPER_BARS_MS 1000u /* Each change costs a refresh. */
#define RECORDER_APP__RETRY_MS 1000u       /* A USB microphone may appear. */
#define RECORDER_APP__BLOCK 160u           /* 10 ms of a recording. */
#define RECORDER_APP__RATIO 3u             /* From a recording's rate to the audio device's 48 kHz. */
#define RECORDER_APP__TAPS 24u
#define RECORDER_APP__HISTORY 32u

typedef enum {
    RECORDER_READY,
    RECORDER_RECORDING,
    RECORDER_PLAYING,
    RECORDER_SAVING,
} recorder__state_t;

typedef enum {
    RECORDER_BUTTON_RECORD,
    RECORDER_BUTTON_PLAY,
    RECORDER_BUTTON_SAVE,
    RECORDER_BUTTON_COUNT,
} recorder__button_t;

/* What the screen shows besides the spectrum; it is redrawn when this changes. */
typedef struct {
    int width, height;
    recorder__state_t state;
    uint32_t seconds;
    int percent;
    int focused; /* -1 hides the focus after a touch. */
    bool usable[RECORDER_BUTTON_COUNT];
    char status[64];
} recorder__view_t;

typedef struct {
    int scale, char_width, char_height, margin;
    int bars_top, bars_bottom;
    int buttons_y, button_height, button_width; /* button_height 0: a preview without buttons. */
} recorder__layout_t;

typedef struct {
    recorder__state_t state;
    recorder_take_t take;
    recorder_spectrum_t spectrum;
    const char *problem; /* Shown until the next button press. */
    bool listening;      /* The microphone is open. */
    bool no_microphone;
    uint64_t listen_at;
    /* Filter from 48 kHz down to the recording's rate. */
    int16_t history[RECORDER_APP__HISTORY];
    uint32_t history_count;
    /* Playback */
    size_t play_position;
    size_t play_queue; /* What the audio stream holds when empty of sound. */
    int16_t play_last;
    /* Screen */
    recorder__view_t shown;
    recorder__layout_t layout;
    bool redraw;
    uint8_t bars[RECORDER_SPECTRUM__BARS]; /* Heights drawn, in percent. */
    uint64_t bars_at;
    int focused;
    bool show_focus;
    bool closing;
} recorder_t;

/* ---- Sound -------------------------------------------------------------------- */

/* A low-pass at 7 kHz, half of it since it is symmetrical. The sum is 32768. */
static const int16_t s_filter[RECORDER_APP__TAPS / 2u] = {-53, 8, 133, 266, 175, -342, -1066, -1224, 63, 2970, 6507, 8947};

/* Filters and keeps every third sample. Returns how many came out. */
static size_t recorder__downsample(recorder_t *app, const int16_t *in, size_t frames, int16_t *out) {
    size_t count = 0;
    for (size_t i = 0; i < frames; ++i) {
        uint32_t newest = app->history_count++;
        app->history[newest % RECORDER_APP__HISTORY] = in[i];
        if (newest % RECORDER_APP__RATIO != 0) continue;
        int32_t sum = 0;
        for (uint32_t tap = 0; tap < RECORDER_APP__TAPS / 2u; ++tap) {
            int32_t late = app->history[(newest - tap) % RECORDER_APP__HISTORY];
            int32_t early = app->history[(newest - (RECORDER_APP__TAPS - 1u - tap)) % RECORDER_APP__HISTORY];
            sum += (late + early) * s_filter[tap] / 2;
        }
        sum >>= 14;
        out[count++] = sum > INT16_MAX ? INT16_MAX : sum < INT16_MIN ? INT16_MIN : (int16_t)sum;
    }
    return count;
}

static void recorder__stop_listening(recorder_t *app) {
    if (app->listening) (void)audio__capture_close();
    app->listening = false;
}

/* Keeps the microphone open for the spectrum while the app is in front, and
 * closed otherwise: it can share its pins with the speaker. */
static void recorder__listen(recorder_t *app) {
    bool wanted = app->state == RECORDER_RECORDING || (app->state == RECORDER_READY && !process__is_background());
    if (!wanted) {
        recorder__stop_listening(app);
        return;
    }
    uint64_t now = runtime__now();
    if (app->listening || now < app->listen_at) return;
    bruce_result_t result = audio__capture_open();
    app->listening = result == BRUCE_OK;
    app->no_microphone = result == BRUCE_ERR_NOT_FOUND;
    if (!app->listening) app->listen_at = now + RECORDER_APP__RETRY_MS;
}

static void recorder__finish_recording(recorder_t *app, bruce_result_t reason) {
    app->state = RECORDER_READY;
    bruce_result_t result = recorder_take__finish(&app->take);
    if (reason == BRUCE_ERR_RESOURCE_LIMIT) app->problem = "Stopped: memory is full";
    else if (reason == BRUCE_OK) reason = result;
    if (reason != BRUCE_OK && app->problem == NULL) app->problem = result__to_string(reason);
    if (app->take.frames == 0) recorder_take__discard(&app->take);
}

static void recorder__record(recorder_t *app) {
    int16_t in[RECORDER_APP__BLOCK * RECORDER_APP__RATIO], out[RECORDER_APP__BLOCK];
    int count;
    do {
        count = audio__capture_read(in, sizeof(in) / sizeof(in[0]), 0);
        if (count < 0) {
            /* Unplugged. */
            recorder__stop_listening(app);
            if (app->state == RECORDER_RECORDING) recorder__finish_recording(app, count);
            return;
        }
        size_t frames = recorder__downsample(app, in, (size_t)count, out);
        recorder_spectrum__add(&app->spectrum, out, frames);
        if (app->state != RECORDER_RECORDING) continue;
        bruce_result_t result = recorder_take__append(&app->take, out, frames);
        if (result != BRUCE_OK) recorder__finish_recording(app, result);
    } while (count == (int)(sizeof(in) / sizeof(in[0])));
}

static void recorder__start_recording(recorder_t *app) {
    if (!app->listening) return;
    bruce_result_t result = recorder_take__begin(&app->take);
    if (result == BRUCE_OK) app->state = RECORDER_RECORDING;
    else app->problem = result == BRUCE_ERR_NO_MEMORY ? "Not enough memory" : result__to_string(result);
}

static void recorder__start_playing(recorder_t *app) {
    recorder__stop_listening(app);
    if (!config__get_sound_enabled() || config__get_sound_volume() <= 0) {
        app->problem = "Sound is off";
        return;
    }
    if (audio__stream_sample_rate() != RECORDER_TAKE__RATE * RECORDER_APP__RATIO) {
        app->problem = "This speaker only beeps";
        return;
    }
    bruce_result_t result = audio__stream_open(1);
    if (result != BRUCE_OK) {
        app->problem = result__to_string(result);
        return;
    }
    app->play_queue = audio__stream_writable_frames();
    app->play_position = 0;
    app->play_last = 0;
    app->state = RECORDER_PLAYING;
}

static void recorder__stop_playing(recorder_t *app) {
    (void)audio__stream_close();
    app->state = RECORDER_READY;
}

static void recorder__play(recorder_t *app) {
    int16_t in[RECORDER_APP__BLOCK], out[RECORDER_APP__BLOCK * RECORDER_APP__RATIO];
    while (app->play_position < app->take.frames) {
        if (audio__stream_writable_frames() < sizeof(out) / sizeof(out[0])) return;
        size_t frames = recorder_take__read(&app->take, app->play_position, in, RECORDER_APP__BLOCK);
        if (frames == 0) {
            app->problem = "Can't read the recording";
            recorder__stop_playing(app);
            return;
        }
        for (size_t i = 0; i < frames; ++i) {
            int32_t change = in[i] - app->play_last;
            out[i * 3u] = (int16_t)(app->play_last + change / 3);
            out[i * 3u + 1u] = (int16_t)(app->play_last + change * 2 / 3);
            out[i * 3u + 2u] = in[i];
            app->play_last = in[i];
        }
        (void)audio__stream_write(out, frames * RECORDER_APP__RATIO);
        recorder_spectrum__add(&app->spectrum, in, frames);
        app->play_position += frames;
    }
    if (audio__stream_writable_frames() >= app->play_queue) recorder__stop_playing(app);
}

static void recorder__save(recorder_t *app) {
    bruce_result_t result = recorder_take__save(&app->take);
    if (result == BRUCE_ERR_BUSY) return;
    app->state = RECORDER_READY;
    if (result != BRUCE_OK) {
        app->problem = result == BRUCE_ERR_IO ? "Could not save the file" : result__to_string(result);
        app->closing = false;
    }
}

/* ---- Buttons ------------------------------------------------------------------ */

static bool recorder__usable(const recorder_t *app, recorder__button_t button) {
    bool ready = app->state == RECORDER_READY;
    switch (button) {
        case RECORDER_BUTTON_RECORD: return app->state == RECORDER_RECORDING || (ready && app->listening);
        case RECORDER_BUTTON_PLAY: return app->state == RECORDER_PLAYING || (ready && app->take.frames > 0);
        case RECORDER_BUTTON_SAVE: return ready && app->take.frames > 0 && !app->take.saved;
        default: return false;
    }
}

static void recorder__press(recorder_t *app, recorder__button_t button) {
    if (!recorder__usable(app, button)) return;
    app->problem = NULL;
    switch (button) {
        case RECORDER_BUTTON_RECORD:
            if (app->state == RECORDER_RECORDING) recorder__finish_recording(app, BRUCE_OK);
            else recorder__start_recording(app);
            break;
        case RECORDER_BUTTON_PLAY:
            if (app->state == RECORDER_PLAYING) recorder__stop_playing(app);
            else recorder__start_playing(app);
            break;
        case RECORDER_BUTTON_SAVE: app->state = RECORDER_SAVING; break;
        default: break;
    }
    (void)device__prevent_sleep(app->state != RECORDER_READY);
}

/* Back stops what is running; after that it closes the app, asking first
 * about a recording that would be lost. */
static void recorder__back(recorder_t *app) {
    if (app->state == RECORDER_RECORDING) recorder__press(app, RECORDER_BUTTON_RECORD);
    else if (app->state == RECORDER_PLAYING) recorder__press(app, RECORDER_BUTTON_PLAY);
    else if (app->state == RECORDER_READY && (app->take.frames == 0 || app->take.saved)) app->closing = true;
    else if (app->state == RECORDER_READY) {
        recorder__stop_listening(app);
        static const bruce_dialog_choice_t choices[] = {{.label = "Save"}, {.label = "Delete"}, {.label = "Back"}};
        size_t selected = 0;
        app->redraw = true;
        if (dialog__choice("Recorder", "The recording is not saved.", choices, 3, &selected) != BRUCE_OK) return;
        if (selected == 0) recorder__press(app, RECORDER_BUTTON_SAVE);
        app->closing = selected != 2;
    }
}

/* ---- Screen ------------------------------------------------------------------- */

static void recorder__lay_out(recorder__layout_t *layout, int width, int height) {
    int16_t char_width = 6, char_height = 8;
    (void)display__get_font_metrics(&char_width, &char_height);
    bool preview = width * height * 4 < display__screen_width() * display__screen_height();
    layout->scale = preview ? 1 : display__ui_scale();
    while (layout->scale > 1 && height < 120 * layout->scale) layout->scale--;
    layout->char_width = char_width * layout->scale;
    layout->char_height = char_height * layout->scale;
    layout->margin = (preview ? 3 : 6) * layout->scale;
    layout->button_height = preview ? 0 : 28 * layout->scale;
    layout->button_width = (width - layout->margin * (RECORDER_BUTTON_COUNT + 1)) / RECORDER_BUTTON_COUNT;
    layout->buttons_y = height - layout->margin - layout->button_height;
    layout->bars_top = layout->margin * 2 + layout->char_height;
    layout->bars_bottom = layout->buttons_y - (preview ? 0 : layout->margin);
    if (layout->bars_bottom < layout->bars_top) layout->bars_bottom = layout->bars_top;
}

static void recorder__draw_button(const recorder_t *app, recorder__button_t button) {
    static const char *const names[] = {"Record", "Play", "Save"};
    static const char *const icons[] = {"record", "play", "content-save"};
    const recorder__layout_t *layout = &app->layout;
    const recorder__view_t *view = &app->shown;
    int width = layout->button_width, height = layout->button_height;
    int x = layout->margin + (int)button * (width + layout->margin), y = layout->buttons_y;
    bool focused = view->focused == (int)button;
    bool usable = view->usable[button];
    uint16_t line = usable || focused ? config__get_color_primary() : config__get_color_text_muted();
    if (focused) (void)display__fill_rect((int16_t)x, (int16_t)y, (int16_t)width, (int16_t)height, line);
    else (void)display__draw_rect((int16_t)x, (int16_t)y, (int16_t)width, (int16_t)height, line);
    uint16_t color = focused ? config__get_color_background() : usable ? config__get_color_text() : line;

    const char *name = names[button], *icon_name = icons[button];
    if ((button == RECORDER_BUTTON_RECORD && app->state == RECORDER_RECORDING) ||
        (button == RECORDER_BUTTON_PLAY && app->state == RECORDER_PLAYING)) {
        name = "Stop";
        icon_name = "stop";
    }
    int size = 16 * layout->scale, gap = 3 * layout->scale;
    int text = (int)strlen(name) * layout->char_width;
    bool fits = size + gap + text + 4 <= width;
    int left = x + (width - size - (fits ? gap + text : 0)) / 2;
    uint16_t icon_color = button == RECORDER_BUTTON_RECORD && usable && !focused ? config__get_color_error() : color;
    const bruce_icon_t *icon = icon__get(icon_name);
    if (icon != NULL) {
        (void)display__draw_bitmap_scaled((int16_t)left, (int16_t)(y + (height - size) / 2), icon->bits, icon->width,
                                          icon->height, (int16_t)size, (int16_t)size, icon_color);
    }
    if (!fits) return;
    (void)display__set_text_color(color);
    (void)display__draw_string(name, (int16_t)(left + size + gap), (int16_t)(y + (height - layout->char_height) / 2));
}

/* Draws only what changed of each bar, which also keeps it from flickering
 * on boards that draw straight to the panel. */
static void recorder__draw_bars(recorder_t *app, bool all) {
    const recorder__layout_t *layout = &app->layout;
    int width = app->shown.width, room = layout->bars_bottom - layout->bars_top;
    uint16_t color = app->state == RECORDER_RECORDING ? config__get_color_error() : config__get_color_primary();
    for (int i = 0; i < (int)RECORDER_SPECTRUM__BARS; ++i) {
        int span = width - layout->margin * 2;
        int left = layout->margin + span * i / (int)RECORDER_SPECTRUM__BARS;
        int right = layout->margin + span * (i + 1) / (int)RECORDER_SPECTRUM__BARS - layout->scale;
        int now = room * app->spectrum.level[i] / 100, before = all ? 0 : room * app->bars[i] / 100;
        if (now < layout->scale) now = layout->scale; /* A line marks silence. */
        if (before < layout->scale) before = all ? 0 : layout->scale;
        int tall = now > before ? now : before, change = abs(now - before);
        app->bars[i] = app->spectrum.level[i];
        if (change == 0 || right <= left) continue;
        (void)display__fill_rect((int16_t)left, (int16_t)(layout->bars_bottom - tall), (int16_t)(right - left),
                                 (int16_t)change, now > before ? color : config__get_color_background());
    }
}

static void recorder__status(const recorder_t *app, char *out, size_t capacity) {
    const char *name = strrchr(app->take.path, '/');
    switch (app->state) {
        case RECORDER_RECORDING: snprintf(out, capacity, "Recording"); return;
        case RECORDER_PLAYING: snprintf(out, capacity, "Playing"); return;
        case RECORDER_SAVING: snprintf(out, capacity, "Saving"); return;
        default: break;
    }
    if (app->problem != NULL) snprintf(out, capacity, "%s", app->problem);
    else if (app->take.saved && name != NULL) snprintf(out, capacity, "Saved %.50s", name + 1);
    else if (app->no_microphone) snprintf(out, capacity, "No microphone");
    else if (!app->listening && app->listen_at > runtime__now()) snprintf(out, capacity, "Microphone is busy");
    else if (app->take.frames > 0) snprintf(out, capacity, "Not saved");
    else snprintf(out, capacity, "Recorder");
}

static recorder__view_t recorder__view(const recorder_t *app) {
    recorder__view_t view;
    memset(&view, 0, sizeof(view)); /* Compared with memcmp(). */
    view.width = display__width();
    view.height = display__height();
    view.state = app->state;
    size_t frames = app->take.frames;
    if (app->state == RECORDER_PLAYING) {
        size_t writable = audio__stream_writable_frames();
        size_t queued = writable < app->play_queue ? (app->play_queue - writable) / RECORDER_APP__RATIO : 0;
        frames = app->play_position > queued ? app->play_position - queued : 0;
    }
    view.seconds = (uint32_t)(frames / RECORDER_TAKE__RATE);
    if (app->state == RECORDER_SAVING && app->take.frames > 0)
        view.percent = (int)((uint64_t)app->take.saved_frames * 100u / app->take.frames);
    view.focused = app->show_focus ? app->focused : -1;
    for (int i = 0; i < RECORDER_BUTTON_COUNT; ++i) view.usable[i] = recorder__usable(app, (recorder__button_t)i);
    recorder__status(app, view.status, sizeof(view.status));
    return view;
}

static void recorder__draw_all(recorder_t *app) {
    const recorder__view_t *view = &app->shown;
    const recorder__layout_t *layout = &app->layout;
    (void)display__fill_screen(config__get_color_background());
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__set_text_size((float)layout->scale);

    char right[16];
    if (view->state == RECORDER_SAVING) snprintf(right, sizeof(right), "%d%%", view->percent);
    else snprintf(right, sizeof(right), "%u:%02u", (unsigned)(view->seconds / 60u), (unsigned)(view->seconds % 60u));
    (void)display__set_text_color(config__get_color_text());
    (void)display__draw_right_string(right, (int16_t)(view->width - layout->margin), (int16_t)layout->margin);
    char status[sizeof(view->status)];
    int room = (view->width - layout->margin * 3) / layout->char_width - (int)strlen(right);
    if (room < 0) room = 0;
    snprintf(status, sizeof(status), "%.*s", room, view->status);
    (void)display__set_text_color(view->state == RECORDER_RECORDING ? config__get_color_error()
                                                                    : config__get_color_text_muted());
    (void)display__draw_string(status, (int16_t)layout->margin, (int16_t)layout->margin);

    recorder__draw_bars(app, true);
    if (layout->button_height == 0) return;
    for (int i = 0; i < RECORDER_BUTTON_COUNT; ++i) recorder__draw_button(app, (recorder__button_t)i);
}

static void recorder__draw(recorder_t *app, bool epaper) {
    recorder__view_t view = recorder__view(app);
    if (view.width <= 0 || view.height <= 0) return; /* Hidden. */
    if (display__viewport_changed()) app->redraw = true;
    bool all = app->redraw || memcmp(&view, &app->shown, sizeof(view)) != 0;
    uint64_t now = runtime__now();
    bool bars = now - app->bars_at >= (epaper ? RECORDER_APP__EPAPER_BARS_MS : RECORDER_APP__BARS_MS);
    if (bars) {
        app->bars_at = now;
        recorder_spectrum__update(&app->spectrum);
        bars = memcmp(app->bars, app->spectrum.level, sizeof(app->bars)) != 0;
    }
    if (!all && !bars) return;
    if (display__begin_frame() != BRUCE_OK) {
        app->redraw = true;
        return;
    }
    if (all) {
        app->shown = view;
        app->redraw = false;
        recorder__lay_out(&app->layout, view.width, view.height);
        recorder__draw_all(app);
        (void)display__present();
        return;
    }
    recorder__draw_bars(app, false);
    (void)display__present_rect(0, (int16_t)app->layout.bars_top, (int16_t)view.width,
                                (int16_t)(app->layout.bars_bottom - app->layout.bars_top));
}

/* ---- App ---------------------------------------------------------------------- */

static void recorder__on_touch(recorder_t *app, bruce_input_touch_t *touch, const bruce_input_event_t *event) {
    if (input__touch_gesture(touch, event) != BRUCE_INPUT_GESTURE_TAP) return;
    app->show_focus = false;
    const recorder__layout_t *layout = &app->layout;
    int cell = layout->button_width + layout->margin;
    if (layout->button_height == 0 || cell <= 0 || touch->y < layout->buttons_y - layout->margin) return;
    int button = (touch->x - layout->margin / 2) / cell;
    if (button < 0 || button >= RECORDER_BUTTON_COUNT) return;
    app->focused = button;
    recorder__press(app, (recorder__button_t)button);
}

static void recorder__on_key(recorder_t *app, int32_t code) {
    if (code == BRUCE_INPUT_CODE_BACK) {
        recorder__back(app);
        return;
    }
    if (!app->show_focus) {
        /* After a touch, the first key only brings the focus back. */
        app->show_focus = true;
        return;
    }
    switch (code) {
        case BRUCE_INPUT_CODE_SELECT: recorder__press(app, (recorder__button_t)app->focused); break;
        case BRUCE_INPUT_CODE_PREV:
        case BRUCE_INPUT_CODE_UP:
        case BRUCE_INPUT_CODE_LEFT:
            app->focused = (app->focused + RECORDER_BUTTON_COUNT - 1) % RECORDER_BUTTON_COUNT;
            break;
        case BRUCE_INPUT_CODE_NEXT:
        case BRUCE_INPUT_CODE_DOWN:
        case BRUCE_INPUT_CODE_RIGHT: app->focused = (app->focused + 1) % RECORDER_BUTTON_COUNT; break;
        default: break;
    }
}

static int recorder__run(recorder_t *app) {
    bool epaper = display__is_epaper();
    bruce_input_touch_t touch = {0};
    (void)input__flush();
    /* A save started on the way out is finished first. */
    while (!app->closing || app->state == RECORDER_SAVING) {
        recorder__state_t before = app->state;
        recorder__listen(app);
        if (app->listening) recorder__record(app);
        if (app->state == RECORDER_PLAYING) recorder__play(app);
        if (app->state == RECORDER_SAVING) recorder__save(app);
        if (app->state != before && app->state == RECORDER_READY) (void)device__prevent_sleep(false);
        recorder__draw(app, epaper);

        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, app->state == RECORDER_SAVING ? 0 : RECORDER_APP__STEP_MS);
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            if (runtime__delay(RECORDER_APP__STEP_MS) != BRUCE_OK) return BRUCE_ERR_CANCELLED;
        } else if (result == BRUCE_OK) {
            if (event.type == BRUCE_INPUT_TOUCH) recorder__on_touch(app, &touch, &event);
            else if (event.action == BRUCE_INPUT_PRESS) recorder__on_key(app, event.code);
        } else if (result != BRUCE_ERR_TIMEOUT) {
            return result;
        }
    }
    if (epaper) display__full_refresh();
    return BRUCE_OK;
}

int recorder_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf(
            "Usage: recorder\n"
            "Record sound from the microphone, play it back and save it as a .wav file\n"
            "in /sdcard/recordings, or /recordings without an SD card.\n"
        );
        return BRUCE_OK;
    }
    recorder_t *app = memory__calloc(1, sizeof(*app));
    if (app == NULL) return BRUCE_ERR_NO_MEMORY;
    recorder_spectrum__init(&app->spectrum);
    app->redraw = true;
    app->show_focus = !input__has_touch();
    int result = recorder__run(app);
    recorder__stop_listening(app);
    if (app->state == RECORDER_PLAYING) (void)audio__stream_close();
    recorder_take__discard(&app->take);
    memory__free(app);
    return result;
}
