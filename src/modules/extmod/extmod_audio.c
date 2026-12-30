#include "extmod_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/audio.h"
#include "core_sdk/dialog.h"
#include "core_sdk/external_modules.h"
#include "core_sdk/result.h"

/* Speaker and microphone are driven by the audio HAL (core_sdk/audio.h). The board's
 * and any USB devices are listed read-only (set active, tone/level test). Extra I2S
 * speakers and PDM microphones are added here as saved instances (their pins), which
 * the backend registers into the HAL at boot so they join audio__outputs()/inputs(). */

static void extmod_app__audio_test(bool input, const char *title) {
    if (!input) {
        bruce_result_t result = audio__tone(1000, 400, false);
        dialog__message(
            result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
            title,
            result == BRUCE_OK ? "Played a 1 kHz test tone." : result__to_string(result)
        );
        return;
    }

    bruce_result_t result = audio__capture_open();
    if (result != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_ERROR, title, result__to_string(result));
        return;
    }
    int16_t buffer[512];
    uint32_t rate = audio__stream_sample_rate();
    size_t want = rate > 0 ? rate / 4 : 12000; /* about 250 ms */
    size_t got = 0;
    int peak = 0;
    while (got < want) {
        int n = audio__capture_read(buffer, sizeof(buffer) / sizeof(buffer[0]), 200);
        if (n <= 0) break;
        for (int i = 0; i < n; ++i) {
            int level = buffer[i] < 0 ? -buffer[i] : buffer[i];
            if (level > peak) peak = level;
        }
        got += (size_t)n;
    }
    audio__capture_close();
    char message[64];
    snprintf(message, sizeof(message), "Captured %u samples, peak %d%%.", (unsigned)got, peak * 100 / 32767);
    dialog__message(got > 0 ? BRUCE_DIALOG_INFO : BRUCE_DIALOG_WARNING, title, message);
}

static void extmod_app__audio_device(bool input, const bruce_audio_device_t *device, const char *title) {
    for (;;) {
        char message[80];
        snprintf(message, sizeof(message), "%s\n%s", device->name, device->usb ? "USB audio" : "On-board");
        uint32_t active = input ? audio__selected_input() : audio__selected_output();
        bool is_active = active == device->id;

        bruce_dialog_choice_t choices[3] = {0};
        size_t count = 0;
        if (!is_active) choices[count++].label = "Set active";
        choices[count++].label = input ? "Test microphone" : "Test speaker";
        size_t back = count;
        choices[count++].label = "Back";

        size_t selected = 0;
        if (extmod_app__choice(title, message, choices, count, &selected) != BRUCE_OK || selected == back)
            return;
        if (!is_active && selected == 0) {
            bruce_result_t result =
                input ? audio__select_input(device->id) : audio__select_output(device->id);
            if (result != BRUCE_OK) dialog__message(BRUCE_DIALOG_ERROR, title, result__to_string(result));
        } else {
            extmod_app__audio_test(input, title);
        }
    }
}

/* Makes the registered device named `name` the active input/output, so a test runs
 * on it. No-op (test uses the current active device) when it is not registered yet. */
static void extmod_app__audio_activate(bool input, const char *name) {
    bruce_audio_device_t devices[BRUCE_AUDIO_DEVICE_LIMIT];
    size_t count = input ? audio__inputs(devices, BRUCE_AUDIO_DEVICE_LIMIT)
                         : audio__outputs(devices, BRUCE_AUDIO_DEVICE_LIMIT);
    for (size_t i = 0; i < count; ++i)
        if (strcmp(devices[i].name, name) == 0) {
            if (input) audio__select_input(devices[i].id);
            else audio__select_output(devices[i].id);
            return;
        }
}

static bool extmod_app__speaker_summary(const char *id, const char *type, char *out, size_t size) {
    (void)type;
    bruce_external_speaker_t w;
    if (!external_modules__speaker_saved(id, &w)) return false;
    snprintf(out, size, "%d/%d/%d", w.bclk, w.lrclk, w.data);
    return true;
}

static bool extmod_app__mic_summary(const char *id, const char *type, char *out, size_t size) {
    (void)type;
    bruce_external_microphone_t w;
    if (!external_modules__microphone_saved(id, &w)) return false;
    snprintf(out, size, "%d/%d", w.clock, w.data);
    return true;
}

static void extmod_app__audio_instance_edit(bool input, const char *id, bool is_new) {
    const char *title = input ? "Microphone" : "Speaker";
    bruce_external_speaker_t spk = {.bclk = -1, .lrclk = -1, .data = -1};
    bruce_external_microphone_t mic = {.clock = -1, .data = -1};
    if (!is_new) {
        if (input) external_modules__microphone_saved(id, &mic);
        else external_modules__speaker_saved(id, &spk);
    }
    for (;;) {
        extmod_field_t spk_fields[] = {
            {.label = "BCLK GPIO",  .kind = EXTMOD_FIELD_PIN_OUT, .value = &spk.bclk },
            {.label = "LRCLK GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &spk.lrclk},
            {.label = "DATA GPIO",  .kind = EXTMOD_FIELD_PIN_OUT, .value = &spk.data },
        };
        extmod_field_t mic_fields[] = {
            {.label = "CLOCK GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &mic.clock},
            {.label = "DATA GPIO",  .kind = EXTMOD_FIELD_PIN,     .value = &mic.data },
        };
        extmod_editor_t editor = {
            .title = title,
            .message = input ? "PDM microphone pins" : "I2S speaker pins",
            .fields = input ? mic_fields : spk_fields,
            .field_count = input ? 2 : 3,
            .allow_test = true,
            .allow_delete = !is_new
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE:
            case EXTMOD_ACTION_BUS:
            case EXTMOD_ACTION_PRESET: continue;
            case EXTMOD_ACTION_TEST:
                extmod_app__audio_activate(input, id);
                extmod_app__audio_test(input, title);
                continue;
            case EXTMOD_ACTION_DELETE:
                result = input ? external_modules__microphone_save(id, NULL)
                               : external_modules__speaker_save(id, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                result = input ? external_modules__microphone_save(id, &mic)
                               : external_modules__speaker_save(id, &spk);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK                     ? "Saved. Restart to apply."
                    : result == BRUCE_ERR_BUSY             ? "Those pins are already in use."
                    : result == BRUCE_ERR_INVALID_ARGUMENT ? "Choose free, distinct GPIOs."
                                                           : result__to_string(result)
                );
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

void extmod_app__audio(bool input, const char *title) {
    const char *type = input ? "pdmmic" : "i2sout";
    const extmod_chip_t chips[] = {
        {input ? "Microphone" : "Speaker", type}
    };
    enum { capacity = BRUCE_AUDIO_DEVICE_LIMIT };
    struct {
        bruce_audio_device_t devices[capacity];
        bruce_external_instance_t instances[16];
        char details[capacity][12];
        extmod_builtin_t builtins[capacity];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return;
    for (;;) {
        size_t ninst = external_modules__instances(view->instances, 16);
        size_t ndev =
            input ? audio__inputs(view->devices, capacity) : audio__outputs(view->devices, capacity);
        uint32_t active = input ? audio__selected_input() : audio__selected_output();
        size_t nb = 0;
        for (size_t i = 0; i < ndev; ++i) {
            bool is_instance = false; /* shown as an editable instance, not a built-in */
            for (size_t j = 0; j < ninst; ++j)
                if (strcmp(view->instances[j].type, type) == 0 &&
                    strcmp(view->instances[j].id, view->devices[i].name) == 0)
                    is_instance = true;
            if (is_instance) continue;
            const char *tag =
                view->devices[i].id == active ? "Active" : (view->devices[i].usb ? "USB" : "Board");
            snprintf(view->details[nb], sizeof(view->details[nb]), "%s", tag);
            view->builtins[nb].label = view->devices[i].name;
            view->builtins[nb].detail = view->details[nb];
            ++nb;
        }
        char id[BRUCE_EXTERNAL_ID_MAX];
        size_t index = 0;
        extmod_pick_t pick = extmod_app__instance_list(
            title,
            chips,
            1,
            input ? extmod_app__mic_summary : extmod_app__speaker_summary,
            nb ? view->builtins : NULL,
            nb,
            id,
            sizeof(id),
            &index
        );
        if (pick == EXTMOD_PICK_BACK) break;
        if (pick == EXTMOD_PICK_BUILTIN) {
            /* Find the device behind the chosen built-in row and open its dialog. */
            if (index < nb)
                for (size_t i = 0; i < ndev; ++i)
                    if (strcmp(view->builtins[index].label, view->devices[i].name) == 0) {
                        extmod_app__audio_device(input, &view->devices[i], title);
                        break;
                    }
            continue;
        }
        if (pick == EXTMOD_PICK_ADD) external_modules__new_id(type, id, sizeof(id));
        extmod_app__audio_instance_edit(input, id, pick == EXTMOD_PICK_ADD);
    }
    free(view);
}
